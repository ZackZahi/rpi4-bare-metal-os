// usb.h - USB devices: finds keyboards and network adapters, also behind hubs

#ifndef USB_H
#define USB_H

// Start the controller, look for devices, and print what there is. Then a kernel task takes
// over, which also notices what is plugged in or out later. Only for task 0 while the
// system starts.
void usb_init(void);

// Print all devices (for the monitor's 'usb' command)
void usb_print_devices(void);

#endif // USB_H
