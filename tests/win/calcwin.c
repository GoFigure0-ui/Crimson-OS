/* calcwin.c — (Ed9 V10) a calculator made of a dialog from its own
   resources (calcwin.rc): DialogBox templates, string resources, buttons
   and a read-only text box, built unchanged by MinGW-w64 (-mwindows).
   Keys: digits, + - * / (Shift+8 is *, Shift+= is +, read with
   GetKeyState as Windows programs do), Enter or = for the answer, Esc to
   clear, Backspace. Each answer is also printed to the terminal. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IDD_CALC 100
#define IDC_SHOW 150
static HWND dlg;
static char entry[32] = "0";
static double acc;
static char op;                       /* waiting: + - * / (or 0) */
static int fresh = 1;                 /* the next digit starts a new number */

static void show(void) { SetDlgItemTextA(dlg, IDC_SHOW, entry); }
static void apply(void) {
    double v = atof(entry);
    switch (op) {
        case '+': acc += v; break;  case '-': acc -= v; break;
        case '*': acc *= v; break;  case '/': acc = v != 0 ? acc / v : 0; break;
        default: acc = v;
    }
    snprintf(entry, sizeof entry, "%.10g", acc);
}
static void key(char c) {
    if (c >= '0' && c <= '9') {
        if (fresh || !strcmp(entry, "0")) entry[0] = 0;
        fresh = 0;
        size_t n = strlen(entry);
        if (n < sizeof entry - 1) { entry[n] = c; entry[n + 1] = 0; }
    } else if (c == '+' || c == '-' || c == '*' || c == '/') {
        if (!fresh || !op) apply();
        op = c; fresh = 1;
    } else if (c == '=') {
        apply(); op = 0; fresh = 1;
        printf("Answer: %s\n", entry);
    } else if (c == 'C') {
        strcpy(entry, "0"); acc = 0; op = 0; fresh = 1;
    } else if (c == '\b') {
        size_t n = strlen(entry);
        if (!fresh && n > 1) entry[n - 1] = 0; else strcpy(entry, "0");
    }
    show();
}
/* The keys, as Windows programs read them: the key's code, and Shift. */
static int key_down(WPARAM vk) {
    int shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    if (vk >= '0' && vk <= '9') { key(shift && vk == '8' ? '*' : (char)vk); return 1; }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) { key((char)('0' + vk - VK_NUMPAD0)); return 1; }
    switch (vk) {
        case VK_OEM_PLUS:  key(shift ? '+' : '='); return 1;
        case VK_OEM_MINUS: case VK_SUBTRACT: key('-'); return 1;
        case VK_OEM_2:     case VK_DIVIDE:   key('/'); return 1;
        case VK_ADD:       key('+'); return 1;
        case VK_MULTIPLY:  key('*'); return 1;
        case VK_RETURN:    key('='); return 1;
        case VK_ESCAPE:    key('C'); return 1;
        case VK_BACK:      key('\b'); return 1;
    }
    return 0;
}

static INT_PTR CALLBACK proc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    (void)lp;
    switch (m) {
        case WM_INITDIALOG: {
            char title[64];
            if (LoadStringA(GetModuleHandleA(NULL), 1, title, sizeof title)) SetWindowTextA(w, title);
            dlg = w;
            show();
            return TRUE;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            if (HIWORD(wp) != BN_CLICKED) return FALSE;   /* (the display's own notices) */
            if (id >= 200 && id <= 209) key((char)('0' + id - 200));
            else if (id == 301) key('+');
            else if (id == 302) key('-');
            else if (id == 303) key('*');
            else if (id == 304) key('/');
            else if (id == 310) key('C');
            else if (id == IDOK) key('=');
            else if (id == IDCANCEL) { printf("Calculator closed.\n"); DestroyWindow(w); PostQuitMessage(0); }
            return TRUE;
        }
    }
    return FALSE;
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int showcmd) {
    (void)prev; (void)cmd;
    HWND d = CreateDialogParamA(inst, MAKEINTRESOURCEA(IDD_CALC), NULL, proc, 0);
    if (!d) { MessageBoxA(NULL, "The dialog wasn't found in the resources.", "calcwin", MB_ICONERROR); return 1; }
    ShowWindow(d, showcmd);
    MSG msg;
    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && (msg.hwnd == d || IsChild(d, msg.hwnd)) && key_down(msg.wParam)) continue;
        if (!IsDialogMessageA(d, &msg)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
    }
    return 0;
}
