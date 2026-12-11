/* beepwin.c — (Ed9 V5) an ordinary Windows program that beeps (kernel32 Beep),
   built unchanged by MinGW-w64: a rising C major arpeggio. */
#include <stdio.h>
#include <windows.h>

int main(void) {
    static const DWORD notes[] = { 523, 659, 784, 1047 };
    for (int i = 0; i < 4; i++) {
        printf("Beep(%lu, 250)\n", notes[i]);
        if (!Beep(notes[i], 250)) { printf("Beep failed: %lu\n", GetLastError()); return 1; }
    }
    return 0;
}
