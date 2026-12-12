/* msgwin.c — (Ed9 V6) the smallest Windows GUI program: one MessageBox,
   no window of its own. Built unchanged by MinGW-w64 (-mwindows). Its
   exit code is the button: 6 Yes, 7 No. */
#include <windows.h>

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show) {
    (void)inst; (void)prev; (void)cmd; (void)show;
    return MessageBoxA(NULL, "Hello! This message box comes from a Windows program.\nDo you see it?",
                       "Crimson OS", MB_YESNO | MB_ICONINFORMATION);
}
