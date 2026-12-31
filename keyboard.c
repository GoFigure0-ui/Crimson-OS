/* keyboard.c — IRQ 1 fires on every key press/release. The handler turns
   scancodes into characters and puts them in the key queue of the console
   that has the focus (console.c), where kbd_getchar() reads them. */

#include <stdint.h>
#include <stdbool.h>
#include "keyboard.h"
#include "thread.h"
#include "timer.h"
#include "isr.h"
#include "io.h"
#include "console.h"
#include "hotkeys.h"
#include "entropy.h"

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

static bool shift = false;
static bool ctrl = false;
static bool alt = false;                 /* (Ed9 V10) for programs that ask (GetKeyState) */
#define SC_ALT 0x38
static bool extended = false;
extern bool usbkbd_ctrl_held(void);
bool kbd_ctrl_held(void) { return ctrl || usbkbd_ctrl_held(); }
extern int usbkbd_mods(void);
int kbd_mods(void) { return (shift ? KBD_SHIFT : 0) | (ctrl ? KBD_CTRL : 0) | (alt ? KBD_ALT : 0) | usbkbd_mods(); }

/* Keys go to the console that has the focus (the active window). */
void kbd_push(char c) {
    console_push_key(NULL, c);
}

static void keyboard_irq(struct registers *regs) {
    (void)regs;
    if ((inb(KBD_STATUS) & 0x21) == 0x21) return;   /* a mouse byte: IRQ 12 takes it */
    uint8_t sc = inb(KBD_DATA);  /* must read it, or no further IRQs arrive */

    if (sc == SC_EXTENDED) { extended = true; return; }
    {   /* (Ed11 V3) A key pressed by a person; the repeats of a held one are the keyboard's. */
        static uint8_t down[32];                     /* a bit for each key that's held */
        static uint8_t pause;                        /* the Pause key sends six bytes, none of them a key's */
        uint32_t k = (sc & 0x7F) | (extended ? 0x80 : 0);
        bool shift_too = extended && (k == (0x80 | SC_LSHIFT) || k == (0x80 | SC_RSHIFT));      /* (sent along with the arrows) */
        if (sc == 0xE1) pause = 3;
        if (pause) pause--;
        else if (!shift_too) {
            if (sc & 0x80) down[k / 8] &= (uint8_t)~(1u << k % 8);
            else { if (!(down[k / 8] & 1u << k % 8)) entropy_key(k); down[k / 8] |= (uint8_t)(1u << k % 8); }
        }
    }
    if (sc == 0xAA && !extended && !shift) {   /* (Ed11 V2) not Shift let go but "I've just been plugged in": nothing is held */
        alt = ctrl = false;
        hotkey_key(HK_NONE, false, false, false);
        return;
    }
    /* (Ed11 V2) The shortcuts see each key first. */
    {
        uint8_t k = sc & 0x7F;
        bool down = !(sc & 0x80);
        if (extended ? k == 0x5B || k == 0x5C : false) { extended = false; hotkey_key(HK_WINDOWS, down, false, false); return; }
        if (k == SC_ALT && !down) hotkey_key(HK_NONE, false, false, false);
        enum hotkey h = extended ? (k == SC_EXT_UP ? HK_UP : k == SC_EXT_DOWN ? HK_DOWN : k == SC_EXT_LEFT ? HK_LEFT : k == SC_EXT_RIGHT ? HK_RIGHT : k == 0x1C ? HK_ENTER : HK_OTHER)
                                 : (k == 0x0F ? HK_TAB : k == 0x39 ? HK_SPACE : k == 0x1C ? HK_ENTER : k == 0x3E ? HK_F4 : k == 0x43 ? HK_F9 : k == 0x44 ? HK_F10 : HK_OTHER);
        bool modifier = k == SC_ALT || k == SC_CTRL || (!extended && (k == SC_LSHIFT || k == SC_RSHIFT));
        if (!modifier && !(extended && k == SC_LSHIFT) && hotkey_key(h, down, alt, shift)) { extended = false; return; }
    }
    if (extended) {
        extended = false;
        if ((sc & 0x7F) == SC_CTRL) { ctrl = !(sc & 0x80); return; }   /* right Ctrl */
        if ((sc & 0x7F) == SC_ALT) { alt = !(sc & 0x80); return; }     /* right Alt */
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
    if (key == SC_ALT) { alt = !released; return; }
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

/* Reading keys: each thread from its own console's queue (console.c). */
bool kbd_key_waiting(void) {
    return console_key_waiting();
}

char kbd_getkey(void) {
    return console_read_key();
}

char kbd_getchar(void) {
    for (;;) {
        char c = console_read_key();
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
