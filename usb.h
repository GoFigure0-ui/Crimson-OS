/* usb.h — the USB core: finds the devices plugged into each USB controller
   (through hubs too), gives each an address, and hands them to drivers.

   Controller drivers (uhci.c, and later others) fill in a struct usb_hc
   with the few operations the core needs, so the core and the device
   drivers don't care which kind of controller a device is on. */
#ifndef USB_H
#define USB_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

enum usb_speed { USB_LOW = 0, USB_FULL = 1, USB_HIGH = 2 };   /* 1.5, 12 and 480 Mbit/s */

/* The 8-byte packet that starts every control transfer. */
struct usb_setup {
    uint8_t  type;      /* direction (bit 7: 1 = device to host), kind, recipient */
    uint8_t  request;   /* e.g. GET_DESCRIPTOR */
    uint16_t value;
    uint16_t index;
    uint16_t length;    /* bytes in the data stage */
} __attribute__((packed));

#define USB_MAX_DEPTH   5    /* hubs can be chained, but not forever */
#define USB_MAX_DEVICES 16
#define USB_HUB_PORTS   16
#define USB_MAX_HCS     4

struct usb_hc;

struct usb_device {
    struct usb_hc *hc;          /* the controller it's on */
    uint8_t  address;           /* 1-127, unique per controller; 0 until assigned */
    enum usb_speed speed;
    uint8_t  max_packet0;       /* largest packet endpoint 0 accepts */
    uint16_t vendor_id, product_id;
    uint8_t  device_class;
    uint8_t  depth;             /* 1 = plugged straight into the controller */
    uint8_t  path[USB_MAX_DEPTH];  /* port numbers from the controller down, e.g. 2.2 */
    char     product[41];       /* the device's own name for itself */
    const char *kind;           /* "keyboard", "hub", ... */
    uint8_t  parts[4][3];       /* (Ed11 V2) its first interfaces: class, subclass, protocol */
    uint8_t  nparts;
    uint8_t  hub_ports;         /* for hubs */
    bool     in_use;            /* a driver has taken it */
    bool     here;              /* (Ed11 V2) plugged in: this place in the table is taken */
    uint8_t  tries[USB_HUB_PORTS];  /* for hubs: how often each port was tried (usb_watch) */
};

struct usb_hc {
    const char *name;           /* e.g. "UHCI" */
    uint32_t io_base;
    int      root_ports;
    uint8_t  tries[8];          /* (Ed11 V2) how often each root port was tried (usb_watch) */
    void    *priv;              /* the controller driver's own data */

    /* Resets root port `port` (0-based). True if a device is there and now
       enabled; *speed says how fast it is. */
    bool (*port_reset)(struct usb_hc *hc, int port, enum usb_speed *speed);
    /* (Ed11 V2) Is something plugged in there? Is the port on, and was something plugged in or out
       since the last look (or reset)? */
    bool (*port_connected)(struct usb_hc *hc, int port, bool *enabled, bool *changed);
    void (*port_off)(struct usb_hc *hc, int port);
    /* A control transfer to endpoint 0. Returns bytes transferred in the
       data stage, or -1 on error. */
    int  (*control)(struct usb_hc *hc, const struct usb_device *dev,
                    const struct usb_setup *setup, void *data);
    /* Starts polling an interrupt IN endpoint. Returns a pipe number, or -1. */
    int  (*int_start)(struct usb_hc *hc, const struct usb_device *dev,
                      uint8_t endpoint, uint16_t max_packet, uint16_t length);
    /* If a new packet has arrived on the pipe, copies it to buf and returns
       true. Never waits. Safe to call from an interrupt handler. */
    bool (*int_poll)(struct usb_hc *hc, int pipe, void *buf);
    void (*int_stop)(struct usb_hc *hc, int pipe);      /* (Ed11 V2) the device has gone */
};

void usb_take_from_bios(void);          /* (Ed11 V2) before the PS/2 keyboard is looked for: with interrupts on, needs no memory */
void usb_init(void);                    /* call once at boot, after pci_init() and with interrupts on */
void usb_watch(void);                   /* (Ed11 V2) then this: a thread that notices what's plugged in and pulled out later */
void usb_register_hc(struct usb_hc *hc);/* for controller drivers */

size_t usb_hc_count(void);
const struct usb_hc *usb_hc_at(size_t i);
const struct usb_device *usb_device_at(size_t i);    /* i < USB_MAX_DEVICES; NULL: nothing there */

/* A control transfer with the setup packet's fields as arguments. */
int usb_control(const struct usb_device *dev, uint8_t type, uint8_t request,
                uint16_t value, uint16_t index, uint16_t length, void *data);

#endif
