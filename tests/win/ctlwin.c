/* ctlwin.c — (Ed9 V10) Windows' standard controls on Crimson, built
   unchanged by MinGW-w64 (-mwindows): a text box, a check box, radio
   buttons, a list, push buttons, labels; a second window that closes by
   itself; and a MessageBox. Tab moves between the controls (it calls
   IsDialogMessage, as many programs do). What it sees is also printed to
   the terminal it was started from. */
#include <windows.h>
#include <stdio.h>

enum { ID_NAME = 10, ID_SUB, ID_RED, ID_GREEN, ID_BLUE, ID_LIST, ID_SHOW, ID_SHOWN, ID_NEW, ID_ABOUT, ID_SECOND_BTN = 30, ID_SECOND_LBL };
static HWND main_wnd, second;
static int second_clicks;

static HWND make(const char *cls, const char *text, DWORD style, int x, int y, int w, int h, HWND parent, int id) {
    return CreateWindowExA(0, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h, parent, (HMENU)(INT_PTR)id, GetModuleHandleA(NULL), NULL);
}

static LRESULT CALLBACK second_proc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    if (m == WM_CREATE) {
        make("BUTTON", "Click me", WS_TABSTOP, 20, 20, 120, 30, w, ID_SECOND_BTN);
        make("STATIC", "Clicks: 0", 0, 20, 64, 200, 20, w, ID_SECOND_LBL);
        return 0;
    }
    if (m == WM_COMMAND && LOWORD(wp) == ID_SECOND_BTN) {
        char t[32];
        snprintf(t, sizeof t, "Clicks: %d", ++second_clicks);
        SetDlgItemTextA(w, ID_SECOND_LBL, t);
        printf("Second window: %s\n", t);
        return 0;
    }
    if (m == WM_DESTROY) { printf("The second window closed; the first is still here.\n"); second = NULL; return 0; }
    return DefWindowProcA(w, m, wp, lp);
}

static LRESULT CALLBACK main_proc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
        case WM_CREATE: {
            make("STATIC", "Name:", 0, 16, 18, 60, 20, w, -1);
            make("EDIT", "", WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL, 80, 14, 200, 24, w, ID_NAME);
            make("BUTTON", "Subscribe", WS_TABSTOP | BS_AUTOCHECKBOX, 16, 52, 140, 22, w, ID_SUB);
            make("BUTTON", "Colour", BS_GROUPBOX, 16, 82, 140, 106, w, -1);
            make("BUTTON", "Red", WS_TABSTOP | WS_GROUP | BS_AUTORADIOBUTTON, 28, 104, 110, 22, w, ID_RED);
            make("BUTTON", "Green", BS_AUTORADIOBUTTON, 28, 130, 110, 22, w, ID_GREEN);
            make("BUTTON", "Blue", BS_AUTORADIOBUTTON, 28, 156, 110, 22, w, ID_BLUE);
            CheckRadioButton(w, ID_RED, ID_BLUE, ID_RED);
            HWND list = make("LISTBOX", "", WS_TABSTOP | WS_BORDER | LBS_NOTIFY, 180, 52, 160, 136, w, ID_LIST);
            const char *fruit[] = { "Apple", "Banana", "Cherry", "Damson", "Elderberry" };
            for (int i = 0; i < 5; i++) SendMessageA(list, LB_ADDSTRING, 0, (LPARAM)fruit[i]);
            make("BUTTON", "Show", WS_TABSTOP | BS_DEFPUSHBUTTON, 360, 14, 130, 30, w, ID_SHOW);
            make("BUTTON", "New window", WS_TABSTOP, 360, 52, 130, 30, w, ID_NEW);
            make("BUTTON", "About", WS_TABSTOP, 360, 90, 130, 30, w, ID_ABOUT);
            make("STATIC", "(press Show)", SS_LEFT, 16, 204, 480, 40, w, ID_SHOWN);
            return 0;
        }
        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case ID_SHOW: {
                    char name[64], fruit[32] = "(none)", line[200];
                    GetDlgItemTextA(w, ID_NAME, name, sizeof name);
                    int sub = IsDlgButtonChecked(w, ID_SUB) == BST_CHECKED;
                    const char *colour = IsDlgButtonChecked(w, ID_GREEN) ? "Green" : IsDlgButtonChecked(w, ID_BLUE) ? "Blue" : "Red";
                    int sel = (int)SendDlgItemMessageA(w, ID_LIST, LB_GETCURSEL, 0, 0);
                    if (sel >= 0) SendDlgItemMessageA(w, ID_LIST, LB_GETTEXT, sel, (LPARAM)fruit);
                    snprintf(line, sizeof line, "Name: %s, subscribed: %s, colour: %s, fruit: %s", name[0] ? name : "(empty)", sub ? "yes" : "no", colour, fruit);
                    SetDlgItemTextA(w, ID_SHOWN, line);
                    printf("%s\n", line);
                    return 0;
                }
                case ID_NEW:
                    if (!second) {
                        second = CreateWindowExA(0, "CtlSecond", "Second window", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                                 CW_USEDEFAULT, CW_USEDEFAULT, 280, 140, NULL, NULL, GetModuleHandleA(NULL), NULL);
                        printf("Opened a second window.\n");
                    }
                    return 0;
                case ID_ABOUT: {
                    int r = MessageBoxA(w, "Crimson's own buttons, text boxes,\nlists and windows.", "About ctlwin", MB_OKCANCEL | MB_ICONINFORMATION);
                    printf("About box answered: %s\n", r == IDOK ? "OK" : r == IDCANCEL ? "Cancel" : "?");
                    return 0;
                }
                case ID_LIST:
                    if (HIWORD(wp) == LBN_SELCHANGE) {
                        char t[32];
                        SendDlgItemMessageA(w, ID_LIST, LB_GETTEXT, SendDlgItemMessageA(w, ID_LIST, LB_GETCURSEL, 0, 0), (LPARAM)t);
                        printf("Picked %s\n", t);
                    }
                    return 0;
            }
            break;
        case WM_DESTROY: printf("The main window closed: ctlwin ends.\n"); PostQuitMessage(0); return 0;
    }
    return DefWindowProcA(w, m, wp, lp);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show) {
    (void)prev; (void)cmd;
    WNDCLASSA c = { 0 };
    c.lpfnWndProc = main_proc; c.hInstance = inst; c.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1); c.lpszClassName = "CtlMain";
    c.hCursor = LoadCursor(NULL, IDC_ARROW);
    RegisterClassA(&c);
    c.lpfnWndProc = second_proc; c.lpszClassName = "CtlSecond"; c.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    RegisterClassA(&c);
    main_wnd = CreateWindowExA(0, "CtlMain", "Controls", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, CW_USEDEFAULT, CW_USEDEFAULT,
                               520 + 16, 260 + 39, NULL, NULL, inst, NULL);
    ShowWindow(main_wnd, show);
    MSG msg;
    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        if (IsDialogMessageA(main_wnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    return (int)msg.wParam;
}
