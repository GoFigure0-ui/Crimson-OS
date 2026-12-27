/* mixer.c — (Ed11 V1) the Sound app: how loud, left and right, and a seven-band
   equalizer, for everything Crimson OS plays. The user designed it (plans/desktop-ideas).
   It opens with the record beside the clock.

   It only shows and sets things: the kernel's mixer (sound.c) does the work, so
   the sound stays as it is when this is closed.

   - The dial is a speaker: a ring and a cone in the middle. Take hold of the inside
     and drag outwards for louder. The cone grows and the ring gets thinner, until at
     100% the colours have changed places. Click the number to type one.
   - Each band: a slider (up louder, down quieter; a double click puts it back in the
     middle), and beside it blocks that show how loud that band is now.
   - R and L: each side by itself with the switch at "Absolute", else both together. */
#include "myos.h"

#define W 1000
#define H 560
#define BG  0x000000
#define RED 0xFF004D
#define FG  0xFFFFFF
#define DIM 0x5F5E5A

static struct picture pic;
static struct sound_state now, drawn;

static int clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static float root(float x) { __asm__ ("sqrtss %0, %0" : "+x"(x)); return x; }
/* c at k parts of 256, on black. */
static unsigned shade(unsigned c, int k) {
    if (k >= 256) return c;
    if (k <= 0) return 0;
    return ((c >> 16 & 255) * k >> 8) << 16 | ((c >> 8 & 255) * k >> 8) << 8 | ((c & 255) * k >> 8);
}
static void show(int x, int y, int w, int h) { window_show_part(&pic, x, y, w, h); }
static void centred(int cx, int y, const char *s, unsigned c, int scale) { draw_text(&pic, cx - text_width(s, scale) / 2, y, s, c, scale); }
static char *num(char *o, int v) {
    if (v < 0) { *o++ = '-'; v = -v; }
    if (v >= 100) *o++ = (char)('0' + v / 100);
    if (v >= 10) *o++ = (char)('0' + v / 10 % 10);
    *o++ = (char)('0' + v % 10);
    *o = 0;
    return o;
}
/* A filled circle with smooth edges: from radius a to b (a < 0: all of it). */
static float edge(float d) { return d <= -0.5f ? 1 : d >= 0.5f ? 0 : 0.5f - d; }
static void disc(int cx, int cy, float r, unsigned c) {
    int n = (int)r + 2;
    for (int y = -n; y <= n; y++) for (int x = -n; x <= n; x++) {
        float k = edge(root((float)(x * x + y * y)) - r);
        if (k > 0) draw_pixel(&pic, cx + x, cy + y, shade(c, (int)(k * 256)));
    }
}

/* ---------- The dial ---------- */
#define DX 175
#define DY 339
#define DR 77                    /* the ring's outside */
#define DI 54                    /* its inside at 0%, and the cone at 100% */
#define DC 14                    /* the cone at 0% */
static float far[2 * DR + 5][2 * DR + 5];   /* how far each pixel is from the middle */
static void draw_dial(void) {
    float v = now.volume / 100.0f, inner = DI + (DR - DI) * v, cone = DC + (DI - DC) * v, hole = DC * v;
    int n = DR + 2;
    if (!far[0][0]) for (int y = -n; y <= n; y++) for (int x = -n; x <= n; x++) far[y + n][x + n] = root((float)(x * x + y * y));
    for (int y = -n; y <= n; y++) for (int x = -n; x <= n; x++) {
        float d = far[y + n][x + n];
        float ring = edge(d - DR) * edge(inner - d), rim = edge(d - DR) * edge(DR - 1.3f - d), mid = edge(d - cone) * edge(hole - d);
        if (now.volume >= 100) ring = 0;
        if (hole < 0.6f) mid = edge(d - cone);
        float k = ring > rim ? ring : rim;
        if (mid > k) k = mid;
        draw_pixel(&pic, DX + x, DY + y, shade(RED, (int)(k * 256)));
    }
    fill_rect(&pic, DX - 40, DY - n - 22, 80, 18, BG);
    char t[8];
    char *e = num(t, now.volume);
    e[0] = '%'; e[1] = 0;
    centred(DX, DY - n - 21, t, FG, 1);
}

/* ---------- Left and right ---------- */
#define SX 56                    /* the two sliders: from here */
#define SW 186                   /* this long */
#define RY 451
#define LY 485
#define AX 292                   /* the switch */
#define AY 470
static void draw_side(int y, const char *name, int v) {
    fill_rect(&pic, 34, y - 15, SX + SW + 10 - 34, 30, BG);
    draw_text(&pic, 38, y - 8, name, FG, 1);
    fill_rect(&pic, SX, y - 1, SW, 3, now.linked ? shade(RED, 170) : RED);
    fill_rect(&pic, SX + v * SW / 100 - 3, y - 14, 7, 28, RED);
}
static void draw_sides(void) {
    draw_side(RY, "R", now.right);
    draw_side(LY, "L", now.left);
    fill_rect(&pic, AX - 40, AY - 60, 80, 96, BG);
    centred(AX, AY - 58, now.linked ? "Together" : "Absolute", FG, 1);
    fill_rect(&pic, AX - 1, AY - 34, 3, 68, RED);
    fill_rect(&pic, AX - 15, AY + (now.linked ? 20 : -26), 31, 7, RED);     /* up: Absolute */
}

/* ---------- The equalizer ---------- */
#define TOP 112                  /* a slider's line */
#define BOTTOM 470
#define MID ((TOP + BOTTOM) / 2)
#define STEP 14                  /* a dB */
#define BLOCKS 12
#define BLOCK_W 52                /* (clear of the next band's knob) */
static const int bx[SOUND_BANDS] = { 378, 460, 542, 624, 706, 788, 870 };
static const char *const bname[SOUND_BANDS] = { "63Hz", "160Hz", "400Hz", "1kHz", "2.5kHz", "6.3kHz", "16kHz" };
static int held_band = -1;
static int lit(int level) {      /* how many blocks: 4 dB each, the top one at full */
    static const int at[BLOCKS] = { 207, 328, 519, 823, 1305, 2068, 3277, 5193, 8231, 13045, 20675, 30000 };
    int n = 0;
    while (n < BLOCKS && level >= at[n]) n++;
    return n;
}
static void draw_blocks(int b) {
    int n = lit(now.level[b]);
    for (int i = 0; i < BLOCKS; i++) {
        int y = BOTTOM - 16 - i * 29;
        if (i < n) { fill_rect(&pic, bx[b] + 18, y, BLOCK_W, 16, DIM); fill_rect(&pic, bx[b] + 19, y + 1, BLOCK_W - 2, 14, RED); }
        else fill_rect(&pic, bx[b] + 18, y, BLOCK_W, 16, BG);
    }
}
static void show_band(int b) { show(bx[b] - 11, TOP - 12, 96, 512 - (TOP - 12)); }
static void draw_band(int b) {
    int y = MID - now.band[b] * STEP;
    fill_rect(&pic, bx[b] - 11, TOP - 12, 23, BOTTOM - TOP + 24, BG);
    fill_rect(&pic, bx[b], TOP, 2, BOTTOM - TOP, RED);
    fill_rect(&pic, bx[b] - 5, MID, 12, 1, DIM);                            /* the middle: unchanged */
    disc(bx[b] + 1, y, 10, RED);
    fill_rect(&pic, bx[b] + 12, 492, 72, 18, BG);
    char t[12], *e = t;
    if (held_band == b) { if (now.band[b] > 0) *e++ = '+'; e = num(e, now.band[b]); e[0] = ' '; e[1] = 'd'; e[2] = 'B'; e[3] = 0; }
    centred(bx[b] + 47, 493, held_band == b ? t : bname[b], FG, 1);
}

/* ---------- The cassette, the buttons and the title ---------- */
#define CX 78
#define CY 58
#define CW 197
#define CH 107
static int turn;                 /* how far the reels have turned */
static void draw_reel(int x, int y, int t) {
    static const signed char spoke[12][2] = { {8,0}, {7,4}, {4,7}, {0,8}, {-4,7}, {-7,4}, {-8,0}, {-7,-4}, {-4,-7}, {0,-8}, {4,-7}, {7,-4} };
    fill_rect(&pic, x - 11, y - 11, 23, 23, BG);
    draw_circle(&pic, x, y, 11, RED);
    for (int k = 0; k < 3; k++) draw_line(&pic, x + spoke[(t + 4 * k) % 12][0] / 3, y + spoke[(t + 4 * k) % 12][1] / 3, x + spoke[(t + 4 * k) % 12][0], y + spoke[(t + 4 * k) % 12][1], RED);
}
static void draw_reels(void) { draw_reel(CX + 55, CY + 58, turn); draw_reel(CX + CW - 55, CY + 58, turn); }
static void draw_cassette(void) {
    fill_rect(&pic, CX, CY, CW, CH, BG);
    draw_rect(&pic, CX, CY, CW, CH, RED);
    fill_rect(&pic, CX + 51, CY + 18, CW - 102, 22, RED);                   /* its label, with round corners */
    draw_pixel(&pic, CX + 51, CY + 18, BG); draw_pixel(&pic, CX + CW - 52, CY + 18, BG);
    draw_pixel(&pic, CX + 51, CY + 39, BG); draw_pixel(&pic, CX + CW - 52, CY + 39, BG);
    draw_line(&pic, CX + 8, CY + 5, CX + 44, CY + 56, RED);                 /* the tape */
    draw_line(&pic, CX + CW - 9, CY + 5, CX + CW - 45, CY + 56, RED);
    draw_reels();
}
static const int px[3] = { 43, 113, 247 }, pw[3] = { 67, 131, 67 };
#define PY 184
#define PH 40
static void arrow(int x, int y, int h, int left, unsigned c) {
    for (int i = 0; i < h; i++) { int w = (i < h / 2 ? i : h - 1 - i) * 3 / 2 + 1; fill_rect(&pic, left ? x + 20 - w : x, y + i, w, 1, c); }
}
static void draw_buttons(void) {
    unsigned c = now.playing ? RED : shade(RED, 110);
    for (int k = 0; k < 3; k++) {
        fill_rect(&pic, px[k], PY, pw[k], PH, BG);
        draw_rect(&pic, px[k], PY, pw[k], PH, c);
        draw_rect(&pic, px[k] + 1, PY + 1, pw[k] - 2, PH - 2, c);
    }
    arrow(px[0] + 11, PY + 6, 28, 1, c); arrow(px[0] + 33, PY + 6, 28, 1, c);
    arrow(px[2] + 14, PY + 6, 28, 0, c); arrow(px[2] + 36, PY + 6, 28, 0, c);
    centred(px[1] + pw[1] / 2, PY + 12, now.playing == PLAYER_PLAYING ? "STOP" : "PLAY", now.playing ? FG : DIM, 1);
}
#define TX 382
#define TY 38
#define TW 542
#define TH 40
static int slide;                /* a long title moves along: how many letters are past */
static void draw_title(void) {
    fill_rect(&pic, TX, TY, TW, TH, BG);
    draw_rect(&pic, TX, TY, TW, TH, RED); draw_rect(&pic, TX + 1, TY + 1, TW - 2, TH - 2, RED);
    const char *t = !now.card ? "No sound card" : now.playing ? now.title : "Nothing is playing";
    int n = str_len(t), fit = (TW - 20) / 16;
    char part[64];
    if (n <= fit) { centred(TX + TW / 2, TY + 4, t, now.playing ? FG : DIM, 2); return; }
    int at = slide % (n + 5);
    for (int i = 0; i < fit; i++) { int k = (at + i) % (n + 5); part[i] = k < n ? t[k] : ' '; }
    part[fit] = 0;
    draw_text(&pic, TX + 10, TY + 4, part, FG, 2);
}

static void draw_all(void) {
    fill_rect(&pic, 0, 0, pic.width, pic.height, BG);
    for (int i = 0; i < 5; i++) draw_rect(&pic, i, i, W - 2 * i, H - 2 * i, RED);
    draw_cassette(); draw_buttons(); draw_title(); draw_dial(); draw_sides();
    for (int b = 0; b < SOUND_BANDS; b++) { draw_band(b); draw_blocks(b); }
    if (!now.playing && now.card) centred(DX, 528, "Songs: open a .wav in Files, or type play", DIM, 1);
    drawn = now;
    window_show(&pic);
}

/* What has changed since it was last drawn. */
static void draw_changes(void) {
    if (now.volume != drawn.volume) { draw_dial(); show(DX - DR - 2, DY - DR - 26, 2 * DR + 5, 2 * DR + 32); }
    if (now.left != drawn.left || now.right != drawn.right || now.linked != drawn.linked) { draw_sides(); show(34, RY - 45, 300, 100); }
    for (int b = 0; b < SOUND_BANDS; b++) {
        if (now.band[b] != drawn.band[b]) { draw_band(b); show_band(b); }
        if (lit(now.level[b]) != lit(drawn.level[b])) { draw_blocks(b); show(bx[b] + 18, TOP, BLOCK_W, BOTTOM - TOP); }
    }
    if (now.playing != drawn.playing || !str_eq(now.title, drawn.title)) { slide = 0; draw_all(); }
    drawn = now;
}

/* ---------- The mouse ---------- */
enum { NOTHING, DIAL, RIGHT, LEFT, BAND };
static int held, held_from, held_far;
static long pressed_at;
static int pressed_band = -1;
static int distance(int x, int y) { return (int)(root((float)((x - DX) * (x - DX) + (y - DY) * (y - DY))) + 0.5f); }

static void set(int what, int v) { sound_set(what, v); }
static void set_volume(int v) { v = clamp(v, 0, 100); if (v != now.volume) { now.volume = v; set(SOUND_VOLUME, v); } }
static void set_side(int which, int v) {
    v = clamp(v, 0, 100);
    if (now.linked) {                                       /* both by the same amount, as far as both can go */
        int by = v - (which == RIGHT ? now.right : now.left);
        int hi = now.left > now.right ? now.left : now.right, lo = now.left < now.right ? now.left : now.right;
        by = clamp(by, -lo, 100 - hi);
        now.left += by; now.right += by;
    } else if (which == RIGHT) now.right = v; else now.left = v;
    set(SOUND_LEFT, now.left); set(SOUND_RIGHT, now.right);
}
static void set_band(int b, int v) { v = clamp(v, -12, 12); if (v != now.band[b]) { now.band[b] = v; set(SOUND_BAND + b, v); } }

static void type_volume(void) {
    char t[8];
    num(t, now.volume);
    if (!ask_text("Volume", "How loud, from 0 to 100:", t, sizeof t)) return;
    int ok = t[0] != 0;
    for (const char *c = t; *c; c++) if (*c < '0' || *c > '9') ok = *c == '%' && !c[1] && c > t ? ok : 0;
    if (!ok) { tell("Volume", "A number from 0 to 100, please."); return; }
    set_volume((int)str_to_num(t));
    set(SOUND_KEEP, 0);
}

static void press(int x, int y) {
    held = NOTHING;
    if (ui_inside(x, y, DX - 40, DY - DR - 28, 80, 24)) { type_volume(); draw_all(); return; }
    int d = distance(x, y);
    if (d <= DR + 2) { held = DIAL; held_from = now.volume; held_far = d; return; }
    if (ui_inside(x, y, SX - 8, RY - 16, SW + 16, 32)) held = RIGHT;
    else if (ui_inside(x, y, SX - 8, LY - 16, SW + 16, 32)) held = LEFT;
    if (held) { set_side(held, (x - SX) * 100 / SW); return; }
    if (ui_inside(x, y, AX - 34, AY - 62, 68, 100)) { now.linked = !now.linked; set(SOUND_LINKED, now.linked); set(SOUND_KEEP, 0); return; }
    for (int k = 0; k < 3; k++) if (ui_inside(x, y, px[k], PY, pw[k], PH)) { sound_set(SOUND_ASK, k == 0 ? PLAYER_BACK : k == 1 ? PLAYER_TOGGLE : PLAYER_NEXT); return; }
    for (int b = 0; b < SOUND_BANDS; b++) {
        if (!ui_inside(x, y, bx[b] - 13, TOP - 14, 28, BOTTOM - TOP + 28)) continue;
        int twice = pressed_band == b && uptime_ms() - pressed_at < 400;
        pressed_band = b; pressed_at = uptime_ms();
        held = BAND; held_band = b;
        if (twice) { set_band(b, 0); held = NOTHING; held_band = -1; set(SOUND_KEEP, 0); pressed_band = -1; }
        else set_band(b, clamp((MID - y + (y < MID ? STEP / 2 : -STEP / 2)) / STEP, -12, 12));
        draw_band(b); show_band(b);
        return;
    }
}
static void drag(int x, int y) {
    if (held == DIAL) set_volume(held_from + (distance(x, y) - held_far) * 100 / (DR - DC));
    else if (held == RIGHT || held == LEFT) set_side(held, (x - SX) * 100 / SW);
    else if (held == BAND) { set_band(held_band, clamp((MID - y + (y < MID ? STEP / 2 : -STEP / 2)) / STEP, -12, 12)); }
}
static void release(void) {
    int b = held_band;
    held_band = -1;
    if (held) set(SOUND_KEEP, 0);
    held = NOTHING;
    if (b >= 0) { draw_band(b); show_band(b); }
}
static void wheel(int x, int y, int by) {
    if (distance(x, y) <= DR + 8) set_volume(now.volume - 2 * by);
    else if (ui_inside(x, y, 34, RY - 16, SX + SW - 20, 32)) set_side(RIGHT, now.right - 2 * by);
    else if (ui_inside(x, y, 34, LY - 16, SX + SW - 20, 32)) set_side(LEFT, now.left - 2 * by);
    else for (int b = 0; b < SOUND_BANDS; b++) if (ui_inside(x, y, bx[b] - 13, TOP - 14, 82, BOTTOM - TOP + 28)) set_band(b, now.band[b] - (by > 0 ? 1 : -1));
}

int main(void) {
    if (sound_get(&now) != 0) { print("The Sound app can't reach the sound settings.\n"); return 1; }
    if (window_open(W, H, "Sound", &pic) != 0) { print("The Sound app needs the desktop.\n"); return 1; }
    ui_picture = &pic;
    ui_redraw = draw_all;
    draw_all();
    long turned = 0, slid = 0, keep = 0;
    for (;;) {
        struct event e;
        int got = wait_event(&e, now.playing == PLAYER_PLAYING || held ? 60 : 120);
        if (got) switch (EVENT_KIND(&e)) {
        case EVENT_MOUSE_DOWN: if (e.key & 1) press(e.x, e.y); break;
        case EVENT_MOUSE_MOVE: if (held) drag(e.x, e.y); break;
        case EVENT_MOUSE_UP: release(); break;
        case EVENT_WHEEL: wheel(e.x, e.y, e.key); keep = uptime_ms(); break;
        case EVENT_KEY:
            if (e.key == KEY_UP) set_volume(now.volume + 1);
            else if (e.key == KEY_DOWN) set_volume(now.volume - 1);
            else if (e.key == ' ') sound_set(SOUND_ASK, PLAYER_TOGGLE);
            else if (e.key == KEY_LEFT) sound_set(SOUND_ASK, PLAYER_BACK);
            else if (e.key == KEY_RIGHT) sound_set(SOUND_ASK, PLAYER_NEXT);
            else break;
            keep = uptime_ms();
            break;
        case EVENT_CLOSE: if (keep) set(SOUND_KEEP, 0); return 0;
        }
        if (keep && uptime_ms() - keep > 700) { keep = 0; set(SOUND_KEEP, 0); }   /* (the wheel and the keys: once you've stopped) */
        sound_get(&now);
        draw_changes();
        if (now.playing == PLAYER_PLAYING && uptime_ms() - turned >= 110) {
            turned = uptime_ms();
            turn = (turn + 1) % 12;
            draw_reels();
            show(CX + 44, CY + 46, CW - 88, 24);
        }
        if (now.playing && str_len(now.title) > (TW - 20) / 16 && uptime_ms() - slid >= 260) {
            slid = uptime_ms();
            slide++;
            draw_title();
            show(TX, TY, TW, TH);
        }
    }
}
