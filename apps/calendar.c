/* calendar.c — a clock and a month calendar in a window of its own.

   Left: an analog clock, the time in big digits, and today's date.
   Right: a month, today in red. Change the month with the < > arrows (or
   the Left/Right keys), the year with Up/Down, and T goes back to today.
   Click a day to see how far away it is. */
#include "myos.h"

#define W 440
#define H 260
#define BG    0x000000
#define FG    0xC2C3C7
#define DIM   0x5F5E5A
#define RED   0xFF004D
#define WHITE 0xFFFFFF

/* sin(i * 6 degrees) x 1000: the clock's 60 positions. */
static const int sine[60] = {
    0, 105, 208, 309, 407, 500, 588, 669, 743, 809, 866, 914, 951, 978, 995, 1000, 995, 978, 951, 914,
    866, 809, 743, 669, 588, 500, 407, 309, 208, 105, 0, -105, -208, -309, -407, -500, -588, -669, -743, -809,
    -866, -914, -951, -978, -995, -1000, -995, -978, -951, -914, -866, -809, -743, -669, -588, -500, -407, -309, -208, -105,
};
/* Point `len` from the centre at position pos (0-59, 0 = 12 o'clock). */
static int px(int cx, int pos, int len) { return cx + sine[pos % 60] * len / 1000; }
static int py(int cy, int pos, int len) { return cy - sine[(pos + 15) % 60] * len / 1000; }

static const char *const month_names[12] = { "January", "February", "March", "April", "May", "June", "July",
                                             "August", "September", "October", "November", "December" };
static const char *const day_names[7] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };

static int leap(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }
static int month_days(int y, int m) {
    static const int d[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    return d[m - 1] + (m == 2 && leap(y));
}
static int weekday(int y, int m, int d) {          /* 0 = Sunday */
    static const int k[12] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (m < 3) y--;
    return (y + y / 4 - y / 100 + y / 400 + k[m - 1] + d) % 7;
}
static long day_number(int y, int m, int d) {      /* days since a fixed day, for differences */
    y -= m <= 2;
    long era = y / 400, yoe = y - era * 400;
    long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy;
}

/* Small number-to-text helpers. */
static char *put(char *o, const char *s) { while (*s) *o++ = *s++; *o = 0; return o; }
static char *put_num(char *o, long n, int digits) {
    char t[12]; int k = 0;
    if (n < 0) { *o++ = '-'; n = -n; }
    do { t[k++] = (char)('0' + n % 10); n /= 10; } while (n || k < digits);
    while (k) *o++ = t[--k];
    *o = 0;
    return o;
}

static struct picture pic;
static struct date_time now;
static int view_y, view_m;                         /* the month shown */
static int sel_y, sel_m, sel_d;                    /* a clicked day, or sel_d = 0 */

/* The grid: where things are, so clicks can find them. */
#define GX 204
#define GY 64
#define CELL_W 32
#define CELL_H 28

static void centered(int x0, int x1, int y, const char *s, unsigned colour, int scale) {
    draw_text(&pic, x0 + (x1 - x0 - text_width(s, scale)) / 2, y, s, colour, scale);
}

static void draw_clock(void) {
    int cx = 90, cy = 90, r = 72;
    draw_circle(&pic, cx, cy, r, FG);
    draw_circle(&pic, cx, cy, r - 1, FG);
    for (int i = 0; i < 60; i++) {
        if (i % 5 == 0) draw_line(&pic, px(cx, i, r - 9), py(cy, i, r - 9), px(cx, i, r - 3), py(cy, i, r - 3), FG);
        else draw_pixel(&pic, px(cx, i, r - 4), py(cy, i, r - 4), DIM);
    }
    int hour = (now.hour % 12) * 5 + now.minute / 12;
    for (int d = -1; d <= 1; d++) {                 /* thick hands: three lines side by side */
        draw_line(&pic, cx + d, cy, px(cx, hour, 38) + d, py(cy, hour, 38), WHITE);
        draw_line(&pic, cx, cy + d, px(cx, now.minute, 58), py(cy, now.minute, 58) + d, FG);
    }
    draw_line(&pic, px(cx, now.second + 30, 12), py(cy, now.second + 30, 12),
              px(cx, now.second, 64), py(cy, now.second, 64), RED);
    fill_circle(&pic, cx, cy, 3, RED);

    char t[16], *o = t;
    o = put_num(o, now.hour, 2); o = put(o, ":");
    o = put_num(o, now.minute, 2); o = put(o, ":");
    put_num(o, now.second, 2);
    centered(0, 180, 172, t, WHITE, 2);
    centered(0, 180, 212, day_names[now.weekday], FG, 1);
    o = t;
    o = put_num(o, now.day, 1); o = put(o, " ");
    o = put(o, month_names[now.month - 1]);
    char line[32];
    o = put(line, t); o = put(o, " "); put_num(o, now.year, 1);
    centered(0, 180, 232, line, FG, 1);
}

static void draw_month(void) {
    char t[32], *o = put(t, month_names[view_m - 1]);
    o = put(o, " ");
    put_num(o, view_y, 1);
    draw_text(&pic, GX, 12, "<", RED, 1);
    draw_text(&pic, GX + 7 * CELL_W - 8, 12, ">", RED, 1);
    centered(GX, GX + 7 * CELL_W, 12, t, WHITE, 1);
    static const char *const heads[7] = { "Mo", "Tu", "We", "Th", "Fr", "Sa", "Su" };
    for (int c = 0; c < 7; c++) centered(GX + c * CELL_W, GX + (c + 1) * CELL_W, 40, heads[c], DIM, 1);

    int first = (weekday(view_y, view_m, 1) + 6) % 7;   /* columns start on Monday */
    int days = month_days(view_y, view_m);
    for (int d = 1; d <= days; d++) {
        int cell = first + d - 1, x = GX + (cell % 7) * CELL_W, y = GY + (cell / 7) * CELL_H;
        int today = view_y == now.year && view_m == now.month && d == now.day;
        char n[4];
        put_num(n, d, 1);
        if (today) fill_rect(&pic, x + 2, y, CELL_W - 4, CELL_H - 6, RED);
        if (sel_d == d && sel_m == view_m && sel_y == view_y) draw_rect(&pic, x + 1, y - 1, CELL_W - 2, CELL_H - 4, WHITE);
        centered(x, x + CELL_W, y + 3, n, today ? BG : (cell % 7 >= 5 ? DIM : FG), 1);
    }

    /* The bottom line: how far the clicked day is, or a reminder of the keys. */
    if (sel_d) {
        long diff = day_number(sel_y, sel_m, sel_d) - day_number(now.year, now.month, now.day);
        o = put_num(t, sel_d, 1); o = put(o, " ");
        o = put(o, month_names[sel_m - 1]);
        o = put(o, ": ");
        if (diff == 0) put(o, "today");
        else if (diff > 0) { o = put(o, "in "); o = put_num(o, diff, 1); put(o, diff == 1 ? " day" : " days"); }
        else { o = put_num(o, -diff, 1); put(o, diff == -1 ? " day ago" : " days ago"); }
        centered(GX - 4, GX + 7 * CELL_W + 4, H - 22, t, FG, 1);
    } else {
        centered(GX - 4, GX + 7 * CELL_W + 4, H - 22, "Arrows: month  T: today", DIM, 1);
    }
}

static void draw(void) {
    fill_rect(&pic, 0, 0, W, H, BG);
    draw_clock();
    fill_rect(&pic, 190, 8, 1, H - 16, DIM);
    draw_month();
    window_show(&pic);
}

static void change_month(int by) {
    view_m += by;
    while (view_m > 12) { view_m -= 12; view_y++; }
    while (view_m < 1) { view_m += 12; view_y--; }
}

static void click(int x, int y) {
    if (y >= 8 && y < 32) {
        if (x >= GX - 6 && x < GX + 16) change_month(-1);
        else if (x >= GX + 7 * CELL_W - 18 && x < GX + 7 * CELL_W + 6) change_month(1);
        return;
    }
    if (x < GX || x >= GX + 7 * CELL_W || y < GY || y >= GY + 6 * CELL_H) return;
    int cell = (y - GY) / CELL_H * 7 + (x - GX) / CELL_W;
    int d = cell - (weekday(view_y, view_m, 1) + 6) % 7 + 1;
    if (d < 1 || d > month_days(view_y, view_m)) return;
    if (sel_d == d && sel_m == view_m && sel_y == view_y) sel_d = 0;   /* a second click lets go */
    else { sel_y = view_y; sel_m = view_m; sel_d = d; }
}

int main(void) {
    if (date_time(&now) != 0) { print("Can't read the clock.\n"); return 1; }
    if (window_open(W, H, "Calendar", &pic) != 0) {
        print("calendar needs the desktop (and a little memory) for its window.\n");
        return 1;
    }
    view_y = now.year;
    view_m = now.month;
    int shown_second = -1;
    for (;;) {
        date_time(&now);
        if (now.second != shown_second) { shown_second = now.second; draw(); }
        struct event e;
        if (!wait_event(&e, 200)) continue;
        if (e.type == EVENT_CLOSE) return 0;
        if (e.type == EVENT_MOUSE_DOWN) click(e.x, e.y);
        else if (e.type == EVENT_KEY) {
            if (e.key == KEY_LEFT) change_month(-1);
            else if (e.key == KEY_RIGHT) change_month(1);
            else if (e.key == KEY_UP) view_y--;
            else if (e.key == KEY_DOWN) view_y++;
            else if (e.key == 't' || e.key == 'T' || e.key == KEY_HOME) { view_y = now.year; view_m = now.month; sel_d = 0; }
            else continue;
        } else continue;
        draw();
    }
}
