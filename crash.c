/* crash.c — (Ed10 V1) the crash log. When a program crashes, its window
   closes and the message in it goes with it; this keeps a line for each
   crash in /system/crashes.log (only Crimson OS can write there), and the
   last ones in memory for when there's no disk. `crashes` shows them. */
#include "crash.h"
#include "fs.h"
#include "rtc.h"
#include "string.h"
#include "console.h"
#include "thread.h"

#define CRASH_FILE "/system/crashes.log"
#define CRASH_FILE_MAX (64 * 1024)
#define KEEP 16
#define LINE 240
static char recent[KEEP][LINE];
static int next, count;
static struct mutex lock = MUTEX_INIT;

static void two(char *o, int v) { o[0] = (char)('0' + v / 10 % 10); o[1] = (char)('0' + v % 10); }

void crash_note(const char *program, const char *what) {
    char line[LINE];
    size_t n = 0;
    struct rtc_date d; struct rtc_time t;
    if (rtc_read_date(&d) && rtc_read(&t)) {
        two(line, d.year / 100); two(line + 2, d.year % 100); line[4] = '-'; two(line + 5, d.month); line[7] = '-';
        two(line + 8, d.day); line[10] = ' '; two(line + 11, t.hour); line[13] = ':'; two(line + 14, t.minute);
        line[16] = ':'; two(line + 17, t.second);
        n = 19;
    }
    line[n++] = ' '; line[n++] = ' ';
    for (const char *p = program; *p && n < 60; p++) line[n++] = *p;
    line[n++] = ':'; line[n++] = ' ';
    for (const char *p = what; *p && n < LINE - 2; p++) {      /* (plain characters only; runs of spaces made one) */
        char ch = (*p > 32 && *p < 127) ? *p : ' ';
        if (ch == ' ' && line[n - 1] == ' ') continue;
        line[n++] = ch;
    }
    line[n++] = '\n';
    line[n] = 0;
    mutex_lock(&lock);
    memcpy(recent[next], line, n + 1);
    next = (next + 1) % KEEP;
    if (count < KEEP) count++;
    struct fs_stat st;
    if (fs_stat("/system", &st) != FS_OK) fs_mkdir("/system");
    uint64_t size;
    if (fs_size(CRASH_FILE, &size) == FS_OK && size > CRASH_FILE_MAX)   /* full: start again */
        fs_write(CRASH_FILE, "(older crashes were removed)\n", 29);
    fs_append(CRASH_FILE, line, n);
    if (fs_has_changes()) fs_sync();
    mutex_unlock(&lock);
}

/* The last 20 lines of the log (or, with no disk, the ones in memory). */
void cmd_crashes(const char *args) {
    (void)args;
    uint64_t size = 0;
    if (fs_size(CRASH_FILE, &size) == FS_OK && size > 0) {
        static char buf[8192];
        uint64_t from = size > sizeof buf - 1 ? size - (sizeof buf - 1) : 0;
        size_t got = 0;
        if (fs_read(CRASH_FILE, from, buf, sizeof buf - 1, &got) == FS_OK) {
            buf[got] = 0;
            int lines = 0;
            size_t start = got;
            while (start > 0) {                                    /* back 20 lines */
                if (buf[start - 1] == '\n' && start != got && ++lines == 20) break;
                start--;
            }
            kprint("Recent crashes (newest last; all of them are in " CRASH_FILE "):\n");
            kprint(buf + start);
            return;
        }
    }
    mutex_lock(&lock);
    if (!count) { mutex_unlock(&lock); kprint("No program has crashed.\n"); return; }
    kprint("Recent crashes (newest last):\n");
    for (int i = 0; i < count; i++) kprint(recent[(next - count + i + KEEP) % KEEP]);
    mutex_unlock(&lock);
}
