// dwc2.c - Driver for the DWC2 USB controller (see usb_host.h)
//
// On a Pi 4 this controller is connected to the USB-C port. The four big USB ports have
// another one (a VL805 on PCI Express, which speaks xHCI), which this driver isn't for. QEMU
// has only this one.
//
// The controller has "channels". We tell a channel which device and endpoint to talk to and
// where the data is in RAM, and it does the rest by itself. Channel 0 is for control
// transfers, and each of the others belongs to one endpoint: it asks that for news, or moves
// much data (bulk transfers).
//
// We only use its interrupts for bulk transfers, where waiting would cost speed. For the rest, the
// USB task looks at the channels 100 times per second, and while it waits for a control
// transfer, every millisecond.
//
// Everything runs at full speed (12 Mbit/s), even what could go faster. That is plenty for
// keyboards, and saves us "split transactions", which slow devices need behind a fast hub. It
// limits a network adapter to about 1 MB/s.

#include "usb_host.h"
#include "mailbox.h"
#include "mmu.h"
#include "gic.h"
#include "smp.h"
#include "task.h"
#include "timer.h"

#define DWC2_BASE   0xFE980000UL
#define REG(offset) (*(volatile unsigned int *)(DWC2_BASE + (offset)))

// The whole controller
#define AHB_CONFIG      REG(0x008)
#define USB_CONFIG      REG(0x00C)
#define RESET           REG(0x010)
#define INTERRUPTS      REG(0x014)
#define INTERRUPT_MASK  REG(0x018)
#define RX_FIFO_SIZE    REG(0x024)
#define TX_FIFO_SIZE    REG(0x028)
#define CORE_ID         REG(0x040)
#define HARDWARE_4      REG(0x050)
#define POLL_FIFO_SIZE  REG(0x100)
#define POWER           REG(0xE00)

// As a host
#define HOST_CONFIG     REG(0x400)
#define FRAME_INTERVAL  REG(0x404)
#define FRAME_NUMBER    REG(0x408)
#define CHANNEL_INTERRUPTS      REG(0x414)      // One bit for each channel
#define CHANNEL_INTERRUPT_MASK  REG(0x418)
#define PORT            REG(0x440)

// Each channel
#define CHANNEL(n)          REG(0x500 + (n) * 0x20)
#define CHANNEL_SPLIT(n)    REG(0x504 + (n) * 0x20)
#define CHANNEL_EVENTS(n)   REG(0x508 + (n) * 0x20)
#define CHANNEL_MASK(n)     REG(0x50C + (n) * 0x20)
#define CHANNEL_SIZE(n)     REG(0x510 + (n) * 0x20)
#define CHANNEL_MEMORY(n)   REG(0x514 + (n) * 0x20)

#define AHB_INTERRUPTS      (1u << 0)
#define AHB_WAIT_FOR_WRITES (1u << 4)   // Only Broadcom's version has this
#define AHB_DMA             (1u << 5)

#define USB_TIMEOUT_MAX     7u
#define USB_PHY_16_BITS     (1u << 3)
#define USB_PHY_ULPI        (1u << 4)
#define USB_PHY_SLOW        (1u << 6)
#define USB_SRP_HNP         (3u << 8)   // Changing roles with the other side
#define USB_FORCE_HOST      (1u << 29)
#define USB_FORCE_DEVICE    (1u << 30)

#define RESET_CORE          (1u << 0)
#define RESET_RX_FIFO       (1u << 4)
#define RESET_TX_FIFO       (1u << 5)
#define RESET_ALL_TX        (0x10u << 6)
#define RESET_IDLE          (1u << 31)

#define IS_HOST             (1u << 0)   // In INTERRUPTS
#define CHANNELS_INTERRUPT  (1u << 25)  // In INTERRUPTS and INTERRUPT_MASK
#define HOST_FULL_SPEED     (1u << 2)

#define PORT_CONNECTED      (1u << 0)
#define PORT_NEW_CONNECTION (1u << 1)
#define PORT_ENABLED        (1u << 2)
#define PORT_RESET          (1u << 8)
#define PORT_POWER          (1u << 12)
#define PORT_SPEED(port)    (((port) >> 17) & 3)
#define SPEED_HIGH          0           // Not on a Pi, but QEMU ignores HOST_FULL_SPEED
#define SPEED_LOW           2
// Writing a 1 to these clears them, and for PORT_ENABLED that means: switch the port off
#define PORT_CLEARED_BY_1   (PORT_NEW_CONNECTION | PORT_ENABLED | (1u << 3) | (1u << 5))

#define CHANNEL_IN          (1u << 15)
#define CHANNEL_LOW_SPEED   (1u << 17)
#define CHANNEL_ONE_PACKET  (1u << 20)  // Per frame
#define CHANNEL_ODD_FRAME   (1u << 29)
#define CHANNEL_STOP        (1u << 30)
#define CHANNEL_START       (1u << 31)
#define TYPE_CONTROL        0u
#define TYPE_BULK           2u
#define TYPE_INTERRUPT      3u

#define EVENT_COMPLETE      (1u << 0)
#define EVENT_HALTED        (1u << 1)
#define EVENT_STALL         (1u << 3)
#define EVENT_NOTHING       (1u << 4)   // NAK: the device has nothing to say
#define EVENT_LATE          (1u << 9)   // It missed its frame
#define ALL_EVENTS          0x3FFFu

// Which kind of packet comes first. Data packets alternate between 0 and 1, so that both
// sides notice if one gets lost.
#define PACKET_DATA0        0u
#define PACKET_DATA1        2u
#define PACKET_SETUP        3u

#define CHANNELS        8
#define TRANSFER_MS     500

// The controller reads and writes RAM itself, and doesn't see our cache. So each buffer has
// its own cache lines.
#define BUFFER __attribute__((aligned(64)))
static unsigned char setup_buffer[64] BUFFER;
static unsigned char control_buffer[USB_MAX_DATA] BUFFER;
static unsigned char poll_buffers[CHANNELS][USB_MAX_REPORT] BUFFER;

// What a channel from 1 up is for
typedef enum { FREE, POLL, BULK } use_t;
static use_t uses[CHANNELS];

static struct {
    int asking;
    usb_target_t device;
    unsigned int endpoint;
    unsigned int packet_size;
    unsigned int next_packet;       // PACKET_DATA0 or PACKET_DATA1
} polls[CHANNELS];

static struct {
    usb_target_t device;
    unsigned int endpoint;
    int in;
    unsigned int packet_size;
    unsigned int next_packet;
    int busy;
    void *buffer;
    unsigned int size;
} bulks[CHANNELS];

event_t usb_event;

// For starting a channel and for the interrupt handler, which would otherwise switch off the
// interrupt of a transfer that has only just started
static spinlock_t channel_lock = SPINLOCK_INIT;

// ---- Waiting ----

// Wait until these bits of a register have this value. Returns 0, or -1 if that takes
// longer than `ms`.
static int wait_for(volatile unsigned int *reg, unsigned int bits, unsigned int value, int ms) {
    unsigned long start = timer_get_us();
    while ((*reg & bits) != value) {
        unsigned long passed = timer_get_us() - start;
        if (passed > ms * 1000UL) return -1;
        if (passed > 50) task_sleep(1);     // Often it takes only a moment
    }
    return 0;
}

// ---- Channels ----

static void start_channel(int n, const usb_target_t *device, unsigned int endpoint,
                          unsigned int type, int in, unsigned int first_packet,
                          unsigned int packet_size, void *buffer, unsigned int size) {
    unsigned int packets = size ? (size + packet_size - 1) / packet_size : 1;
    if (in) size = packets * packet_size;   // It only receives whole packets

    // Our changes must get to the RAM, and nothing in the cache may overwrite what comes in
    cache_clean_range(buffer, size ? size : 1);

    unsigned long flags = spin_lock_irqsave(&channel_lock);
    CHANNEL_EVENTS(n) = ALL_EVENTS;
    CHANNEL_MASK(n) = type == TYPE_BULK ? EVENT_HALTED : 0;
    CHANNEL_SPLIT(n) = 0;
    CHANNEL_SIZE(n) = size | packets << 19 | first_packet << 29;
    // The address without a cache, as the devices see it
    CHANNEL_MEMORY(n) = (unsigned int)(unsigned long)buffer | 0xC0000000u;

    unsigned int channel = packet_size | endpoint << 11 | type << 18 | CHANNEL_ONE_PACKET |
                           device->address << 22;
    if (in) channel |= CHANNEL_IN;
    if (device->low_speed) channel |= CHANNEL_LOW_SPEED;
    // Interrupt transfers wait for a frame with an odd or even number: take the next one
    if (type == TYPE_INTERRUPT && !(FRAME_NUMBER & 1)) channel |= CHANNEL_ODD_FRAME;
    asm volatile("dsb sy" ::: "memory");
    CHANNEL(n) = channel | CHANNEL_START;
    spin_unlock_irqrestore(&channel_lock, flags);
}

static void stop_channel(int n) {
    CHANNEL_MASK(n) = 0;
    if (!(CHANNEL(n) & CHANNEL_START)) return;
    CHANNEL_EVENTS(n) = ALL_EVENTS;
    CHANNEL(n) |= CHANNEL_STOP | CHANNEL_START;
    wait_for(&CHANNEL_EVENTS(n), EVENT_HALTED, EVENT_HALTED, 10);
}

// What came out of a transfer, once the channel has halted
static int channel_result(int n) {
    unsigned int events = CHANNEL_EVENTS(n);
    if (events & EVENT_COMPLETE) return 0;
    if (events & EVENT_STALL) return USB_STALL;
    if (events & (EVENT_NOTHING | EVENT_LATE)) return USB_NOTHING;
    return USB_ERROR;
}

static unsigned int bytes_left(int n) {
    return CHANNEL_SIZE(n) & 0x7FFFF;
}

static int find_channel(use_t use) {
    for (int n = 1; n < CHANNELS; n++) {
        if (uses[n] != FREE) continue;
        uses[n] = use;
        return n;
    }
    return -1;
}

void usb_handle_irq(void) {
    spin_lock(&channel_lock);
    unsigned int channels = CHANNEL_INTERRUPTS;
    // The task looks at the events. Here we only make sure that we aren't called again for them.
    for (int n = 0; n < CHANNELS; n++)
        if (channels & (1u << n)) CHANNEL_MASK(n) = 0;
    spin_unlock(&channel_lock);
    event_signal(&usb_event);
}

// ---- Control transfers ----

// One of the up to three steps. Returns the number of bytes, or an error.
static int control_step(const usb_target_t *device, int in, unsigned int first_packet,
                        void *buffer, unsigned int size) {
    unsigned int packet_size = device->packet_size;
    unsigned int room = size ? (size + packet_size - 1) / packet_size * packet_size : packet_size;
    start_channel(0, device, 0, TYPE_CONTROL, in, first_packet, packet_size, buffer, size);
    if (wait_for(&CHANNEL_EVENTS(0), EVENT_HALTED, EVENT_HALTED, TRANSFER_MS) != 0) {
        stop_channel(0);
        return USB_ERROR;
    }
    int result = channel_result(0);
    if (result < 0) return result == USB_STALL ? USB_STALL : USB_ERROR;
    if (!in) return size;

    unsigned int left = bytes_left(0);
    unsigned int got = left < room ? room - left : 0;
    return got < size ? got : size;
}

int usb_control(const usb_target_t *device, const usb_request_t *request, void *data) {
    unsigned int length = request->length;
    unsigned char *bytes = data;
    int in = request->type >> 7;
    if (length > USB_MAX_DATA) return USB_ERROR;

    int result = USB_ERROR;
    for (int attempt = 0; attempt < 3 && result == USB_ERROR; attempt++) {
        if (!usb_port_connected()) return USB_ERROR;

        setup_buffer[0] = request->type;
        setup_buffer[1] = request->request;
        setup_buffer[2] = request->value;
        setup_buffer[3] = request->value >> 8;
        setup_buffer[4] = request->index;
        setup_buffer[5] = request->index >> 8;
        setup_buffer[6] = length;
        setup_buffer[7] = length >> 8;
        result = control_step(device, 0, PACKET_SETUP, setup_buffer, 8);
        if (result < 0) continue;

        int count = 0;
        if (length) {
            if (!in)
                for (unsigned int i = 0; i < length; i++) control_buffer[i] = bytes[i];
            result = count = control_step(device, in, PACKET_DATA1, control_buffer, length);
            if (result < 0) continue;
        }

        // At the end, an empty packet in the other direction says that all went well
        result = control_step(device, !(in && length), PACKET_DATA1, setup_buffer, 0);
        if (result < 0) continue;

        if (in && count) {
            cache_clean_range(control_buffer, count);   // Forget our old copy
            for (int i = 0; i < count; i++) bytes[i] = control_buffer[i];
        }
        return count;
    }
    return result;
}

int usb_set_address(usb_target_t *device, unsigned int address) {
    usb_request_t request = { 0x00, 5, address, 0, 0 };
    int result = usb_control(device, &request, 0);
    if (result < 0) return result;
    device->address = address;
    task_sleep(10);     // It needs 2 ms to get used to it
    return 0;
}

// ---- Asking for news ----

static void ask(int n) {
    start_channel(n, &polls[n].device, polls[n].endpoint, TYPE_INTERRUPT, 1,
                  polls[n].next_packet, polls[n].packet_size, poll_buffers[n],
                  polls[n].packet_size);
    polls[n].asking = 1;
}

int usb_poll_open(const usb_target_t *device, unsigned int endpoint, unsigned int packet_size) {
    if (packet_size == 0 || packet_size > USB_MAX_REPORT) return -1;
    int n = find_channel(POLL);
    if (n < 0) return -1;
    polls[n].device = *device;
    polls[n].endpoint = endpoint;
    polls[n].packet_size = packet_size;
    usb_poll_restart(n);
    return n;
}

void usb_poll_restart(int n) {
    polls[n].next_packet = PACKET_DATA0;
    polls[n].asking = 0;
}

int usb_poll_read(int n, void *data) {
    if (!polls[n].asking) {
        ask(n);
        return USB_NOTHING;
    }
    if (!(CHANNEL_EVENTS(n) & EVENT_HALTED)) return USB_NOTHING;
    polls[n].asking = 0;

    int result = channel_result(n);
    if (result == 0) {
        unsigned int left = bytes_left(n);
        result = left < polls[n].packet_size ? polls[n].packet_size - left : 0;
        cache_clean_range(poll_buffers[n], USB_MAX_REPORT);     // Forget our old copy
        for (int i = 0; i < result; i++)
            ((unsigned char *)data)[i] = poll_buffers[n][i];
        polls[n].next_packet ^= PACKET_DATA0 ^ PACKET_DATA1;
    }
    if (result != USB_STALL) ask(n);
    return result;
}

void usb_poll_close(int n) {
    stop_channel(n);
    uses[n] = FREE;
}

// ---- Much data ----

int usb_bulk_open(const usb_target_t *device, unsigned int endpoint, int in,
                  unsigned int packet_size) {
    // The sizes that there are at full speed
    if (packet_size != 8 && packet_size != 16 && packet_size != 32 && packet_size != 64) return -1;
    int n = find_channel(BULK);
    if (n < 0) return -1;
    bulks[n].device = *device;
    bulks[n].endpoint = endpoint;
    bulks[n].in = in;
    bulks[n].packet_size = packet_size;
    usb_bulk_restart(n);
    return n;
}

void usb_bulk_restart(int n) {
    bulks[n].next_packet = PACKET_DATA0;
    bulks[n].busy = 0;
}

void usb_bulk_start(int n, void *buffer, unsigned int size) {
    bulks[n].buffer = buffer;
    bulks[n].size = size;
    bulks[n].busy = 1;
    start_channel(n, &bulks[n].device, bulks[n].endpoint, TYPE_BULK, bulks[n].in,
                  bulks[n].next_packet, bulks[n].packet_size, buffer, size);
}

int usb_bulk_result(int n) {
    if (!bulks[n].busy || !(CHANNEL_EVENTS(n) & EVENT_HALTED)) return USB_NOTHING;
    bulks[n].busy = 0;
    int result = channel_result(n);
    // The controller itself asks again if the device has nothing, so this is no normal end
    if (result < 0) return result == USB_STALL ? USB_STALL : USB_ERROR;

    unsigned int size = bulks[n].size;
    if (bulks[n].in) {
        unsigned int left = bytes_left(n);
        size = left < size ? size - left : 0;
        cache_clean_range(bulks[n].buffer, bulks[n].size);      // Forget our old copy
    }
    // An odd number of packets changes which one is next. The last one wasn't full, unless the
    // buffer was, or what we had to send.
    unsigned int packets = size / bulks[n].packet_size;
    if (size % bulks[n].packet_size || size == 0 || (bulks[n].in && size < bulks[n].size)) packets++;
    if (packets & 1) bulks[n].next_packet ^= PACKET_DATA0 ^ PACKET_DATA1;
    return size;
}

void usb_bulk_close(int n) {
    stop_channel(n);
    uses[n] = FREE;
}

// ---- The port ----

// Change bits of PORT without touching the ones that a 1 clears
static void set_port(unsigned int on, unsigned int off) {
    PORT = (PORT & ~(PORT_CLEARED_BY_1 | off)) | on;
}

int usb_port_connected(void) {
    return (PORT & PORT_CONNECTED) != 0;
}

int usb_port_changed(void) {
    unsigned int port = PORT;
    return (port & PORT_NEW_CONNECTION) || !(port & PORT_CONNECTED);
}

int usb_port_enabled(void) {
    return (PORT & PORT_ENABLED) != 0;
}

int usb_port_reset(usb_target_t *device) {
    set_port(PORT_NEW_CONNECTION, 0);       // Forget that one, we are on it
    set_port(PORT_RESET, 0);
    task_sleep(60);
    set_port(0, PORT_RESET);
    if (wait_for(&PORT, PORT_ENABLED, PORT_ENABLED, 200) != 0) return USB_ERROR;
    task_sleep(20);

    // How many clock ticks a frame has: 1 ms, or 1/8 ms at high speed
    unsigned int speed = PORT_SPEED(PORT);
    unsigned int mhz = (USB_CONFIG & USB_PHY_16_BITS) ? 30 : 60;
    FRAME_INTERVAL = (speed == SPEED_HIGH ? 125 : 1000) * mhz - 1;

    device->address = 0;
    device->low_speed = speed == SPEED_LOW;
    device->packet_size = 8;        // All devices can do that
    return 0;
}

// ---- Start ----

static int reset_core(void) {
    if (wait_for(&RESET, RESET_IDLE, RESET_IDLE, 100) != 0) return -1;
    RESET = RESET_CORE;
    if (wait_for(&RESET, RESET_CORE, 0, 100) != 0) return -1;
    return wait_for(&RESET, RESET_IDLE, RESET_IDLE, 100);
}

int usb_host_init(void) {
    // Device 3 is USB. Bit 0: switch it on, bit 1: answer when that is done
    unsigned int power[2] = { 3, 3 };
    mailbox_ask(MAILBOX_SET_POWER, power, 2);

    // "OT" and the version, 2.something to 3.something
    unsigned int id = CORE_ID;
    if ((id >> 16) != 0x4F54 || (id & 0xF000) < 0x2000 || (id & 0xF000) > 0x3000) return -1;

    POWER = 0;                  // Its clock may not be stopped
    INTERRUPT_MASK = 0;
    AHB_CONFIG = 0;
    unsigned int config = USB_CONFIG;
    config &= ~(USB_PHY_ULPI | USB_PHY_SLOW | USB_PHY_16_BITS | USB_SRP_HNP | USB_FORCE_DEVICE);
    if ((HARDWARE_4 >> 14) & 3) config |= USB_PHY_16_BITS;  // How wide the wires to the PHY are
    // The port can also be a device. A USB-C plug doesn't tell this controller what it is.
    config |= USB_FORCE_HOST | USB_TIMEOUT_MAX;
    USB_CONFIG = config;
    if (reset_core() != 0) return -1;
    if (wait_for(&INTERRUPTS, IS_HOST, IS_HOST, 200) != 0) return -1;
    task_sleep(30);

    POWER = 0;
    HOST_CONFIG = (HOST_CONFIG & ~3u) | HOST_FULL_SPEED;

    // Divide its own memory. These are the sizes that Linux uses on a Pi, in words.
    RX_FIFO_SIZE = 774;
    TX_FIFO_SIZE = 256u << 16 | 774;
    POLL_FIFO_SIZE = 512u << 16 | (774 + 256);
    RESET = RESET_TX_FIFO | RESET_ALL_TX;
    if (wait_for(&RESET, RESET_TX_FIFO, 0, 100) != 0) return -1;
    RESET = RESET_RX_FIFO;
    if (wait_for(&RESET, RESET_RX_FIFO, 0, 100) != 0) return -1;

    for (int n = 0; n < CHANNELS; n++)
        stop_channel(n);

    CHANNEL_INTERRUPT_MASK = (1u << CHANNELS) - 1;
    INTERRUPT_MASK = CHANNELS_INTERRUPT;
    gic_enable_interrupt(GIC_USB);
    AHB_CONFIG = AHB_DMA | AHB_WAIT_FOR_WRITES | AHB_INTERRUPTS;
    set_port(PORT_POWER, 0);
    return 0;
}
