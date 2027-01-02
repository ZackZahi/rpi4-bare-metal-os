// usb_net.c - Driver for USB network adapters (see usb_net.h, and ethernet.h for what it offers)
//
// Each Ethernet frame is one bulk transfer. Its end is a packet that isn't full, so after a frame that
// only has full ones, there is an empty packet.
//
// There are two rings of buffers, one for each direction. The USB controller reads and writes them
// directly. While one frame is on its way, the next ones wait in the ring. If the
// ring for received frames is full, we don't ask the adapter for more until there is room.

#include "usb_net.h"
#include "ethernet.h"
#include "memory.h"
#include "smp.h"

#define FRAMES          64      // More than one TCP connection sends at once (TCP_WND)
#define BUFFER_SIZE     2048    // More than a frame, so that its end is always seen
#define MAX_ERRORS      5       // In a row
#define QEMU_SLOW       256     // See is_qemu()
#define QEMU_FAST       1537

#define DESCRIPTOR_DEVICE       1
#define DESCRIPTOR_STRING       3
#define DESCRIPTOR_INTERFACE    4
#define DESCRIPTOR_ENDPOINT     5
#define DESCRIPTOR_CLASS        0x24
#define PART_UNION              6
#define PART_ETHERNET           15
#define INTERFACE_CONTROL       0x0206      // Class and subclass
#define CLASS_DATA              10
#define ENGLISH                 0x0409
#define STATUS_CONNECTION       0
#define WANTED_FRAMES           0x0E        // For us, for everyone, and for groups

typedef struct {
    unsigned char data[FRAMES][BUFFER_SIZE] __attribute__((aligned(64)));
    unsigned int size[FRAMES];
    // How many frames have gone in and out. The difference is what is in it now.
    unsigned int in, out;
} ring_t;

static ring_t received, waiting;
static ethernet_status_t state;
static unsigned int adapters;       // How many there have been
static spinlock_t lock = SPINLOCK_INIT;     // Protects the above, but not the data

event_t ethernet_event;

// Only the USB task uses this
static struct {
    int present;
    usb_target_t device;
    usb_net_t net;
    int in, out;                // From usb_bulk_open()
    int receiving, sending;     // A transfer is on its way
    int qemu;
    unsigned int sending_size;
    int end_frame;              // Only the empty packet after the frame is missing
    int errors;
} adapter;

// ---- For the rest of the OS ----

void ethernet_status(ethernet_status_t *status) {
    unsigned long flags = spin_lock_irqsave(&lock);
    *status = state;
    spin_unlock_irqrestore(&lock, flags);
}

const void *ethernet_receive(unsigned int *size) {
    unsigned long flags = spin_lock_irqsave(&lock);
    const void *frame = 0;
    if (received.in != received.out) {
        frame = received.data[received.out % FRAMES];
        *size = received.size[received.out % FRAMES];
    }
    spin_unlock_irqrestore(&lock, flags);
    return frame;
}

void ethernet_done(void) {
    unsigned long flags = spin_lock_irqsave(&lock);
    int was_full = received.in - received.out == FRAMES;
    received.out++;
    spin_unlock_irqrestore(&lock, flags);
    if (was_full) event_signal(&usb_event);
}

void *ethernet_send_buffer(void) {
    unsigned long flags = spin_lock_irqsave(&lock);
    int room = state.adapter && waiting.in - waiting.out < FRAMES;
    spin_unlock_irqrestore(&lock, flags);
    return room ? waiting.data[waiting.in % FRAMES] : 0;
}

void ethernet_send(unsigned int size) {
    unsigned long flags = spin_lock_irqsave(&lock);
    // The adapter can have gone in the meantime
    int send = state.adapter != 0;
    if (send) {
        waiting.size[waiting.in % FRAMES] = size;
        waiting.in++;
    }
    spin_unlock_irqrestore(&lock, flags);
    if (send) event_signal(&usb_event);
}

// ---- Finding the adapter ----

int usb_net_find(usb_net_t *net, const unsigned char *data, int size) {
    int has_data_interface = 0;
    enum { ELSEWHERE, CONTROL, DATA } where = ELSEWHERE;
    memset(net, 0, sizeof(*net));

    for (int i = 0; i + 2 <= size && data[i] >= 2 && i + data[i] <= size; i += data[i]) {
        const unsigned char *d = &data[i];
        if (d[1] == DESCRIPTOR_INTERFACE && d[0] >= 9) {
            if (net->in && net->out) break;         // We have all that we need
            where = ELSEWHERE;
            if ((d[5] << 8 | d[6]) == INTERFACE_CONTROL && !has_data_interface) {
                where = CONTROL;
                net->control_interface = d[2];
            } else if (d[5] == CLASS_DATA && has_data_interface && d[2] == net->data_interface) {
                where = DATA;
                net->data_setting = d[3];
                net->in = net->out = 0;
            }
        } else if (where == CONTROL && d[1] == DESCRIPTOR_CLASS && d[0] >= 5 && d[2] == PART_UNION) {
            net->data_interface = d[4];
            has_data_interface = 1;
        } else if (where == CONTROL && d[1] == DESCRIPTOR_CLASS && d[0] >= 13 &&
                   d[2] == PART_ETHERNET) {
            net->mac_text = d[3];
        } else if (where != ELSEWHERE && d[1] == DESCRIPTOR_ENDPOINT && d[0] >= 7) {
            unsigned int packet_size = (d[4] | d[5] << 8) & 0x7FF;
            unsigned char endpoint = d[2] & 0xF;
            if (packet_size == 0 || packet_size > 64) continue;
            if (where == CONTROL && (d[3] & 3) == 3 && (d[2] & 0x80)) {
                net->status = endpoint;
                net->status_size = packet_size;
            } else if (where == DATA && (d[3] & 3) == 2 && (d[2] & 0x80)) {
                net->in = endpoint;
                net->in_size = packet_size;
            } else if (where == DATA && (d[3] & 3) == 2) {
                net->out = endpoint;
                net->out_size = packet_size;
            }
        }
    }
    return net->in && net->out && net->mac_text;
}

static int request(unsigned char type, unsigned char number, unsigned int value,
                   unsigned int index, void *data, unsigned int length) {
    usb_request_t r = { type, number, value, index, length };
    return usb_control(&adapter.device, &r, data);
}

// Its address is a text with 12 digits, in 16 bits each
static int read_mac(unsigned char *mac) {
    unsigned char text[2 + 12 * 2];
    if (request(0x80, 6, DESCRIPTOR_STRING << 8 | adapter.net.mac_text, ENGLISH,
                text, sizeof(text)) != sizeof(text)) return -1;
    for (int i = 0; i < 12; i++) {
        int c = text[2 + i * 2] | 0x20;         // Small letters
        int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (digit < 0 || text[3 + i * 2]) return -1;
        mac[i / 2] = mac[i / 2] << 4 | digit;
    }
    return mac[0] & 1 ? -1 : 0;     // That would be a group, not one adapter
}

// QEMU sends transfers of up to 1536 bytes one packet at a time, 4000 in a second, and larger ones at
// once. So most frames go 50 times faster if they are a little too long. IP ignores what comes
// after its packet. A real network wouldn't accept such frames, so this is only for QEMU's adapter.
static int is_qemu(void) {
    unsigned char data[18], text[2 + 4 * 2];
    if (request(0x80, 6, DESCRIPTOR_DEVICE << 8, 0, data, 18) != 18 || !data[14]) return 0;
    if (request(0x80, 6, DESCRIPTOR_STRING << 8 | data[14], ENGLISH, text, sizeof(text)) !=
        sizeof(text)) return 0;
    return text[0] == sizeof(text) && text[2] == 'Q' && text[4] == 'E' && text[6] == 'M' &&
           text[8] == 'U';
}

int usb_net_start(const usb_net_t *net, const usb_target_t *device) {
    unsigned char mac[6];
    if (adapter.present) return -1;
    memset(&adapter, 0, sizeof(adapter));
    adapter.device = *device;
    adapter.net = *net;
    if (read_mac(mac) != 0) return -1;
    adapter.qemu = is_qemu();
    if (request(0x01, 11, net->data_setting, net->data_interface, 0, 0) < 0) return -1;
    // Some adapters don't know this one, and give us everything that they see
    request(0x21, 0x43, WANTED_FRAMES, net->control_interface, 0, 0);

    adapter.in = usb_bulk_open(device, net->in, 1, net->in_size);
    adapter.out = usb_bulk_open(device, net->out, 0, net->out_size);
    if (adapter.in < 0 || adapter.out < 0) {
        if (adapter.in >= 0) usb_bulk_close(adapter.in);
        if (adapter.out >= 0) usb_bulk_close(adapter.out);
        return -1;
    }
    adapter.present = 1;

    unsigned long flags = spin_lock_irqsave(&lock);
    state.adapter = ++adapters;
    state.link = 1;         // Until it says something else. Not all of them do.
    for (int i = 0; i < 6; i++) state.mac[i] = mac[i];
    spin_unlock_irqrestore(&lock, flags);
    event_signal(&ethernet_event);
    return 0;
}

void usb_net_gone(void) {
    if (!adapter.present) return;
    usb_bulk_close(adapter.in);
    usb_bulk_close(adapter.out);
    adapter.present = 0;
    unsigned long flags = spin_lock_irqsave(&lock);
    state.adapter = 0;
    state.link = 0;
    waiting.out = waiting.in;       // Too late for these
    spin_unlock_irqrestore(&lock, flags);
    event_signal(&ethernet_event);
}

void usb_net_status(const unsigned char *data, int size) {
    if (!adapter.present || size < 8 || data[0] != 0xA1 || data[1] != STATUS_CONNECTION) return;
    int link = data[2] != 0;
    unsigned long flags = spin_lock_irqsave(&lock);
    int changed = state.link != link;
    state.link = link;
    spin_unlock_irqrestore(&lock, flags);
    if (changed) event_signal(&ethernet_event);
}

// ---- Frames ----

// A transfer has failed. Returns 0 if it makes sense to go on.
static int handle_error(int error, int bulk, unsigned int endpoint) {
    unsigned long flags = spin_lock_irqsave(&lock);
    state.errors++;
    spin_unlock_irqrestore(&lock, flags);
    if (++adapter.errors >= MAX_ERRORS) return -1;
    if (error == USB_STALL) {
        if (request(0x02, 1, 0, endpoint, 0, 0) < 0) return -1;     // "Clear halt"
        usb_bulk_restart(bulk);
    }
    return 0;
}

static int receive_frames(void) {
    int new_frames = 0, result;
    while (1) {
        if (adapter.receiving) {
            result = usb_bulk_result(adapter.in);
            if (result == USB_NOTHING) break;
            adapter.receiving = 0;
            if (result < 0) {
                if (handle_error(result, adapter.in, adapter.net.in | 0x80) != 0) return -1;
            } else {
                adapter.errors = 0;
                unsigned long flags = spin_lock_irqsave(&lock);
                if (result >= 14 && result <= ETHERNET_FRAME_MAX) {
                    received.size[received.in % FRAMES] = result;
                    received.in++;
                    state.received++;
                    state.received_bytes += result;
                    new_frames = 1;
                } else if (result > 0) {
                    state.errors++;
                }
                spin_unlock_irqrestore(&lock, flags);
            }
        }
        unsigned long flags = spin_lock_irqsave(&lock);
        int room = received.in - received.out < FRAMES;
        spin_unlock_irqrestore(&lock, flags);
        if (!room) break;       // ethernet_done() calls us when there is
        usb_bulk_start(adapter.in, received.data[received.in % FRAMES], BUFFER_SIZE);
        adapter.receiving = 1;
    }
    if (new_frames) event_signal(&ethernet_event);
    return 0;
}

static int send_frames(void) {
    static int was_full;        // Somebody may be waiting for room
    while (1) {
        unsigned int size = waiting.size[waiting.out % FRAMES];
        if (adapter.sending) {
            int result = usb_bulk_result(adapter.out);
            if (result == USB_NOTHING) return 0;
            adapter.sending = 0;
            if (result < 0) {
                // This frame is lost. If it matters, whoever sent it will do that again.
                if (handle_error(result, adapter.out, adapter.net.out) != 0) return -1;
            } else {
                adapter.errors = 0;
                if (!adapter.end_frame && adapter.sending_size % adapter.net.out_size == 0) {
                    adapter.end_frame = 1;
                    adapter.sending = 1;
                    usb_bulk_start(adapter.out, waiting.data[waiting.out % FRAMES], 0);
                    continue;
                }
            }
            adapter.end_frame = 0;
            unsigned long flags = spin_lock_irqsave(&lock);
            was_full |= waiting.in - waiting.out == FRAMES;
            waiting.out++;
            if (result >= 0) {
                state.sent++;
                state.sent_bytes += size;
            }
            int left = waiting.in - waiting.out;
            spin_unlock_irqrestore(&lock, flags);
            // Not for each frame, so that there is something to do when they come
            if (was_full && left <= FRAMES / 2) {
                was_full = 0;
                event_signal(&ethernet_event);
            }
            continue;
        }
        unsigned long flags = spin_lock_irqsave(&lock);
        int more = waiting.in != waiting.out;
        spin_unlock_irqrestore(&lock, flags);
        if (!more) return 0;
        if (adapter.qemu && size >= QEMU_SLOW && size < QEMU_FAST) {
            memset(waiting.data[waiting.out % FRAMES] + size, 0, QEMU_FAST - size);
            size = QEMU_FAST;
        }
        adapter.sending = 1;
        adapter.sending_size = size;
        usb_bulk_start(adapter.out, waiting.data[waiting.out % FRAMES], size);
    }
}

int usb_net_work(void) {
    if (!adapter.present) return 0;
    return receive_frames() == 0 && send_frames() == 0 ? 0 : -1;
}
