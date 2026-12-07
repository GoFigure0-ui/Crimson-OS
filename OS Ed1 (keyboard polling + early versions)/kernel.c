/* kernel.c — prints to the screen and serial port, and reads the keyboard
   by polling the PS/2 controller. */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* ---------- Port I/O ---------- */
static inline void outb(uint16_t port, uint8_t val) {
    __asm__ volatile ("outb %0, %1" : : "a"(val), "Nd"(port));
}
static inline uint8_t inb(uint16_t port) {
    uint8_t ret;
    __asm__ volatile ("inb %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

/* ---------- Serial (COM1) ---------- */
#define COM1 0x3F8

static void serial_init(void) {
    outb(COM1 + 1, 0x00);  /* disable interrupts */
    outb(COM1 + 3, 0x80);  /* enable divisor latch */
    outb(COM1 + 0, 0x03);  /* divisor 3 -> 38400 baud */
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03);  /* 8 bits, no parity, 1 stop bit */
    outb(COM1 + 2, 0xC7);  /* enable FIFO */
    outb(COM1 + 4, 0x0B);  /* RTS/DSR set */
}
static void serial_putc(char c) {
    while ((inb(COM1 + 5) & 0x20) == 0) { }  /* wait for transmit buffer */
    outb(COM1, (uint8_t)c);
}

/* ---------- VGA text mode: 80x25 cells at 0xB8000 ---------- */
#define VGA_WIDTH  80
#define VGA_HEIGHT 25
static volatile uint16_t *const vga = (uint16_t *)0xB8000;
static size_t row = 0, col = 0;
static uint8_t color = 0x0F;  /* high 4 bits = background, low 4 bits = foreground */

static uint16_t vga_cell(char c) { return (uint16_t)(uint8_t)c | (uint16_t)color << 8; }

static void vga_clear(void) {
    for (size_t i = 0; i < VGA_WIDTH * VGA_HEIGHT; i++)
        vga[i] = vga_cell(' ');
}

/* Turn on the blinking hardware cursor and move it to (row, col). */
static void vga_enable_cursor(void) {
    outb(0x3D4, 0x0A); outb(0x3D5, (inb(0x3D5) & 0xC0) | 14);  /* cursor start line */
    outb(0x3D4, 0x0B); outb(0x3D5, (inb(0x3D5) & 0xE0) | 15);  /* cursor end line */
}
static void vga_update_cursor(void) {
    uint16_t pos = (uint16_t)(row * VGA_WIDTH + col);
    outb(0x3D4, 0x0F); outb(0x3D5, (uint8_t)(pos & 0xFF));
    outb(0x3D4, 0x0E); outb(0x3D5, (uint8_t)(pos >> 8));
}

/* Move every line up by one and blank the bottom line. */
static void vga_scroll(void) {
    for (size_t i = 0; i < VGA_WIDTH * (VGA_HEIGHT - 1); i++)
        vga[i] = vga[i + VGA_WIDTH];
    for (size_t x = 0; x < VGA_WIDTH; x++)
        vga[(VGA_HEIGHT - 1) * VGA_WIDTH + x] = vga_cell(' ');
    row = VGA_HEIGHT - 1;
}
static void vga_newline(void) {
    col = 0;
    if (++row == VGA_HEIGHT) vga_scroll();
}

static void vga_putc(char c) {
    if (c == '\n') {
        vga_newline();
    } else if (c == '\b') {                 /* step back one cell and blank it */
        if (col > 0) col--;
        else if (row > 0) { row--; col = VGA_WIDTH - 1; }
        vga[row * VGA_WIDTH + col] = vga_cell(' ');
    } else {
        vga[row * VGA_WIDTH + col] = vga_cell(c);
        if (++col == VGA_WIDTH) vga_newline();
    }
    vga_update_cursor();
}

/* ---------- Print to both outputs ---------- */
static void kputc(char c) {
    vga_putc(c);
    if (c == '\n')      { serial_putc('\r'); serial_putc('\n'); }
    else if (c == '\b') { serial_putc('\b'); serial_putc(' '); serial_putc('\b'); }
    else                serial_putc(c);
}
static void print(const char *s) {
    for (; *s; s++) kputc(*s);
}

/* ---------- PS/2 keyboard (polling) ----------
   Port 0x64 = controller status (bit 0 set means a byte is waiting).
   Port 0x60 = data: one "scancode" byte per key press or release.
   Tables below map scancode set 1 (the default) to a US keyboard layout.
   0 means "no printable character" (Esc, Ctrl, Alt, Tab, etc.). */
#define KBD_DATA   0x60
#define KBD_STATUS 0x64

static const char keymap[58] = {
    0,   0,   '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b', /* 0x00-0x0E */
    0,   'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n',      /* 0x0F-0x1C */
    0,   'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',           /* 0x1D-0x29 */
    0,   '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0,             /* 0x2A-0x36 */
    '*', 0,   ' '                                                               /* 0x37-0x39 */
};
static const char keymap_shift[58] = {
    0,   0,   '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b',
    0,   'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n',
    0,   'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~',
    0,   '|', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?', 0,
    '*', 0,   ' '
};

#define SC_LSHIFT 0x2A
#define SC_RSHIFT 0x36
#define SC_EXTENDED 0xE0   /* prefix byte for arrow keys, etc. */

static uint8_t kbd_read_scancode(void) {
    while ((inb(KBD_STATUS) & 1) == 0) { }  /* busy-wait until a byte arrives */
    return inb(KBD_DATA);
}

/* Blocks until a printable key is pressed and returns its character. */
static char kbd_getchar(void) {
    static bool shift = false;
    static bool extended = false;

    for (;;) {
        uint8_t sc = kbd_read_scancode();

        if (sc == SC_EXTENDED) { extended = true; continue; }
        if (extended) { extended = false; continue; }   /* ignore arrows etc. for now */

        bool released = sc & 0x80;                      /* top bit set = key released */
        uint8_t key = sc & 0x7F;

        if (key == SC_LSHIFT || key == SC_RSHIFT) { shift = !released; continue; }
        if (released || key >= sizeof(keymap)) continue;

        char c = shift ? keymap_shift[key] : keymap[key];
        if (c) return c;
    }
}

/* ---------- Kernel entry ---------- */
void kernel_main(void) {
    serial_init();
    vga_clear();
    vga_enable_cursor();

    print("Hello from my kernel!\n");
    color = 0x0A;  /* light green */
    print("If you can read this, it booted.\n");
    color = 0x0B;  /* light cyan: change to whatever color you used */
    print("Pretty sweet, huh?\n\n");

    color = 0x0F;
    print("Type something:\n> ");

    size_t line_len = 0;   /* so backspace can't erase the prompt */
    for (;;) {
        char c = kbd_getchar();
        if (c == '\b') {
            if (line_len > 0) { line_len--; kputc('\b'); }
        } else if (c == '\n') {
            line_len = 0;
            print("\n> ");
        } else {
            line_len++;
            kputc(c);
        }
    }
}
