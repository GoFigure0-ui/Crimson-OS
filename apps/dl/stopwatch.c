/* stopwatch.c — a stopwatch (Edition 8 V7): the first program made to be
   downloaded rather than come on the CD. It's signed with the Crimson OS
   key (make packages), so installing it asks only "install or not".

   Space or Start/Stop starts and stops it; L or Lap notes a lap; R or
   Reset starts again. */
#include "myos.h"

static struct picture pic;
static long started, before;      /* running since `started`; time from earlier runs */
static int running;
static long laps[8];
static int nlaps;

static long elapsed(void) { return before + (running ? uptime_ms() - started : 0); }

static void two(char *o, long v) { o[0] = (char)('0' + v / 10 % 10); o[1] = (char)('0' + v % 10); }
static void format(char *o, long ms) {           /* mm:ss.t */
    long m = ms / 60000, s = ms / 1000 % 60, t = ms / 100 % 10;
    two(o, m); o[2] = ':'; two(o + 3, s); o[5] = '.'; o[6] = (char)('0' + t); o[7] = 0;
}

static int bx(int i) { return 20 + i * 110; }
#define BY 150

static void draw(void) {
    fill_rect(&pic, 0, 0, pic.width, pic.height, UI_BG);
    char t[8];
    format(t, elapsed());
    draw_text(&pic, (pic.width - text_width(t, 4)) / 2, 30, t, running ? UI_WHITE : UI_FG, 4);
    ui_button(&pic, bx(0), BY, 100, 28, running ? "Stop" : "Start", running ? UI_ACTIVE : UI_NORMAL);
    ui_button(&pic, bx(1), BY, 100, 28, "Lap", running ? UI_NORMAL : UI_OFF);
    ui_button(&pic, bx(2), BY, 100, 28, "Reset", UI_NORMAL);
    for (int i = 0; i < nlaps; i++) {
        char line[24] = "Lap 1   ";
        line[4] = (char)('1' + i);
        format(line + 8, laps[i]);
        draw_text(&pic, 40, 200 + i * 20, line, UI_DIM, 1);
    }
    window_show(&pic);
}

static void start_stop(void) {
    if (running) { before += uptime_ms() - started; running = 0; }
    else { started = uptime_ms(); running = 1; }
}
static void lap(void) { if (running && nlaps < 8) laps[nlaps++] = elapsed(); }
static void reset(void) { running = 0; before = 0; nlaps = 0; }

int main(void) {
    if (window_open(360, 370, "Stopwatch", &pic) != 0) { print("The stopwatch needs the desktop.\n"); return 1; }
    ui_picture = &pic;
    ui_redraw = draw;
    draw();
    struct event e;
    for (;;) {
        if (!wait_event(&e, running ? 100 : 1000)) { if (running) draw(); continue; }
        if (e.type == EVENT_CLOSE) return 0;
        if (e.type == EVENT_KEY) {
            if (e.key == ' ') start_stop();
            else if (e.key == 'l' || e.key == 'L') lap();
            else if (e.key == 'r' || e.key == 'R') reset();
        } else if (e.type == EVENT_MOUSE_DOWN) {
            if (ui_inside(e.x, e.y, bx(0), BY, 100, 28)) start_stop();
            else if (ui_inside(e.x, e.y, bx(1), BY, 100, 28)) lap();
            else if (ui_inside(e.x, e.y, bx(2), BY, 100, 28)) reset();
        }
        draw();
    }
}
