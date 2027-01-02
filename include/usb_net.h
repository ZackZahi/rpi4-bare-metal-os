// usb_net.h - Driver for USB network adapters that speak "CDC Ethernet" (ECM)
//
// That is a standard, so this isn't for one brand. The rest of the OS uses it through ethernet.h. The
// functions here are only for usb.c, in the USB task.

#ifndef USB_NET_H
#define USB_NET_H

#include "usb_host.h"

// What the adapter says about itself
typedef struct {
    unsigned char control_interface;
    unsigned char data_interface;
    unsigned char data_setting;         // The variant of that interface which is switched on
    unsigned char mac_text;             // Number of the text with its address
    unsigned char in, out;              // Endpoints for the frames
    unsigned char in_size, out_size;    // Their packets
    unsigned char status;               // Endpoint that tells us about the cable, or 0
    unsigned char status_size;
} usb_net_t;

// Look for such an adapter in the description of a configuration. What that says isn't trusted.
// Returns 1 and fills in net if there is one.
int usb_net_find(usb_net_t *net, const unsigned char *data, int size);

// Switch it on. Its configuration is chosen already. Returns 0, or -1 if that fails or if we have
// another one.
int usb_net_start(const usb_net_t *net, const usb_target_t *device);

void usb_net_gone(void);

// Send and receive what there is. Doesn't wait. Returns 0, or -1 if the adapter doesn't work any more.
int usb_net_work(void);

// It has sent something from its status endpoint
void usb_net_status(const unsigned char *data, int size);

#endif // USB_NET_H
