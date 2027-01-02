// usb_host.h - What a USB controller's driver does for usb.c
//
// There is one such driver, dwc2.c. usb.c knows nothing about the controller's registers, so
// a driver for another controller only has to offer these functions.
//
// They are only for one task at a time: the kernel's own while the system starts, and then
// the USB task. Most of them sleep. Only usb_handle_irq() is for the interrupt handler.

#ifndef USB_HOST_H
#define USB_HOST_H

#include "task.h"

// A device, as far as the controller has to know it
typedef struct {
    unsigned int address;       // 0 until it has one
    int low_speed;
    unsigned int packet_size;   // For control transfers
} usb_target_t;

// The 8 bytes that start a control transfer, in this order
typedef struct {
    unsigned char type;         // Bit 7: the device sends the data
    unsigned char request;
    unsigned short value;
    unsigned short index;
    unsigned short length;      // Bytes of data, at most USB_MAX_DATA
} usb_request_t;

#define USB_MAX_DATA    1024
#define USB_MAX_REPORT  64

// Results below 0
#define USB_ERROR   -1          // No answer, or a broken one
#define USB_STALL   -2          // The device says no
#define USB_NOTHING -3          // usb_poll_read(): it has nothing new

// Start the controller. Returns 0, or -1 if there is none that works.
// Only for task 0 while the system starts, because it asks the firmware.
int usb_host_init(void);

// The controller's own port. There is one, which can have a hub.
int usb_port_connected(void);
int usb_port_changed(void);     // Something was plugged in or out since the last reset
int usb_port_enabled(void);     // It works. The controller switches it off after some errors.
// Reset what is connected, so that it listens to address 0. Returns 0 or USB_ERROR.
int usb_port_reset(usb_target_t *device);

// Send a request and its data, or receive the data. Returns how many bytes, or an error.
int usb_control(const usb_target_t *device, const usb_request_t *request, void *data);

// Give the device that listens to address 0 a new address. Returns 0 or an error.
int usb_set_address(usb_target_t *device, unsigned int address);

// Ask an endpoint again and again if it has something new ("interrupt transfers", although
// it is us who ask). Returns a number for it, or -1 if there are too many.
int usb_poll_open(const usb_target_t *device, unsigned int endpoint, unsigned int packet_size);

// Get an answer, if there is one, and ask again. Doesn't wait. data: USB_MAX_REPORT bytes.
// Returns how many bytes, or an error.
int usb_poll_read(int poll, void *data);
void usb_poll_restart(int poll);    // After USB_STALL, once the endpoint works again
void usb_poll_close(int poll);

// Send or receive much data ("bulk transfers"). Unlike the other kinds, they happen on their own:
// start one, do something else, and usb_event says when it is time to look how it went.
// Returns a number for this endpoint of the device, or -1 if there are too many.
int usb_bulk_open(const usb_target_t *device, unsigned int endpoint, int in,
                  unsigned int packet_size);

// buffer: where the data is or has to go. The controller uses it directly, so it has to be there until
// the transfer has ended or is stopped, and be aligned to 64 bytes. To receive, size must be a
// multiple of 64, and the transfer ends when the buffer is full or the device has
// no more: with a packet that isn't full, or is empty.
void usb_bulk_start(int bulk, void *buffer, unsigned int size);

// Returns how many bytes it has moved, USB_NOTHING if it is still busy, or another error
int usb_bulk_result(int bulk);
void usb_bulk_restart(int bulk);    // After USB_STALL, once the endpoint works again
void usb_bulk_close(int bulk);      // Also stops a transfer

extern event_t usb_event;           // A bulk transfer has ended
void usb_handle_irq(void);

#endif // USB_HOST_H
