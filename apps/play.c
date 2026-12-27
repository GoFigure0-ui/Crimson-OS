/* play.c — (Ed9 V5) plays a WAV file: plain PCM, 8 or 16 bits, mono or
   stereo, any rate (Crimson converts it to 48 kHz as it plays), or a folder
   of them. The buttons on the taskbar and in the Sound app work on it (Ed11 V1).
   Try: play /downloads/song.wav   (Space pauses, n next, b back, Esc or q stops) */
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

/* ---------- The other songs in the folder (Ed11 V1) ---------- */
static char dir[256], song[320];
static int low(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int same_name(const char *a, const char *b) { while (*a && low(*a) == low(*b)) a++, b++; return low(*a) - low(*b); }
static int order(const char *a, const char *b) {         /* big and small letters alike, unless that's all that differs */
    int d = same_name(a, b);
    while (!d && *a && *a == *b) a++, b++;
    return d ? d : *a - *b;
}
static int is_wav(const char *n) { int l = str_len(n); return l > 4 && same_name(n + l - 4, ".wav") == 0; }
static int nsongs;                                        /* in the folder, when last looked */
static const char *name_of(const char *p) { const char *n = p; for (; *p; p++) if (*p == '/') n = p + 1; return n; }
static void set_song(const char *name) {
    int n = 0;
    for (const char *c = dir; *c && n < (int)sizeof song - 66; c++) song[n++] = *c;
    for (const char *c = name; *c && n < (int)sizeof song - 1; c++) song[n++] = *c;
    song[n] = 0;
}
/* The song after (way 1) or before (-1) `now` by name; from the other end if there's none (around), else 0. now "": the first. */
static int neighbour(const char *now, int way, int around) {
    static struct entry e;
    char best[64] = "", end[64] = "";
    long at = 0;
    nsongs = 0;
    while (list_folder(dir[0] ? dir : ".", &at, &e) == 1) {
        if (e.is_dir || !is_wav(e.name)) continue;
        nsongs++;
        int past = now[0] ? order(e.name, now) * way > 0 : 1;
        if (past && (!best[0] || order(e.name, best) * way < 0)) for (int i = 0; i < 64; i++) best[i] = e.name[i];
        if (!end[0] || order(e.name, end) * way < 0) for (int i = 0; i < 64; i++) end[i] = e.name[i];
    }
    const char *to = best[0] ? best : around ? end : "";
    if (!to[0]) return 0;
    set_song(to);
    return 1;
}

/* Plays `song`. What to do next: */
enum { ENDED, NEXT, BACK, STOP, FAILED };
static int play_song(void) {
    const char *path = song;
    static unsigned char head[4096];
    long got = file_read(path, 0, head, sizeof head);
    if (got < 0) { print(path); print(": "); print(error_text(got)); print("\n"); return FAILED; }
    if (got < 12 || !same4(head, "RIFF") || !same4(head + 8, "WAVE")) { print(path); print(": not a WAV file\n"); return FAILED; }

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
    if (format != 1) { print(path); print(": a kind of WAV Crimson can't play yet (only plain PCM)\n"); return FAILED; }
    if (data_at < 0) { print(path); print(": no sound in it\n"); return FAILED; }
    long size = file_size(path);
    if (data_len <= 0 || data_at + data_len > size) data_len = size - data_at;   /* (cut short, or "unknown" length) */
    long frame = (long)channels * bits / 8;
    if (frame <= 0 || rate <= 0) { print(path); print(": damaged\n"); return FAILED; }
    data_len -= data_len % frame;

    int voice = sound_open((int)rate, channels, bits);
    if (voice < 0) { print(path); print(": "); print(error_text(voice)); print("\n"); return FAILED; }
    long total_ms = data_len / frame * 1000 / rate;
    print("Playing "); print(path); print(" (");
    print_num(rate); print(" Hz, "); print(channels == 1 ? "mono" : "stereo"); print(", ");
    print_num(bits); print("-bit, "); show_time(total_ms); print(")\n");
    print("Space pauses, n and b: next and back, Esc or q stops.  ");

    /* Its title: the file's name, without the .wav, and spaces for the _ */
    char title[80];
    int tn = 0;
    for (const char *c = name_of(path); *c && tn < 79; c++) title[tn++] = *c == '_' ? ' ' : *c;
    title[tn] = 0;
    if (tn > 4 && tn < 79) title[tn - 4] = 0;

    static unsigned char buf[16384];
    long done = 0, shown = -1, said = -1000, have = 0, off = 0;
    int shown_len = 0, paused = 0, what = ENDED;
    long chunk = sizeof buf / frame * frame;
    for (;;) {
        long now = done / frame * 1000 / rate - sound_waiting(voice);
        if (now < 0) now = 0;
        int want = 0;
        while (key_waiting()) {
            int k = getkey();
            if (k == ' ') want = PLAYER_TOGGLE;
            if (k == 'n' || k == 'N') want = PLAYER_NEXT;
            if (k == 'b' || k == 'B') want = PLAYER_BACK;
            if (k == KEY_ESCAPE || k == 'q' || k == 'Q') { what = STOP; break; }
        }
        if (what == STOP) break;
        if (uptime_ms() - said >= 150) {
            int asked = player_report(title, paused ? PLAYER_PAUSED : PLAYER_PLAYING, now, total_ms);
            if (asked > 0) want = asked;
            said = uptime_ms();
        }
        if (want == PLAYER_TOGGLE || (want == PLAYER_PAUSE && !paused)) {
            paused = !paused;
            sound_pause(voice, paused);
            said = -1000;                                    /* (say so at once) */
        }
        if (want == PLAYER_NEXT) { what = NEXT; break; }
        if (want == PLAYER_BACK) {
            if (now < 3000) { what = BACK; break; }
            sound_forget(voice);                             /* further in: this song from its start */
            done = have = off = 0;
        }
        if (now / 1000 != shown) {                           /* the time, rewritten in place */
            for (int i = 0; i < shown_len; i++) print_char('\b');
            for (int i = 0; i < shown_len; i++) print_char(' ');
            for (int i = 0; i < shown_len; i++) print_char('\b');
            shown = now / 1000;
            show_time(now);
            shown_len = time_len(now);
        }
        if (paused) { sleep_ms(30); continue; }
        if (off == have) {
            if (done >= data_len) {
                if (sound_waiting(voice) <= 110) break;      /* (all of it has been played) */
                sleep_ms(30);
                continue;
            }
            have = file_read(path, data_at + done, buf, data_len - done < chunk ? data_len - done : chunk);
            off = 0;
            if (have <= 0) { have = 0; data_len = done; continue; }
            have -= have % frame;
            if (!have) { data_len = done; continue; }
        }
        long t = sound_write(voice, buf + off, have - off);
        if (t < 0) { what = FAILED; break; }
        off += t; done += t;
    }
    if (what == ENDED) sound_finish(voice); else sound_close(voice);
    print(what == STOP ? "\nStopped.\n" : "\n");
    return what;
}

int main(int argc, char **argv) {
    if (argc < 2) { print("usage: play <file.wav, or a folder of them>   (Space pauses, n next, b back, Esc or q stops)\n"); return 1; }
    const char *arg = argv[1];
    int n = 0;
    /* (Ed11 V1) A folder: all of its songs, one after the other. */
    int all = is_folder(arg) == 1;
    const char *name = all ? "" : name_of(arg);
    for (const char *c = arg; *c && (all || c < name) && n < (int)sizeof dir - 2; c++) dir[n++] = *c;
    if (all && n && dir[n - 1] != '/') dir[n++] = '/';
    dir[n] = 0;
    if (!all) set_song(name);
    else if (!neighbour("", 1, 1)) { print("No .wav files there.\n"); return 1; }
    int way = 1, around = 0, failed = 0;
    for (;;) {
        int what = play_song();
        if (what == STOP) break;
        if (what == FAILED) {                                 /* past it, the same way */
            if (++failed == 1 && !nsongs) { player_report("", 0, 0, 0); return 1; }
            if (failed > nsongs) { print("None of them can be played.\n"); break; }
        } else { failed = 0; way = what == BACK ? -1 : 1; around = what == NEXT || what == BACK; }
        if (what == ENDED && !all) { print("Done.\n"); break; }
        char now[64];
        int i = 0;
        for (const char *c = name_of(song); *c && i < 63; c++) now[i++] = *c;
        now[i] = 0;
        if (!neighbour(now, way, around)) { print("Done.\n"); break; }
        sleep_ms(20);                                         /* (a folder of files it can't play mustn't spin) */
    }
    player_report("", 0, 0, 0);
    return 0;
}
