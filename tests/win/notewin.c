/* notewin.c — (Ed9 V10) a small Notepad, built unchanged by MinGW-w64
   (-mwindows): one big text box (Windows' EDIT control), and
     Ctrl+S  save (Save As the first time: comdlg32's box)
     Ctrl+O  open (comdlg32's Open box)
     Ctrl+N  start again
   Cut, copy and paste (Ctrl+X, C, V) go through the clipboard. Closing
   with unsaved changes asks first. What happens is also printed to the
   terminal it was started from. */
#include <windows.h>
#include <commdlg.h>
#include <stdio.h>
#include <stdlib.h>

static HWND frame, edit, status;
static char path[MAX_PATH];

static void set_status(const char *s) { SetWindowTextA(status, s); printf("%s\n", s); }
static void retitle(void) {
    char t[MAX_PATH + 32];
    const char *base = path[0] ? strrchr(path, '\\') : NULL;
    snprintf(t, sizeof t, "%s - Notewin", base ? base + 1 : path[0] ? path : "Untitled");
    SetWindowTextA(frame, t);
}
static int save_as(void) {
    OPENFILENAMEA o = { 0 };
    char name[MAX_PATH] = "";
    o.lStructSize = sizeof o; o.hwndOwner = frame;
    o.lpstrFilter = "Text files (*.txt)\0*.txt\0All files\0*.*\0";
    o.lpstrFile = name; o.nMaxFile = sizeof name; o.lpstrDefExt = "txt";
    o.Flags = OFN_OVERWRITEPROMPT;
    if (!GetSaveFileNameA(&o)) { set_status("Not saved."); return 0; }
    strcpy(path, name);
    return 1;
}
static int save(void) {
    if (!path[0] && !save_as()) return 0;
    int n = GetWindowTextLengthA(edit);
    char *t = malloc(n + 1);
    GetWindowTextA(edit, t, n + 1);
    HANDLE f = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD put = 0;
    int ok = f != INVALID_HANDLE_VALUE && WriteFile(f, t, n, &put, NULL) && put == (DWORD)n;
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    free(t);
    char s[MAX_PATH + 64];
    snprintf(s, sizeof s, ok ? "Saved %s (%d characters)." : "Couldn't save %s.", path, n);
    set_status(s);
    if (ok) { SendMessageA(edit, EM_SETMODIFY, 0, 0); retitle(); }
    return ok;
}
static void open_file(void) {
    OPENFILENAMEA o = { 0 };
    char name[MAX_PATH] = "";
    o.lStructSize = sizeof o; o.hwndOwner = frame;
    o.lpstrFilter = "Text files (*.txt)\0*.txt\0All files\0*.*\0";
    o.lpstrFile = name; o.nMaxFile = sizeof name; o.Flags = OFN_FILEMUSTEXIST;
    if (!GetOpenFileNameA(&o)) { set_status("Nothing opened."); return; }
    HANDLE f = CreateFileA(name, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) { set_status("Couldn't open it."); return; }
    DWORD size = GetFileSize(f, NULL), got = 0;
    char *t = malloc(size + 1);
    ReadFile(f, t, size, &got, NULL);
    CloseHandle(f);
    t[got] = 0;
    SetWindowTextA(edit, t);
    free(t);
    strcpy(path, name);
    retitle();
    char s[MAX_PATH + 64];
    snprintf(s, sizeof s, "Opened %s (%lu characters).", path, got);
    set_status(s);
}
/* Unsaved changes: 1 = go on (saved or not wanted), 0 = stay. */
static int ask_to_save(void) {
    if (!SendMessageA(edit, EM_GETMODIFY, 0, 0)) return 1;
    int r = MessageBoxA(frame, "Save the changes first?", "Notewin", MB_YESNOCANCEL | MB_ICONWARNING);
    printf("Asked to save changes: %s\n", r == IDYES ? "Yes" : r == IDNO ? "No" : "Cancel");
    if (r == IDCANCEL) return 0;
    return r == IDNO || save();
}

static LRESULT CALLBACK proc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
        case WM_CREATE:
            edit = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", "", WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_WANTRETURN | ES_AUTOVSCROLL,
                                   0, 0, 10, 10, w, (HMENU)1, GetModuleHandleA(NULL), NULL);
            status = CreateWindowExA(0, "STATIC", "Ctrl+S save, Ctrl+O open, Ctrl+N new", WS_CHILD | WS_VISIBLE | SS_LEFT,
                                     0, 0, 10, 10, w, (HMENU)2, GetModuleHandleA(NULL), NULL);
            return 0;
        case WM_SIZE: {
            int cw = LOWORD(lp), ch = HIWORD(lp);
            MoveWindow(edit, 0, 0, cw, ch - 22, TRUE);
            MoveWindow(status, 4, ch - 20, cw - 8, 18, TRUE);
            return 0;
        }
        case WM_SETFOCUS: SetFocus(edit); return 0;
        case WM_CLOSE: if (ask_to_save()) DestroyWindow(w); return 0;
        case WM_DESTROY: printf("Notewin ends.\n"); PostQuitMessage(0); return 0;
    }
    return DefWindowProcA(w, m, wp, lp);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show) {
    (void)prev; (void)cmd;
    WNDCLASSA c = { 0 };
    c.lpfnWndProc = proc; c.hInstance = inst; c.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1); c.lpszClassName = "Notewin";
    RegisterClassA(&c);
    frame = CreateWindowExA(0, "Notewin", "Untitled - Notewin", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 640, 420, NULL, NULL, inst, NULL);
    ShowWindow(frame, show);
    SetFocus(edit);
    MSG msg;
    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && (GetKeyState(VK_CONTROL) & 0x8000)) {
            if (msg.wParam == 'S') { save(); continue; }
            if (msg.wParam == 'O') { if (ask_to_save()) open_file(); continue; }
            if (msg.wParam == 'N') { if (ask_to_save()) { SetWindowTextA(edit, ""); path[0] = 0; retitle(); set_status("New."); } continue; }
        }
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    return (int)msg.wParam;
}
