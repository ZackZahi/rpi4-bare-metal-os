// ethernet.h - Sending and receiving Ethernet frames
//
// This is what the driver of a network adapter does for the rest of the OS. There is one such driver,
// usb_net.c. Whoever uses this knows nothing about USB, so a driver for another adapter only
// has to offer the same.
//
// There is at most one adapter. It can come and go at any time.

#ifndef ETHERNET_H
#define ETHERNET_H

#include "task.h"

#define ETHERNET_FRAME_MAX  1514    // 14 bytes header, 1500 data. The adapter adds the checksum.

typedef struct {
    unsigned int adapter;           // 0 if there is none. Each new one has another number.
    int link;                       // Is the cable connected?
    unsigned char mac[6];           // Its address
    unsigned long received, sent;   // Frames, since the OS started
    unsigned long received_bytes, sent_bytes;
    unsigned long errors;
} ethernet_status_t;

void ethernet_status(ethernet_status_t *status);

// A frame has arrived, there is room again to send one, or the adapter or the link has changed
extern event_t ethernet_event;

// These are for one task at a time. They don't wait.

// The oldest frame that has arrived, or 0 if there is none. It stays there until ethernet_done().
const void *ethernet_receive(unsigned int *size);
void ethernet_done(void);

// Room for a frame of up to ETHERNET_FRAME_MAX bytes, or 0 if there is no adapter or too much is
// waiting already. Fill it in, and then say how long it is.
void *ethernet_send_buffer(void);
void ethernet_send(unsigned int size);

#endif // ETHERNET_H
