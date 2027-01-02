// usb.c - USB devices: finds keyboards and network adapters, also behind hubs (see usb.h)
//
// A new device listens to address 0. We ask what it is, give it an address of its own, and
// choose its "configuration", which switches it on. Hubs are devices too. They tell us when
// something changes at one of their ports, and then we do the same with what is there.
//
// The USB task does all of this. It is urgent (task.h), because many keyboards only know
// which keys are down right now: if we come too late, a short key press is lost. It looks at keyboards
// and hubs 100 times per second. The frames of a network adapter don't wait for that: the
// controller's interrupt wakes the task, and so does whoever has a frame to send.

#include "usb.h"
#include "usb_host.h"
#include "keyboard.h"
#include "usb_net.h"
#include "ethernet.h"
#include "task.h"
#include "timer.h"
#include "uart.h"

#define MAX_DEVICES     16
#define MAX_DEPTH       6       // Hubs behind hubs: more isn't allowed
#define MAX_ERRORS      5       // In a row. Then we start again with the device.
#define MAX_CONFIGS     4       // Nearly all devices have one, network adapters often more
#define MAX_NEWS        16      // In one go
#define BUSY_MS         10      // How often we ask for news
#define IDLE_MS         100     // The same if nothing is connected

// Requests. The first number is their type.
#define GET_DESCRIPTOR      0x80, 6
#define SET_CONFIGURATION   0x00, 9
#define CLEAR_ENDPOINT      0x02, 1
#define KEYBOARD_SET_REPORT 0x21, 9
#define KEYBOARD_SET_IDLE   0x21, 10
#define KEYBOARD_PROTOCOL   0x21, 11
#define HUB_GET_DESCRIPTOR  0xA0, 6
#define HUB_CLEAR_FEATURE   0x20, 1
#define PORT_GET_STATUS     0xA3, 0
#define PORT_CLEAR_FEATURE  0x23, 1
#define PORT_SET_FEATURE    0x23, 3

#define DESCRIPTOR_DEVICE       1
#define DESCRIPTOR_CONFIG       2
#define DESCRIPTOR_INTERFACE    4
#define DESCRIPTOR_ENDPOINT     5
#define DESCRIPTOR_HUB          0x29

#define CLASS_KEYBOARD  0x030101    // Class, subclass and protocol: with the boot protocol
#define CLASS_HUB       0x09

// Features and status of a hub's port. The status has the changes in bits 16 and up.
#define FEATURE_RESET   4
#define FEATURE_POWER   8
#define FEATURE_CHANGES 16
#define CHANGES         5
#define HUB_CONNECTED   (1u << 0)
#define HUB_ENABLED     (1u << 1)
#define HUB_LOW_SPEED   (1u << 9)
#define HUB_CONNECT_CHANGED (1u << 16)
#define HUB_ENABLE_CHANGED  (1u << 17)
#define HUB_RESET_CHANGED   (1u << 20)

typedef enum { KIND_NONE, KIND_OTHER, KIND_KEYBOARD, KIND_HUB, KIND_NETWORK } kind_t;

typedef struct device {
    kind_t kind;                // KIND_NONE: this entry is free
    usb_target_t target;
    struct device *hub;         // The hub that it is connected to, or 0
    unsigned int port;          // And the port there, from 1 up
    unsigned int depth;
    unsigned int vendor, product;

    // For keyboards and hubs. A network adapter also has an endpoint for news: its cable.
    unsigned int interface;
    unsigned int endpoint;
    int poll;                   // From usb_poll_open(), or -1
    int errors;

    keyboard_t keyboard;
    unsigned char lights;       // What we last told the keyboard

    usb_net_t net;

    unsigned int ports;         // Of a hub
    unsigned int changed;       // One bit for each port that we have to look at
} device_t;

static device_t devices[MAX_DEVICES];
static int controller_works;
static int port_done;           // We have dealt with what is connected to the controller

// ---- Requests ----

static int request(const device_t *device, unsigned char type, unsigned char number,
                   unsigned int value, unsigned int index, void *data, unsigned int length) {
    usb_request_t r = { type, number, value, index, length };
    return usb_control(&device->target, &r, data);
}

// ---- Hubs ----

static int hub_port_status(const device_t *hub, unsigned int port, unsigned int *status) {
    unsigned char data[4];
    if (request(hub, PORT_GET_STATUS, 0, port, data, 4) != 4) return -1;
    *status = data[0] | data[1] << 8 | data[2] << 16 | (unsigned int)data[3] << 24;
    return 0;
}

static int hub_port_reset(const device_t *hub, unsigned int port, usb_target_t *target) {
    unsigned int status;
    if (request(hub, PORT_SET_FEATURE, FEATURE_RESET, port, 0, 0) < 0) return USB_ERROR;
    unsigned long start = timer_get_us();
    do {
        task_sleep(10);
        if (hub_port_status(hub, port, &status) != 0) return USB_ERROR;
        if (timer_get_us() - start > 500000) return USB_ERROR;
    } while (!(status & HUB_RESET_CHANGED));
    request(hub, PORT_CLEAR_FEATURE, FEATURE_CHANGES + 4, port, 0, 0);
    if (!(status & HUB_CONNECTED) || !(status & HUB_ENABLED)) return USB_ERROR;
    task_sleep(20);

    target->address = 0;
    target->low_speed = (status & HUB_LOW_SPEED) != 0;
    target->packet_size = 8;
    return 0;
}

static int start_hub(device_t *hub) {
    unsigned char data[8];
    if (request(hub, HUB_GET_DESCRIPTOR, DESCRIPTOR_HUB << 8, 0, data, 8) < 7) return -1;
    hub->ports = data[2] < 31 ? data[2] : 31;
    for (unsigned int port = 1; port <= hub->ports; port++)
        request(hub, PORT_SET_FEATURE, FEATURE_POWER, port, 0, 0);
    task_sleep(data[5] * 2 + 100);      // Until the power is good, and devices have woken up
    // Look at all ports
    hub->changed = (1u << hub->ports) - 1;
    hub->changed <<= 1;
    return 0;
}

// ---- Coming and going ----

static void let_go(device_t *device) {
    if (device->poll >= 0) usb_poll_close(device->poll);
    if (device->kind == KIND_KEYBOARD) keyboard_gone(&device->keyboard);
    if (device->kind == KIND_NETWORK) usb_net_gone();
    device->kind = KIND_NONE;
}

static void remove_device(device_t *device) {
    // Those behind it first
    for (int depth = MAX_DEPTH; depth > (int)device->depth; depth--)
        for (int i = 0; i < MAX_DEVICES; i++) {
            device_t *other = &devices[i];
            if (other->kind == KIND_NONE || other->depth != depth) continue;
            device_t *up = other;
            while (up && up != device) up = up->hub;
            if (up) let_go(other);
        }
    let_go(device);
}

// Look for a keyboard in the description of a configuration, or for a hub. Fills in the
// rest of the device. What it says isn't trusted. Returns the packet size of the endpoint
// with news, or 0 if it is something else.
static unsigned int find_interface(device_t *device, const unsigned char *data, int size) {
    kind_t kind = KIND_OTHER;
    for (int i = 0; i + 2 <= size && data[i] >= 2 && i + data[i] <= size; i += data[i]) {
        const unsigned char *d = &data[i];
        if (d[1] == DESCRIPTOR_INTERFACE && d[0] >= 9) {
            kind = KIND_OTHER;
            if (d[3] != 0) continue;            // Another variant of the same interface
            if ((d[5] << 16 | d[6] << 8 | d[7]) == CLASS_KEYBOARD) kind = KIND_KEYBOARD;
            if (d[5] == CLASS_HUB) kind = KIND_HUB;
            device->interface = d[2];
        } else if (d[1] == DESCRIPTOR_ENDPOINT && d[0] >= 7 && kind != KIND_OTHER) {
            unsigned int packet_size = (d[4] | d[5] << 8) & 0x7FF;
            // From the device to us, and of the kind "interrupt"
            if (!(d[2] & 0x80) || (d[3] & 3) != 3 ||
                packet_size == 0 || packet_size > USB_MAX_REPORT)
                continue;
            device->endpoint = d[2] & 0xF;
            device->kind = kind;
            return packet_size;
        }
    }
    return 0;
}

// A device listens to address 0. Returns 0, or -1 if it doesn't answer as it should.
static int set_up_device(device_t *device) {
    static unsigned char data[USB_MAX_DATA];

    // The first 8 bytes say how big its packets can be
    if (request(device, GET_DESCRIPTOR, DESCRIPTOR_DEVICE << 8, 0, data, 8) != 8) return -1;
    unsigned int packet_size = data[7];
    if (packet_size != 8 && packet_size != 16 && packet_size != 32 && packet_size != 64) return -1;
    device->target.packet_size = packet_size;
    if (usb_set_address(&device->target, device - devices + 1) != 0) return -1;

    if (request(device, GET_DESCRIPTOR, DESCRIPTOR_DEVICE << 8, 0, data, 18) != 18) return -1;
    device->vendor = data[8] | data[9] << 8;
    device->product = data[10] | data[11] << 8;

    // A device can offer several configurations, and we choose the first one that we know. Network
    // adapters use that: one is for Windows, and another one is the standard.
    unsigned int configs = data[17] < MAX_CONFIGS ? data[17] : MAX_CONFIGS;
    unsigned int configuration = 0, report_size = 0;
    for (unsigned int i = 0; i < configs && device->kind == KIND_OTHER; i++) {
        unsigned int which = DESCRIPTOR_CONFIG << 8 | i;
        if (request(device, GET_DESCRIPTOR, which, 0, data, 9) != 9) return -1;
        unsigned int size = data[2] | data[3] << 8;
        configuration = data[5];
        if (size < 9) return -1;
        if (size > sizeof(data)) size = sizeof(data);
        int got = request(device, GET_DESCRIPTOR, which, 0, data, size);
        if (got < 9) return -1;
        report_size = find_interface(device, data, got);
        if (device->kind == KIND_OTHER && usb_net_find(&device->net, data, got)) {
            device->kind = KIND_NETWORK;
            device->endpoint = device->net.status;
            report_size = device->net.status_size;
        }
    }
    if (device->kind == KIND_OTHER) return 0;   // We can't use it, so it stays switched off
    if (device->kind == KIND_HUB && device->depth >= MAX_DEPTH) {
        device->kind = KIND_OTHER;
        return 0;
    }

    if (request(device, SET_CONFIGURATION, configuration, 0, 0, 0) < 0) return -1;
    if (device->kind == KIND_KEYBOARD) {
        // Some keyboards don't know these two, because they have only one way to work
        request(device, KEYBOARD_PROTOCOL, 0, device->interface, 0, 0);
        request(device, KEYBOARD_SET_IDLE, 0, device->interface, 0, 0);     // Only tell changes
        keyboard_reset(&device->keyboard);
        device->lights = 0xFF;      // Unknown
    } else if (device->kind == KIND_NETWORK) {
        ethernet_status_t status;
        ethernet_status(&status);
        if (status.adapter) {       // We only use one of them
            device->kind = KIND_OTHER;
            return 0;
        }
        if (usb_net_start(&device->net, &device->target) != 0) return -1;
        if (!device->endpoint) return 0;
    } else if (start_hub(device) != 0) {
        return -1;
    }
    device->poll = usb_poll_open(&device->target, device->endpoint, report_size);
    if (device->poll < 0 && device->kind != KIND_NETWORK) device->kind = KIND_OTHER;  // Too many
    return 0;
}

// Something is connected to a hub's port, or to the controller if hub is 0
static void add_device(device_t *hub, unsigned int port) {
    device_t *device = 0;
    for (int i = 0; i < MAX_DEVICES && !device; i++)
        if (devices[i].kind == KIND_NONE) device = &devices[i];
    if (!device) return;

    task_sleep(100);        // The plug can bounce
    for (int attempt = 0; attempt < 3; attempt++) {
        device->kind = KIND_OTHER;
        device->hub = hub;
        device->port = port;
        device->depth = hub ? hub->depth + 1 : 1;
        device->poll = -1;
        device->errors = 0;
        device->ports = 0;
        device->changed = 0;
        int result = hub ? hub_port_reset(hub, port, &device->target)
                         : usb_port_reset(&device->target);
        if (result == 0 && set_up_device(device) == 0) return;
        device->kind = KIND_NONE;
        if (!usb_port_connected()) return;
        task_sleep(100);
    }
}

static void check_hub_port(device_t *hub, unsigned int port) {
    unsigned int status;
    if (hub_port_status(hub, port, &status) != 0) return;
    for (int i = 0; i < CHANGES; i++)
        if (status & (1u << (16 + i)))
            request(hub, PORT_CLEAR_FEATURE, FEATURE_CHANGES + i, port, 0, 0);

    device_t *old = 0;
    for (int i = 0; i < MAX_DEVICES; i++)
        if (devices[i].kind != KIND_NONE && devices[i].hub == hub && devices[i].port == port)
            old = &devices[i];
    // The hub switches a port off after errors. Then we have to start again, too.
    int restart = (status & HUB_CONNECT_CHANGED) ||
                  ((status & HUB_ENABLE_CHANGED) && !(status & HUB_ENABLED));
    if (old && (restart || old->errors >= MAX_ERRORS || !(status & HUB_CONNECTED))) {
        remove_device(old);
        old = 0;
    }
    if (!old && (status & HUB_CONNECTED)) add_device(hub, port);
}

// ---- The task ----

// A device doesn't answer. Most likely it was just unplugged. If it is still there, start again with it.
static void give_up(device_t *device) {
    device->errors = MAX_ERRORS;
    if (device->hub) device->hub->changed |= 1u << device->port;
    else             port_done = 0;
}

// Returns 1 if there can be more.
static int handle_news(device_t *device) {
    unsigned char data[USB_MAX_REPORT];
    int size = usb_poll_read(device->poll, data);
    if (size == USB_NOTHING) {
        device->errors = 0;
    } else if (size == USB_STALL &&
               request(device, CLEAR_ENDPOINT, 0, device->endpoint | 0x80, 0, 0) >= 0) {
        device->errors++;
        usb_poll_restart(device->poll);
    } else if (size < 0) {
        device->errors++;
    } else {
        device->errors = 0;
        if (device->kind == KIND_KEYBOARD) {
            keyboard_report(&device->keyboard, data, size);
        } else if (device->kind == KIND_NETWORK) {
            usb_net_status(data, size);
            return 0;       // Some say the same thing again and again
        } else {
            unsigned int changed = 0;
            for (int i = 0; i < size && i < 4; i++) changed |= (unsigned int)data[i] << (i * 8);
            device->changed |= changed;
        }
    }

    if (device->errors < MAX_ERRORS) return size >= 0;
    give_up(device);
    return 0;
}

// Send and receive frames
static void update_network(void) {
    if (usb_net_work() == 0) return;
    usb_net_gone();
    for (int i = 0; i < MAX_DEVICES; i++)
        if (devices[i].kind == KIND_NETWORK) give_up(&devices[i]);
}

// Handle everything that has changed. Returns 1 if something had.
static int update(void) {
    // If a device doesn't work at all, we leave it alone until it is plugged in again
    int has_device = 0;
    for (int i = 0; i < MAX_DEVICES; i++)
        has_device |= devices[i].kind != KIND_NONE;
    if (usb_port_changed() || (has_device && !usb_port_enabled())) port_done = 0;
    if (!port_done) {
        for (int i = 0; i < MAX_DEVICES; i++)
            if (devices[i].kind != KIND_NONE && !devices[i].hub) remove_device(&devices[i]);
        if (!usb_port_connected()) return 0;
        add_device(0, 1);
        port_done = 1;
        return 1;
    }

    int busy = 0;
    for (int i = 0; i < MAX_DEVICES; i++) {
        device_t *device = &devices[i];
        if (device->kind == KIND_NONE || device->poll < 0) continue;
        // QEMU's keyboard has a queue, and can answer several times at once
        for (int n = 0; n < MAX_NEWS && handle_news(device); n++) { }
        if (device->kind == KIND_KEYBOARD && device->lights != keyboard_lights()) {
            device->lights = keyboard_lights();     // Before, so that we try only once
            request(device, KEYBOARD_SET_REPORT, 0x0200, device->interface, &device->lights, 1);
        }
        // Only one port, so that the keyboards get their turn in between
        for (unsigned int port = 0; device->kind == KIND_HUB && port <= device->ports; port++) {
            if (!(device->changed & (1u << port))) continue;
            device->changed &= ~(1u << port);
            busy = 1;
            if (port > 0) {
                check_hub_port(device, port);
            } else {        // The hub itself: its power. We only say that we have seen it.
                request(device, HUB_CLEAR_FEATURE, 0, 0, 0, 0);
                request(device, HUB_CLEAR_FEATURE, 1, 0, 0, 0);
            }
            break;
        }
    }
    return busy;
}

static int count_devices(kind_t kind) {
    int count = 0;
    for (int i = 0; i < MAX_DEVICES; i++)
        count += devices[i].kind == kind;
    return count;
}

static void usb_loop(void) {
    unsigned long next = 0;             // When to ask for news again
    while (1) {
        unsigned int seen = usb_event.count;
        update_network();
        unsigned long now = timer_get_us();
        if (now >= next) {
            if (update()) continue;
            keyboard_tick();
            now = timer_get_us();
            next = now + (count_devices(KIND_NONE) < MAX_DEVICES ? BUSY_MS : IDLE_MS) * 1000;
        }
        event_wait(&usb_event, seen, (next - now + 999) / 1000);
    }
}

void usb_init(void) {
    static task_t task;
    uart_puts("Looking for USB devices...\n  ");
    if (usb_host_init() != 0) {
        uart_puts("No USB controller that works\n");
        return;
    }
    controller_works = 1;

    // A device needs a moment after its power is on
    for (int i = 0; i < 10 && !usb_port_connected(); i++) task_sleep(30);
    unsigned long start = timer_get_us();
    while (update() && timer_get_us() - start < 5000000) { }

    int keyboards = count_devices(KIND_KEYBOARD);
    int network = count_devices(KIND_NETWORK);
    if (keyboards + network == 0) {
        uart_puts("No keyboard or network adapter yet. You can plug them in later\n");
    } else {
        uart_puts("Found ");
        if (keyboards) {
            uart_put_dec(keyboards);
            uart_puts(keyboards == 1 ? " keyboard" : " keyboards");
        }
        if (network) uart_puts(keyboards ? " and a network adapter" : "a network adapter");
        uart_puts("\n");
    }
    task.urgent = 1;
    task_start_service(&task, usb_loop, "usb");
}

// ---- For the monitor ----

static void put_id(unsigned int id) {
    static const char digits[] = "0123456789abcdef";
    for (int shift = 12; shift >= 0; shift -= 4) uart_putc(digits[(id >> shift) & 0xF]);
}

static void print_network(void) {
    static const char digits[] = "0123456789abcdef";
    ethernet_status_t status;
    ethernet_status(&status);
    uart_puts("  Address ");
    for (int i = 0; i < 6; i++) {
        if (i) uart_putc(':');
        uart_putc(digits[status.mac[i] >> 4]);
        uart_putc(digits[status.mac[i] & 15]);
    }
    uart_puts(status.link ? ", received " : ", no cable, received ");
    uart_put_dec(status.received);
    uart_puts(" frames, sent ");
    uart_put_dec(status.sent);
    uart_puts(", errors ");
    uart_put_dec(status.errors);
    uart_puts("\n");
}

void usb_print_devices(void) {
    static const char *const names[] = { "", "other (no driver)", "keyboard", "hub", "network adapter" };
    int count = 0;
    if (!controller_works) {
        uart_puts("No USB controller that works\n");
        return;
    }
    for (int i = 0; i < MAX_DEVICES; i++) {
        const device_t *device = &devices[i];
        if (device->kind == KIND_NONE) continue;
        count++;
        uart_puts("Device ");
        uart_put_dec(i + 1);
        uart_puts(": ");
        uart_puts(names[device->kind]);
        uart_puts(device->target.low_speed ? ", low speed, ID " : ", ID ");
        put_id(device->vendor);
        uart_puts(":");
        put_id(device->product);
        if (device->hub) {
            uart_puts(", at port ");
            uart_put_dec(device->port);
            uart_puts(" of device ");
            uart_put_dec(device->hub - devices + 1);
        }
        uart_puts("\n");
        if (device->kind == KIND_NETWORK) print_network();
    }
    if (!count) uart_puts("Nothing is connected\n");
}
