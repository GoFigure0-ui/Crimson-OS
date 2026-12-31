/* ps2mouse.c — the PS/2 mouse.

   The keyboard controller (the "8042") has a second port for a mouse. We
   talk to the mouse by writing 0xD4 to the controller's command port and
   then a byte to its data port; the mouse answers 0xFA ("acknowledged").

   Once reporting is on, the mouse sends a 3-byte packet on IRQ 12 each
   time it moves or a button changes:
     byte 0  buttons (bits 0-2), "always 1" (bit 3), sign of x (bit 4) and y (bit 5)
     byte 1  x movement, byte 2  y movement (9-bit numbers with those signs)
   A mouse with a wheel switches to 4-byte packets (the wheel in byte 3)
   after a secret knock: sample rates 200, 100, 80, then it says it's
   type 3 ("IntelliMouse"). */

#include <stdint.h>
#include "ps2mouse.h"
#include "mouse.h"
#include "entropy.h"
#include "io.h"
#include "isr.h"

#define DATA    0x60
#define STATUS  0x64      /* when read */
#define COMMAND 0x64      /* when written */
#define ST_OUT_FULL 0x01  /* a byte is waiting for us */
#define ST_IN_FULL  0x02  /* the controller hasn't taken our last byte yet */
#define ST_AUX      0x20  /* the waiting byte came from the mouse */
#define MOUSE_IRQ   12

static uint8_t packet[4];
static int     have = 0, size = 3;

static bool wait_write(void) {
    for (int i = 0; i < 100000; i++) if (!(inb(STATUS) & ST_IN_FULL)) return true;
    return false;
}
static bool wait_read(void) {
    for (int i = 0; i < 100000; i++) if (inb(STATUS) & ST_OUT_FULL) return true;
    return false;
}
static void controller(uint8_t cmd) { if (wait_write()) outb(COMMAND, cmd); }

/* Sends a byte to the mouse; true if it acknowledged. */
static bool send(uint8_t b) {
    controller(0xD4);
    if (!wait_write()) return false;
    outb(DATA, b);
    for (int tries = 0; tries < 4; tries++) {        /* skip stray bytes until the answer */
        if (!wait_read()) return false;
        if (inb(DATA) == 0xFA) return true;
    }
    return false;
}

static void mouse_irq(struct registers *r) {
    (void)r;
    uint8_t st = inb(STATUS);
    if (!(st & ST_OUT_FULL) || !(st & ST_AUX)) return;
    uint8_t b = inb(DATA);
    if (have == 0 && !(b & 0x08)) return;            /* lost track: wait for a first byte */
    packet[have++] = b;
    if (have < size) return;
    have = 0;
    if (packet[0] & 0xC0) return;                    /* overflowed: ignore */
    int dx = packet[1] - ((packet[0] << 4) & 0x100);
    int dy = packet[2] - ((packet[0] << 3) & 0x100);
    int wheel = size == 4 ? (int8_t)(packet[3] << 4) >> 4 : 0;   /* low 4 bits, signed */
    entropy_mouse(dx, dy);
    mouse_moved(dx, -dy, packet[0] & 0x07, wheel);   /* the mouse counts y upwards */
}

bool ps2mouse_init(void) {
    if (inb(STATUS) == 0xFF) return false;           /* no controller at all */
    for (int i = 0; i < 32 && (inb(STATUS) & ST_OUT_FULL); i++) inb(DATA);

    controller(0xA8);                                /* turn the mouse port on */
    controller(0x20);                                /* read the controller's settings */
    if (!wait_read()) return false;
    uint8_t cfg = inb(DATA);
    cfg |= 0x02;                                     /* IRQ 12 for mouse bytes */
    cfg &= (uint8_t)~0x20;                           /* mouse clock on */
    controller(0x60);
    if (!wait_write()) return false;
    outb(DATA, cfg);

    if (!send(0xF6)) return false;                   /* defaults; no answer = no mouse */

    /* The wheel knock. */
    send(0xF3); send(200);
    send(0xF3); send(100);
    send(0xF3); send(80);
    if (send(0xF2) && wait_read() && inb(DATA) == 3) size = 4;

    if (!send(0xF4)) return false;                   /* start reporting */
    for (int i = 0; i < 32 && (inb(STATUS) & ST_OUT_FULL); i++) inb(DATA);
    mouse_register(size == 4 ? "PS/2 mouse with wheel" : "PS/2 mouse");
    irq_install_handler(MOUSE_IRQ, mouse_irq);
    return true;
}
