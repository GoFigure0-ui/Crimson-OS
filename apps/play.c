/* play.c — (Ed9 V5) plays a WAV file: plain PCM, 8 or 16 bits, mono or
   stereo, any rate (Crimson converts it to 48 kHz as it plays).
   Try: play /downloads/song.wav   (Space pauses, Esc or q stops) */
#include "myos.h"

static unsigned rd16(const unsigned char *b) { return b[0] | b[1] << 8; }
static unsigned long rd32(const unsigned char *b) { return b[0] | b[1] << 8 | (unsigned long)b[2] << 16 | (unsigned long)b[3] << 24; }
static int same4(const unsigned char *b, const char *s) { return b[0] == s[0] && b[1] == s[1] && b[2] == s[2] && b[3] == s[3]; }

static void show_time(long ms) {
    long s = ms / 1000;
    print_num(s / 60); print_char(':');
    if (s % 60 < 10) print_char('0');
    print_num(s % 60);
}
static int time_len(long ms) {                    /* characters show_time prints */
    long m = ms / 60000;
    int n = 1;
    while (m >= 10) { m /= 10; n++; }
    return n + 3;
}

int main(int argc, char **argv) {
    if (argc < 2) { print("usage: play <file.wav>   (Space pauses, Esc or q stops)\n"); return 1; }
    const char *path = argv[1];
    static unsigned char head[4096];
    long got = file_read(path, 0, head, sizeof head);
    if (got < 0) { print(path); print(": "); print(error_text(got)); print("\n"); return 1; }
    if (got < 12 || !same4(head, "RIFF") || !same4(head + 8, "WAVE")) { print(path); print(": not a WAV file\n"); return 1; }

    /* The chunks: "fmt " says what kind; "data" is the sound. */
    long at = 12, data_at = -1, data_len = 0;
    int format = 0, channels = 0, bits = 0;
    long rate = 0;
    while (at + 8 <= got) {
        unsigned long len = rd32(head + at + 4);
        if (same4(head + at, "fmt ") && at + 8 + 16 <= got) {
            format = (int)rd16(head + at + 8);
            channels = (int)rd16(head + at + 10);
            rate = (long)rd32(head + at + 12);
            bits = (int)rd16(head + at + 22);
            if (format == 0xFFFE && len >= 40 && at + 8 + 26 <= got) format = (int)rd16(head + at + 8 + 24);   /* (extensible: its real kind) */
        } else if (same4(head + at, "data")) { data_at = at + 8; data_len = (long)len; break; }
        at += 8 + (long)len + (long)(len & 1);
    }
    if (format != 1) { print(path); print(": a kind of WAV Crimson can't play yet (only plain PCM)\n"); return 1; }
    if (data_at < 0) { print(path); print(": no sound in it\n"); return 1; }
    long size = file_size(path);
    if (data_len <= 0 || data_at + data_len > size) data_len = size - data_at;   /* (cut short, or "unknown" length) */
    long frame = (long)channels * bits / 8;
    if (frame <= 0 || rate <= 0) { print(path); print(": damaged\n"); return 1; }

    int voice = sound_open((int)rate, channels, bits);
    if (voice < 0) { print("Can't play: "); print(error_text(voice)); print("\n"); return 1; }
    long total_ms = data_len / frame * 1000 / rate;
    print("Playing "); print(path); print(" (");
    print_num(rate); print(" Hz, "); print(channels == 1 ? "mono" : "stereo"); print(", ");
    print_num(bits); print("-bit, "); show_time(total_ms); print(")\n");
    print("Space pauses, Esc or q stops.  ");

    static unsigned char buf[16384];
    long done = 0, shown = -1;
    int shown_len = 0, paused = 0, stopped = 0;
    long chunk = sizeof buf / frame * frame;
    while (done < data_len && !stopped) {
        while (key_waiting()) {
            int k = getkey();
            if (k == ' ') paused = !paused;
            if (k == KEY_ESCAPE || k == 'q' || k == 'Q') stopped = 1;
        }
        if (stopped) break;
        if (paused) { sleep_ms(50); continue; }
        long want = data_len - done < chunk ? data_len - done : chunk;
        long n = file_read(path, data_at + done, buf, want);
        if (n <= 0) break;
        n -= n % frame;
        long off = 0;
        while (off < n && !stopped) {
            long t = sound_write(voice, buf + off, n - off);
            if (t < 0) { stopped = 1; break; }
            off += t;
            while (key_waiting()) {
                int k = getkey();
                if (k == KEY_ESCAPE || k == 'q' || k == 'Q') stopped = 1;
                if (k == ' ') paused = !paused;
            }
        }
        done += off;
        long now = done / frame * 1000 / rate - sound_waiting(voice);
        if (now < 0) now = 0;
        if (now / 1000 != shown) {                   /* the time, rewritten in place */
            for (int i = 0; i < shown_len; i++) print_char('\b');
            shown = now / 1000;
            show_time(now);
            shown_len = time_len(now);
        }
    }
    if (stopped) { sound_close(voice); print("\nStopped.\n"); return 0; }
    sound_finish(voice);
    for (int i = 0; i < shown_len; i++) print_char('\b');
    show_time(total_ms);
    print("\nDone.\n");
    return 0;
}
