/* keyboard.c — IRQ 1 fires on every key press/release. The handler turns
   scancodes into characters and stores them in a small ring buffer, which
   kbd_getchar() reads from. */

#include <stdint.h>
#include <stdbool.h>
#include "keyboard.h"
#include "thread.h"
#include "timer.h"
#include "isr.h"
#include "io.h"
#include "console.h"

#define KBD_DATA    0x60
#define KBD_STATUS  0x64
#define KBD_IRQ     1

#define SC_LSHIFT   0x2A
#define SC_RSHIFT   0x36
#define SC_CTRL     0x1D   /* left Ctrl; right Ctrl is the same code after E0 */
#define SC_EXTENDED 0xE0   /* prefix byte for arrow keys, etc. */

/* Second byte of extended (E0-prefixed) keys we use */
#define SC_EXT_UP        0x48
#define SC_EXT_DOWN      0x50
#define SC_EXT_PAGE_UP   0x49
#define SC_EXT_PAGE_DOWN 0x51
#define SC_EXT_LEFT      0x4B
#define SC_EXT_RIGHT     0x4D
#define SC_EXT_HOME      0x47
#define SC_EXT_END       0x4F
#define SC_EXT_DELETE    0x53


/* Scancode set 1 -> US layout. 0 = no printable character. */
static const char keymap[58] = {
    0,   0x1B, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b',
    '\t', 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n',
    0,   'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',
    0,   '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0,
    '*', 0,   ' '
};
static const char keymap_shift[58] = {
    0,   0x1B, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b',
    '\t', 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n',
    0,   'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~',
    0,   '|', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?', 0,
    '*', 0,   ' '
};

/* Ring buffer: the IRQ handler writes at head, kbd_getchar reads at tail.
   Big enough to hold over a second of text pasted into a serial terminal
   while a program is busy (say, the editor redrawing the screen). */
#define BUF_SIZE 4096
static volatile char buffer[BUF_SIZE];
static volatile uint32_t head = 0, tail = 0;

static bool shift = false;
static bool ctrl = false;
static bool extended = false;

void kbd_push(char c) {
    uint32_t next = (head + 1) % BUF_SIZE;
    if (c && next != tail) {  /* drop the key if the buffer is full */
        buffer[head] = c;
        head = next;
        thread_wake((const void *)buffer);  /* whoever is waiting for a key */
    }
}

static void keyboard_irq(struct registers *regs) {
    (void)regs;
    if ((inb(KBD_STATUS) & 0x21) == 0x21) return;   /* a mouse byte: IRQ 12 takes it */
    uint8_t sc = inb(KBD_DATA);  /* must read it, or no further IRQs arrive */

    if (sc == SC_EXTENDED) { extended = true; return; }
    if (extended) {
        extended = false;
        if ((sc & 0x7F) == SC_CTRL) { ctrl = !(sc & 0x80); return; }   /* right Ctrl */
        if (sc & 0x80) return;   /* key released */
        switch (sc) {
            case SC_EXT_PAGE_UP:   kbd_push(KEY_PAGE_UP);   break;
            case SC_EXT_PAGE_DOWN: kbd_push(KEY_PAGE_DOWN); break;
            case SC_EXT_UP:        kbd_push(shift ? KEY_LINE_UP : KEY_UP);     break;
            case SC_EXT_DOWN:      kbd_push(shift ? KEY_LINE_DOWN : KEY_DOWN); break;
            case SC_EXT_LEFT:      kbd_push(KEY_LEFT);   break;
            case SC_EXT_RIGHT:     kbd_push(KEY_RIGHT);  break;
            case SC_EXT_HOME:      kbd_push(KEY_HOME);   break;
            case SC_EXT_END:       kbd_push(KEY_END);    break;
            case SC_EXT_DELETE:    kbd_push(KEY_DELETE); break;
            default: break;      /* other extended keys: ignored */
        }
        return;
    }

    bool released = sc & 0x80;
    uint8_t key = sc & 0x7F;

    if (key == SC_LSHIFT || key == SC_RSHIFT) { shift = !released; return; }
    if (key == SC_CTRL) { ctrl = !released; return; }
    if (released || key >= sizeof(keymap)) return;

    char c = shift ? keymap_shift[key] : keymap[key];
    if (ctrl && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) c = KEY_CTRL(c);
    kbd_push(c);
}

bool keyboard_init(void) {
    /* With no controller at all, nothing answers on its port and reads
       return 0xFF. Don't wait for a keyboard that isn't there. */
    if (inb(KBD_STATUS) == 0xFF) return false;

    /* Throw away any bytes left over from before boot (e.g. the Enter you
       pressed in GRUB); a full controller buffer would block new IRQs.
       The controller only holds a few, so stop after 32 just in case. */
    for (int i = 0; i < 32 && (inb(KBD_STATUS) & 1); i++) inb(KBD_DATA);
    irq_install_handler(KBD_IRQ, keyboard_irq);
    return true;
}

/* ---------- Typing over the serial port (COM1, IRQ 4) ----------
   Characters from a terminal go into the same buffer as key presses, so
   the shell can't tell them apart. Terminals send Enter as '\r' and
   Backspace as 0x7F, and special keys as "escape sequences":
     ESC [ A  Up       ESC [ C  Right     ESC [ H  Home     ESC [ 3 ~  Delete
     ESC [ B  Down     ESC [ D  Left      ESC [ F  End      ESC [ 1 ~ / 4 ~  Home / End
   Those are translated; other escape sequences are skipped. */
#define SERIAL_IRQ 4

static void serial_irq(struct registers *regs) {
    (void)regs;
    static int escape = 0;   /* 2 = just saw ESC, 1 = saw "ESC [", 3 = saw "ESC [ <digit>" */
    static char digit = 0;
    while (serial_has_char()) {
        char c = serial_read_char();
        if (escape == 2) {
            if (c == '[') { escape = 1; continue; }
            escape = 0;
            kbd_push(KEY_ESC);   /* a lone Esc, followed by an ordinary key */
        }
        if (escape == 1) {
            escape = 0;
            switch (c) {
                case 'A': kbd_push(KEY_UP);    break;
                case 'B': kbd_push(KEY_DOWN);  break;
                case 'C': kbd_push(KEY_RIGHT); break;
                case 'D': kbd_push(KEY_LEFT);  break;
                case 'H': kbd_push(KEY_HOME);  break;
                case 'F': kbd_push(KEY_END);   break;
                default:
                    if (c >= '0' && c <= '9') { digit = c; escape = 3; }
                    break;
            }
            continue;
        }
        if (escape == 3) {
            escape = 0;
            if (c == '~') {
                if (digit == '3') kbd_push(KEY_DELETE);
                else if (digit == '1' || digit == '7') kbd_push(KEY_HOME);
                else if (digit == '4' || digit == '8') kbd_push(KEY_END);
            }
            continue;
        }
        if (c == 0x1B)                 escape = 2;
        else if (c == '\r')            kbd_push('\n');
        else if (c == 0x7F || c == '\b') kbd_push('\b');
        else if (c >= ' ' && c <= '~') kbd_push(c);
        else if (c >= 1 && c <= 26 && c != '\n') kbd_push(c);   /* Tab and Ctrl+letters */
        /* anything else (including the '\n' some terminals send after '\r') is dropped */
    }
}

bool serial_input_init(void) {
    if (!console_serial_present()) return false;
    while (serial_has_char()) serial_read_char();   /* discard anything stale */
    irq_install_handler(SERIAL_IRQ, serial_irq);
    serial_enable_rx_irq();
    return true;
}

/* Waits for the next key from the buffer. */
static char next_key(void) {
    for (;;) {
        /* Check the buffer with interrupts off, so a key can't slip in between
           "buffer is empty" and "go to sleep". "sti; hlt" is safe because sti
           only takes effect after the next instruction. */
        __asm__ volatile ("cli");
        if (head != tail) {
            char c = buffer[tail];
            tail = (tail + 1) % BUF_SIZE;
            __asm__ volatile ("sti");
            return c;
        }
        __asm__ volatile ("sti");
        console_flush();                /* show what's been printed before waiting */
        __asm__ volatile ("cli");
        if (head != tail) continue;
        /* Step aside until a key arrives (kbd_push wakes us), so other
           threads run, or the CPU rests. Interrupts are still off here,
           so a key can't slip in between the check and the wait. */
        thread_wait((const void *)buffer, TIMER_HZ);
        __asm__ volatile ("sti");
    }
}

bool kbd_key_waiting(void) {
    return head != tail;
}

char kbd_getkey(void) {
    return next_key();
}

char kbd_getchar(void) {
    for (;;) {
        char c = next_key();
        /* Scroll keys move the console's view and are not passed on. */
        switch (c) {
            case KEY_PAGE_UP:   console_scroll((int)console_rows() - 1);    break;
            case KEY_PAGE_DOWN: console_scroll(-((int)console_rows() - 1)); break;
            case KEY_LINE_UP:   console_scroll(1);  break;
            case KEY_LINE_DOWN: console_scroll(-1); break;
            default: return c;
        }
    }
}
