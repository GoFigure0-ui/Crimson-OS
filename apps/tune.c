/* tune.c — (Ed9 V5) plays a short tune, made as it goes: notes with a
   soft start and fade, sent as 22050 Hz mono samples (Crimson converts
   them to 48 kHz). Try: tune   (any key stops it)
   tune <Hz>: one 2-second note instead, for checking the sound. */
#include "myos.h"

#define RATE 22050

/* sin(x) for one cycle, from a small table, close enough to the ear. */
static const short quarter[17] = { 0, 3212, 6393, 9512, 12539, 15446, 18204, 20787, 23170,
                                   25329, 27245, 28898, 30273, 31356, 32137, 32609, 32767 };
static int wave(unsigned phase) {               /* phase: one cycle = 65536 */
    unsigned idx = (phase & 0xFFFF) >> 10;      /* 64 steps */
    unsigned part = idx >> 4, k = idx & 15;
    if (part == 0) return quarter[k];
    if (part == 1) return quarter[16 - k];
    if (part == 2) return -quarter[k];
    return -quarter[16 - k];
}

static int voice;
static int note(int hz, int ms, int loud) {
    static short buf[2048];
    long total = (long)RATE * ms / 1000, done = 0;
    unsigned phase = 0, step = (unsigned)((long)hz * 65536 / RATE);
    long fade = RATE / 50;                       /* 20 ms in and out */
    while (done < total) {
        int n = 0;
        while (n < 2048 && done < total) {
            long env = 1000;
            if (done < fade) env = done * 1000 / fade;
            long left = total - done;
            if (left < fade * 4) env = env * left / (fade * 4);
            buf[n++] = hz ? (short)((long)wave(phase) * loud / 100 * env / 1000) : 0;
            phase += step;
            done++;
        }
        long off = 0;
        while (off < n * 2) {
            long t = sound_write(voice, (char *)buf + off, n * 2 - off);
            if (t < 0) return 0;
            off += t;
            if (key_waiting()) { getkey(); return 0; }
        }
    }
    return 1;
}

int main(int argc, char **argv) {
    voice = sound_open(RATE, 1, 16);
    if (voice < 0) { print("Can't play: "); print(error_text(voice)); print("\n"); return 1; }
    if (argc > 1) {
        int hz = (int)str_to_num(argv[1]);
        if (hz < 20 || hz > 10000) { print("usage: tune [Hz]   (20-10000)\n"); sound_close(voice); return 1; }
        print("A note of "); print_num(hz); print(" Hz for 2 seconds.\n");
        note(hz, 2000, 60);
        sound_finish(voice);
        return 0;
    }
    /* "Ode to Joy" (Beethoven): E E F G G F E D C C D E E D D */
    static const int tune[][2] = {
        {330,400},{330,400},{349,400},{392,400},{392,400},{349,400},{330,400},{294,400},
        {262,400},{262,400},{294,400},{330,400},{330,600},{294,200},{294,800},
    };
    print("Playing a tune (any key stops it)...\n");
    for (unsigned i = 0; i < sizeof tune / sizeof *tune; i++)
        if (!note(tune[i][0], tune[i][1], 55)) { sound_close(voice); print("Stopped.\n"); return 0; }
    sound_finish(voice);
    print("Done.\n");
    return 0;
}
