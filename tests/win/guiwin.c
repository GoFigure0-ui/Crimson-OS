/* guiwin.c — (Ed9 V6) an ordinary Windows program with a window, built
   unchanged by MinGW-w64 (-mwindows): WinMain, a window class, a message
   loop, painting with GDI, a timer, clicks, keys and a MessageBox.
   What it draws is a check of its own: a RED rectangle (Windows colours
   are blue-green-red inside, so a mix-up would show blue), a GREEN
   circle and a BLUE line. Click to count, type to see the keys, M asks a
   question, the close box ends it with code 0. (Ed9 V9) Shift+C crashes it
   on purpose (a null write), to show the crash report box. */
#include <windows.h>
#include <stdio.h>

static int clicks, seconds, last_answer = -1;
static char typed[32];

static LRESULT CALLBACK proc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_CREATE:
        SetTimer(w, 1, 1000, NULL);
        return 0;
    case WM_TIMER:
        seconds++;
        InvalidateRect(w, NULL, TRUE);
        return 0;
    case WM_LBUTTONDOWN:
        clicks++;
        InvalidateRect(w, NULL, TRUE);
        return 0;
    case WM_CHAR: {
        size_t n = strlen(typed);
        if (n >= sizeof typed - 1) { memmove(typed, typed + 1, n); n--; }
        typed[n] = wp >= 32 && wp < 127 ? (char)wp : '.';
        typed[n + 1] = 0;
        if (wp == 'C') *(volatile int *)0 = 1;           /* (Ed9 V9) crash on purpose */
        if (wp == 'm' || wp == 'M')
            last_answer = MessageBoxA(w, "Do you like Crimson OS?\nThis question comes from a Windows program.",
                                      "A question", MB_YESNOCANCEL | MB_ICONQUESTION);
        InvalidateRect(w, NULL, TRUE);
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        RECT rc;
        GetClientRect(w, &rc);
        char line[128];
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(0, 0, 0));
        TextOutA(dc, 10, 10, "Hello from a real Windows program!", 34);
        sprintf(line, "Window %ldx%ld, open %d s, %d click%s", rc.right, rc.bottom, seconds, clicks, clicks == 1 ? "" : "s");
        TextOutA(dc, 10, 30, line, (int)strlen(line));
        sprintf(line, "Typed: %s", typed);
        TextOutA(dc, 10, 50, line, (int)strlen(line));
        sprintf(line, "Last answer: %s", last_answer == IDYES ? "Yes" : last_answer == IDNO ? "No" :
                                          last_answer == IDCANCEL ? "Cancel" : "(press M)");
        TextOutA(dc, 10, 70, line, (int)strlen(line));

        HBRUSH red = CreateSolidBrush(RGB(255, 0, 0)), green = CreateSolidBrush(RGB(0, 200, 0));
        HPEN blue = CreatePen(PS_SOLID, 3, RGB(0, 0, 255));
        HGDIOBJ old_brush = SelectObject(dc, red);
        Rectangle(dc, 10, 100, 110, 160);
        SelectObject(dc, green);
        Ellipse(dc, 130, 100, 190, 160);
        HGDIOBJ old_pen = SelectObject(dc, blue);
        MoveToEx(dc, 210, 100, NULL);
        LineTo(dc, 300, 160);
        SelectObject(dc, old_pen);
        SelectObject(dc, old_brush);
        DeleteObject(red); DeleteObject(green); DeleteObject(blue);

        RECT box = { 10, 180, rc.right - 10, 230 };
        FrameRect(dc, &box, (HBRUSH)GetStockObject(BLACK_BRUSH));
        DrawTextA(dc, "Centred by DrawText", -1, &box, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_DESTROY:
        KillTimer(w, 1);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(w, m, wp, lp);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show) {
    (void)prev; (void)cmd;
    WNDCLASSEXA wc = { 0 };
    wc.cbSize = sizeof wc;
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = "CrimsonTest";
    if (!RegisterClassExA(&wc)) return 1;
    RECT r = { 0, 0, 420, 260 };
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    HWND w = CreateWindowExA(0, "CrimsonTest", "A Windows program", WS_OVERLAPPEDWINDOW,
                             CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, NULL, NULL, inst, NULL);
    if (!w) return 2;
    ShowWindow(w, show);
    UpdateWindow(w);
    MSG msg;
    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    return (int)msg.wParam;
}
