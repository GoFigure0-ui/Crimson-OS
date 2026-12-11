/* files.c — Files: look through folders and open what's in them, like
   Finder on a Mac or Files on Windows.

   Left: places (the top folder and the folders in it). Top: back and up
   buttons and the path; click a part of the path to go there. Middle:
   what's in the folder, as a list (name, kind, size) or as icons.
   Bottom: New folder, Rename, Delete, Edit.

   Double-click (or Enter) opens: a folder goes in; a picture (.bmp)
   opens in Paint; a script (in /scripts) runs in a new terminal;
   anything else opens in Editor (Ed7 V6). Drag something onto a folder
   (or a place) to move it there.

   Search (Ed7 V4.1): type in the box at the top right (or press Ctrl+F)
   to find files and folders anywhere on the disk whose names contain
   what you typed. Results show which folder each is in; open them like
   anything else. Esc or the [x] goes back to the folder.

   Keys: arrows choose, Enter opens, Backspace goes up, Delete deletes,
   Ctrl+N new folder, Ctrl+R rename, Ctrl+L list/icons, Ctrl+F search,
   a letter jumps to the first name starting with it. */
#include "myos.h"

#define BG    UI_BG
#define FG    UI_FG
#define DIM   UI_DIM
#define RED   UI_RED
#define WHITE UI_WHITE

#define TOP_H    38
#define BOT_H    38
#define PLACES_W 150
#define ROW_H    20
#define CELL_W   100
#define CELL_H   82
#define SBW      12
#define MAX_ITEMS 512
#define MAX_PLACES 12
#define PATH_MAX 256
#define SEARCH_W 220             /* the search box, with its [x] */

static struct picture pic;
static int W, H;
static int lx, ly, lw, lh;              /* the list area */

static char here[PATH_MAX] = "/";       /* the folder shown */
static struct entry items[MAX_ITEMS];
static int nitems, sel = -1, scroll;
static int icons;                       /* 1 = icon view */
static char status[120];

/* Searching: the results replace the folder's contents, and each one
   remembers the folder it was found in. */
static int searching, search_focus, search_capped;
static struct text_box search_box;
static long search_due;                 /* when typing stops: search then (0 = nothing waiting) */
static char item_dir[MAX_ITEMS][PATH_MAX];

static char history[16][PATH_MAX];      /* for Back */
static int nhistory;

static char places[MAX_PLACES][PATH_MAX];
static int nplaces;

/* ---------- Small text helpers ---------- */
static char *put(char *o, const char *s) { while (*s) *o++ = *s++; *o = 0; return o; }
static char *put_num(char *o, long n) {
    char t[24]; int k = 0;
    do { t[k++] = (char)('0' + n % 10); n /= 10; } while (n);
    while (k) *o++ = t[--k];
    *o = 0;
    return o;
}
static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int compare(const char *a, const char *b) {          /* ignoring capitals */
    while (*a && lower(*a) == lower(*b)) { a++; b++; }
    return lower(*a) - lower(*b);
}
static int ends_with(const char *s, const char *end) {
    int n = str_len(s), m = str_len(end);
    if (m > n) return 0;
    for (int i = 0; i < m; i++) if (lower(s[n - m + i]) != lower(end[i])) return 0;
    return 1;
}
static int contains(const char *s, char c) { for (; *s; s++) if (*s == c) return 1; return 0; }

/* folder + "/" + name */
static void join(char *out, const char *folder, const char *name) {
    char *o = put(out, folder);
    if (o[-1] != '/') *o++ = '/';
    put(o, name);
}
static void parent_of(char *p) {                            /* "/a/b" -> "/a", "/a" -> "/" */
    int n = str_len(p);
    while (n > 1 && p[n - 1] != '/') n--;
    if (n > 1) n--;
    p[n] = 0;
}
static const char *last_part(const char *p) {
    const char *b = p;
    for (; *p; p++) if (*p == '/' && p[1]) b = p + 1;
    return b;
}

static const char *dir_of(int i) { return searching ? item_dir[i] : here; }
static void item_path(int i, char *out) { join(out, dir_of(i), items[i].name); }

static char *put_size(char *o, long n) {
    if (n < 1024) { o = put_num(o, n); return put(o, n == 1 ? " byte" : " bytes"); }
    if (n < 1024 * 1024) { o = put_num(o, (n + 1023) / 1024); return put(o, " KB"); }
    long tenths = (n * 10 + 1024 * 1024 - 1) / (1024 * 1024);
    o = put_num(o, tenths / 10); *o++ = '.'; o = put_num(o, tenths % 10);
    return put(o, " MB");
}

/* ---------- What things are ---------- */
enum { K_FOLDER, K_PICTURE, K_SCRIPT, K_TEXT, K_FILE, K_PROGRAM, K_WINDOWS, K_SOUND };
static const char *const kind_names[] = { "Folder", "Picture", "Script", "Text", "File", "Program", "Windows program", "Sound" };

static int kind_of(const struct entry *e) {
    if (e->is_dir) return K_FOLDER;
    if (ends_with(e->name, ".bmp")) return K_PICTURE;
    /* (Ed9 V3) Programs to install: by their names only (reading every
       file to look would count as opening it, and the watchdog counts). */
    if (ends_with(e->name, ".crimson")) return K_PROGRAM;
    if (ends_with(e->name, ".exe") || ends_with(e->name, ".EXE")) return K_WINDOWS;
    if (ends_with(e->name, ".wav") || ends_with(e->name, ".WAV")) return K_SOUND;   /* (Ed9 V5) */
    if (str_eq(dir_of((int)(e - items)), "/scripts")) return K_SCRIPT;
    if (ends_with(e->name, ".txt") || ends_with(e->name, ".md") || !contains(e->name, '.')) return K_TEXT;
    return K_FILE;
}

/* ---------- Reading folders ---------- */
static void sort_items(void) {                               /* folders first, then by name */
    for (int i = 1; i < nitems; i++) {
        struct entry e = items[i];
        int j = i - 1;
        while (j >= 0 && (items[j].is_dir < e.is_dir ||
               (items[j].is_dir == e.is_dir && compare(items[j].name, e.name) > 0))) {
            items[j + 1] = items[j];
            j--;
        }
        items[j + 1] = e;
    }
}

/* Reads the folder again. 1 if anything changed. */
static int load(void) {
    static struct entry fresh[MAX_ITEMS];
    int n = 0;
    long cursor = 0;
    struct entry e;
    while (n < MAX_ITEMS && list_folder(here, &cursor, &e) == 1) fresh[n++] = e;
    int same = n == nitems;
    char keep[64] = "";
    if (sel >= 0 && sel < nitems) put(keep, items[sel].name);
    struct entry *old = items;
    for (int i = 0; same && i < n; i++) {                   /* (compare before sorting: same order from MyOS) */
        int found = 0;
        for (int k = 0; k < nitems && !found; k++)
            if (str_eq(old[k].name, fresh[i].name) && old[k].size == fresh[i].size && old[k].is_dir == fresh[i].is_dir) found = 1;
        if (!found) same = 0;
    }
    if (same) return 0;
    for (int i = 0; i < n; i++) items[i] = fresh[i];
    nitems = n;
    sort_items();
    sel = -1;
    for (int i = 0; i < nitems; i++) if (keep[0] && str_eq(items[i].name, keep)) sel = i;
    return 1;
}

/* ---------- Searching ---------- */
static int name_matches(const char *name, const char *q) {     /* q inside name, ignoring capitals */
    for (; *name; name++) {
        int k = 0;
        while (q[k] && name[k] && lower(name[k]) == lower(q[k])) k++;
        if (!q[k]) return 1;
    }
    return !*q;
}

static void walk(const char *dir, const char *q, int depth) {
    long cursor = 0;
    struct entry e;
    char sub[PATH_MAX];
    while (list_folder(dir, &cursor, &e) == 1) {
        if (name_matches(e.name, q)) {
            if (nitems < MAX_ITEMS) { items[nitems] = e; put(item_dir[nitems], dir); nitems++; }
            else search_capped = 1;
        }
        if (e.is_dir && depth < 32 && str_len(dir) + str_len(e.name) + 2 < PATH_MAX) {
            join(sub, dir, e.name);
            walk(sub, q, depth + 1);
        }
    }
}

static void sort_results(void) {                            /* folders first, then name, then folder */
    static char dir_tmp[PATH_MAX];
    for (int i = 1; i < nitems; i++) {
        struct entry e = items[i];
        put(dir_tmp, item_dir[i]);
        int j = i - 1;
        for (; j >= 0; j--) {
            int c = items[j].is_dir != e.is_dir ? (items[j].is_dir ? -1 : 1) : compare(items[j].name, e.name);
            if (c == 0) c = compare(item_dir[j], dir_tmp);
            if (c <= 0) break;
            items[j + 1] = items[j];
            put(item_dir[j + 1], item_dir[j]);
        }
        items[j + 1] = e;
        put(item_dir[j + 1], dir_tmp);
    }
}

static void set_title(void);
static void run_search(void) {
    search_box.text[search_box.len] = 0;
    searching = 1;
    search_capped = 0;
    nitems = 0; scroll = 0;
    walk("/", search_box.text, 0);
    sort_results();
    sel = nitems ? 0 : -1;
    set_title();
}

static void stop_search(void) {
    if (!searching && !search_box.len) { search_focus = 0; return; }
    searching = 0; search_focus = 0; search_due = 0;
    text_box_set(&search_box, "");
    nitems = 0; sel = -1; scroll = 0;
    load();
    if (nitems) sel = 0;
    set_title();
}

/* After a change: the folder again, or the search again. */
static void refresh(void) {
    if (!searching) { load(); return; }
    int was = sel;
    run_search();
    sel = was < nitems ? was : nitems - 1;
}

static void load_places(void) {
    nplaces = 0;
    put(places[nplaces++], "/");
    long cursor = 0;
    struct entry e;
    while (nplaces < MAX_PLACES && list_folder("/", &cursor, &e) == 1)
        if (e.is_dir) join(places[nplaces++], "/", e.name);
    for (int i = 2; i < nplaces; i++) {                      /* in order */
        char t[PATH_MAX];
        put(t, places[i]);
        int j = i - 1;
        while (j >= 1 && compare(places[j], t) > 0) { put(places[j + 1], places[j]); j--; }
        put(places[j + 1], t);
    }
}

/* ---------- Layout and drawing ---------- */
static void layout(void) {
    W = pic.width; H = pic.height;
    lx = PLACES_W; ly = TOP_H + (icons ? 0 : ROW_H);
    lw = W - PLACES_W - SBW; lh = H - ly - BOT_H;
    if (lw < 40) lw = 40;
    if (lh < 20) lh = 20;
}

static int per_row(void) { int n = lw / CELL_W; return n < 1 ? 1 : n; }
static int content_h(void) { return icons ? (nitems + per_row() - 1) / per_row() * CELL_H : nitems * ROW_H; }
static void clamp_scroll(void) {
    int max = content_h() - lh;
    if (scroll > max) scroll = max;
    if (scroll < 0) scroll = 0;
}

/* Where item i is drawn (may be outside the list area). */
static void item_box(int i, int *x, int *y, int *w, int *h) {
    if (icons) {
        *x = lx + (i % per_row()) * CELL_W; *y = ly + (i / per_row()) * CELL_H - scroll;
        *w = CELL_W; *h = CELL_H;
    } else {
        *x = lx; *y = ly + i * ROW_H - scroll; *w = lw; *h = ROW_H;
    }
}

static int item_at(int x, int y) {
    if (!ui_inside(x, y, lx, ly, lw, lh)) return -1;
    for (int i = 0; i < nitems; i++) {
        int bx, by, bw, bh;
        item_box(i, &bx, &by, &bw, &bh);
        if (ui_inside(x, y, bx, by, bw, bh)) return i;
    }
    return -1;
}

/* Drawing is clipped to the list area by drawing into a strip and
   copying; simpler: things that stick out are painted over afterwards. */
static void big_icon(int x, int y, int k, unsigned c) {
    struct picture *p = &pic;
    switch (k) {
    case K_FOLDER:
        fill_rect(p, x + 2, y + 6, 12, 5, c);
        fill_rect(p, x + 2, y + 10, 30, 20, c);
        fill_rect(p, x + 4, y + 13, 26, 15, BG);
        fill_rect(p, x + 4, y + 13, 26, 2, c == FG ? DIM : c);
        break;
    case K_PICTURE:
        draw_rect(p, x + 2, y + 4, 30, 24, c);
        draw_rect(p, x + 3, y + 5, 28, 22, c);
        fill_circle(p, x + 24, y + 11, 3, RED);
        for (int i = 0; i < 10; i++) {
            fill_rect(p, x + 6 + i, y + 24 - i, 1, i + 1, c);
            fill_rect(p, x + 25 - i, y + 24 - i / 2, 1, i / 2 + 1, c);
        }
        break;
    default:
        draw_rect(p, x + 6, y + 2, 22, 28, c);
        fill_rect(p, x + 21, y + 2, 7, 7, BG);
        draw_line(p, x + 21, y + 2, x + 27, y + 8, c);
        draw_rect(p, x + 21, y + 2, 1, 7, c);
        fill_rect(p, x + 21, y + 8, 7, 1, c);
        if (k == K_SCRIPT) draw_text(p, x + 9, y + 12, ">_", RED, 1);
        else for (int i = 0; i < 4; i++) fill_rect(p, x + 10, y + 13 + i * 4, i == 3 ? 8 : 14, 1, c);
        break;
    }
}

static void small_icon(int x, int y, int k, unsigned c) {
    struct picture *p = &pic;
    if (k == K_FOLDER) { fill_rect(p, x, y + 2, 6, 3, c); draw_rect(p, x, y + 4, 15, 10, c); fill_rect(p, x, y + 4, 15, 2, c); }
    else if (k == K_PICTURE) { draw_rect(p, x, y + 2, 15, 12, c); fill_rect(p, x + 2, y + 9, 5, 4, c); fill_rect(p, x + 7, y + 10, 6, 3, c); draw_pixel(p, x + 11, y + 5, RED); draw_pixel(p, x + 12, y + 5, RED); }
    else {
        draw_rect(p, x + 2, y + 1, 11, 14, c);
        if (k == K_SCRIPT) fill_rect(p, x + 4, y + 6, 4, 2, RED);
        else { fill_rect(p, x + 4, y + 5, 7, 1, c); fill_rect(p, x + 4, y + 8, 7, 1, c); fill_rect(p, x + 4, y + 11, 5, 1, c); }
    }
}

/* Text cut to fit `chars` characters, with ".." when cut. */
static void fit_text(char *out, const char *s, int chars) {
    int n = str_len(s);
    if (chars < 3) chars = 3;
    if (n <= chars) { put(out, s); return; }
    int i;
    for (i = 0; i < chars - 2; i++) out[i] = s[i];
    out[i++] = '.'; out[i++] = '.'; out[i] = 0;
}

static int drag_item = -1, drag_on;             /* something being dragged to a folder */
static int drop_target = -1, drop_place = -1;

static void draw_items(void) {
    fill_rect(&pic, lx, ly, lw, lh, BG);
    if (nitems == 0) draw_text(&pic, lx + 20, ly + 20, searching ? "Nothing found." : "This folder is empty.", DIM, 1);
    for (int i = 0; i < nitems; i++) {
        int x, y, w, h;
        item_box(i, &x, &y, &w, &h);
        if (y + h <= ly || y >= ly + lh) continue;
        int k = kind_of(&items[i]), on = i == sel, target = i == drop_target;
        char t[80];
        if (icons) {
            if (on) fill_rect(&pic, x + 4, y + 2, w - 8, h - 4, RED);
            if (target) draw_rect(&pic, x + 4, y + 2, w - 8, h - 4, WHITE);
            big_icon(x + (w - 34) / 2, y + 8, k, on ? BG : (k == K_FOLDER ? FG : FG));
            fit_text(t, items[i].name, (w - 8) / 8);
            draw_text(&pic, x + (w - text_width(t, 1)) / 2, y + 50, t, on ? BG : FG, 1);
        } else {
            if (on) fill_rect(&pic, x, y, w, h, RED);
            if (target) draw_rect(&pic, x, y, w, h, WHITE);
            unsigned c = on ? BG : FG;
            small_icon(x + 8, y + 2, k, c);
            int name_w = w - 32 - 190 - (searching ? 190 : 0);
            fit_text(t, items[i].name, name_w / 8);
            draw_text(&pic, x + 32, y + 2, t, c, 1);
            if (searching) {                                /* where it is */
                fit_text(t, item_dir[i], 22);
                draw_text(&pic, x + w - 376, y + 2, t, on ? BG : DIM, 1);
            }
            draw_text(&pic, x + w - 186, y + 2, kind_names[k], on ? BG : DIM, 1);
            if (!items[i].is_dir) {
                put_size(t, items[i].size);
                draw_text(&pic, x + w - 8 - text_width(t, 1), y + 2, t, on ? BG : DIM, 1);
            }
        }
    }
    /* What stuck out above or below the list goes under the bars. */
    fill_rect(&pic, lx, 0, lw + SBW, ly, BG);
    fill_rect(&pic, lx, ly + lh, lw + SBW, H - ly - lh, BG);
    /* The scroll bar */
    fill_rect(&pic, lx + lw, ly, SBW, lh, BG);
    fill_rect(&pic, lx + lw + SBW / 2, ly, 1, lh, DIM);
    int total = content_h();
    if (total > lh) {
        int len = lh * lh / total;
        if (len < 20) len = 20;
        int pos = (lh - len) * scroll / (total - lh);
        fill_rect(&pic, lx + lw + 3, ly + pos, SBW - 5, len, FG);
    }
}

/* The path as buttons: "/" then each folder. Their places on screen: */
#define MAX_CRUMBS 16
static int crumb_x[MAX_CRUMBS], crumb_w[MAX_CRUMBS], ncrumbs;
static char crumb_path[MAX_CRUMBS][PATH_MAX];

static void draw_top(void) {
    fill_rect(&pic, 0, 0, W, TOP_H, BG);
    ui_button(&pic, 8, 7, 28, 24, "<", nhistory ? UI_NORMAL : UI_OFF);
    ui_button(&pic, 40, 7, 28, 24, "^", str_eq(here, "/") ? UI_OFF : UI_NORMAL);
    /* The path, cut from the left if it's too long. */
    ncrumbs = 0;
    char part[PATH_MAX];
    put(crumb_path[ncrumbs], "/");
    ncrumbs++;
    const char *p = here + 1;
    while (*p && ncrumbs < MAX_CRUMBS) {
        int n = 0;
        while (p[n] && p[n] != '/') n++;
        int base = str_len(crumb_path[ncrumbs - 1]);
        char *o = put(crumb_path[ncrumbs], crumb_path[ncrumbs - 1]);
        if (base > 1) *o++ = '/';
        for (int i = 0; i < n; i++) *o++ = p[i];
        *o = 0;
        ncrumbs++;
        p += n;
        if (*p == '/') p++;
    }
    int right = W - 178 - SEARCH_W, x = 80;
    /* The search box, left of List/Icons. */
    int sx = W - 164 - SEARCH_W;
    text_box_draw(&pic, &search_box, sx, 8, SEARCH_W - 26, search_focus);
    if (!search_box.len && !search_focus) draw_text(&pic, sx + 6, 11, "Search all folders", DIM, 1);
    ui_button(&pic, sx + SEARCH_W - 24, 8, 22, 22, "x", searching || search_box.len ? UI_NORMAL : UI_OFF);
    if (searching) {                                            /* instead of the path */
        char t[200], *o = put(t, "Found ");
        o = put_num(o, nitems);
        o = put(o, search_capped ? "+ for \"" : " for \"");
        char q[40];
        fit_text(q, search_box.text, 24);
        o = put(o, q);
        put(o, "\"");
        char shown[200];
        fit_text(shown, t, (right - 80) / 8);
        draw_text(&pic, 80, 11, shown, WHITE, 1);
        ncrumbs = 0;
        goto buttons;
    }
    int first = 0, need;
    do {                                                        /* drop parts on the left until it fits */
        need = 80;
        for (int i = first; i < ncrumbs; i++) need += text_width(i ? last_part(crumb_path[i]) : "/", 1) + 14;
        if (need > right && first < ncrumbs - 1) first++;
        else break;
    } while (1);
    if (first) { draw_text(&pic, x, 11, "..", DIM, 1); x += 20; }
    for (int i = 0; i < ncrumbs; i++) {
        crumb_w[i] = 0;
        if (i < first) continue;
        put(part, i ? last_part(crumb_path[i]) : "/");
        int w = text_width(part, 1) + 8;
        crumb_x[i] = x; crumb_w[i] = w;
        int last = i == ncrumbs - 1;
        draw_text(&pic, x + 4, 11, part, last ? WHITE : FG, 1);
        if (last) fill_rect(&pic, x + 4, 28, w - 8, 2, RED);
        x += w;
        if (!last && i > 0) { draw_text(&pic, x, 11, "/", DIM, 1); x += 6; }
        else if (!last) x += 0;
    }
buttons:
    ui_button(&pic, W - 156, 7, 70, 24, "List", icons ? UI_NORMAL : UI_ACTIVE);
    ui_button(&pic, W - 82, 7, 70, 24, "Icons", icons ? UI_ACTIVE : UI_NORMAL);
    fill_rect(&pic, 0, TOP_H - 1, W, 1, DIM);
    if (!icons) {                                               /* column titles */
        fill_rect(&pic, lx, TOP_H, lw + SBW, ROW_H, BG);
        draw_text(&pic, lx + 32, TOP_H + 2, "NAME", DIM, 1);
        draw_text(&pic, lx + lw - 186, TOP_H + 2, "KIND", DIM, 1);
        if (searching) draw_text(&pic, lx + lw - 376, TOP_H + 2, "FOLDER", DIM, 1);
        draw_text(&pic, lx + lw - 8 - text_width("SIZE", 1), TOP_H + 2, "SIZE", DIM, 1);
    }
}

static void draw_places(void) {
    fill_rect(&pic, 0, TOP_H, PLACES_W, H - TOP_H - BOT_H, BG);
    fill_rect(&pic, PLACES_W - 4, TOP_H, 1, H - TOP_H - BOT_H, DIM);
    draw_text(&pic, 12, TOP_H + 8, "PLACES", RED, 1);
    for (int i = 0; i < nplaces; i++) {
        int y = TOP_H + 30 + i * 22;
        if (y + 22 > H - BOT_H) break;
        int on = str_eq(places[i], here), target = i == drop_place;
        char t[40];
        fit_text(t, i == 0 ? "Top folder" : last_part(places[i]), (PLACES_W - 40) / 8);
        if (on) fill_rect(&pic, 6, y, PLACES_W - 16, 20, RED);
        if (target) draw_rect(&pic, 6, y, PLACES_W - 16, 20, WHITE);
        small_icon(12, y + 2, K_FOLDER, on ? BG : FG);
        draw_text(&pic, 32, y + 2, t, on ? BG : FG, 1);
    }
}

enum { B_NEW, B_RENAME, B_DELETE, B_EDIT, B_COUNT };
static const char *const bottom_labels[B_COUNT] = { "New folder", "Rename", "Delete", "Edit as text" };
static int bottom_x(int b) { int x = 8; for (int i = 0; i < b; i++) x += text_width(bottom_labels[i], 1) + 24; return x; }
static int bottom_w(int b) { return text_width(bottom_labels[b], 1) + 18; }
static int bottom_on(int b) {
    if (b == B_NEW) return 1;
    if (sel < 0) return 0;
    return b != B_EDIT || !items[sel].is_dir;
}

static void draw_bottom(void) {
    int y = H - BOT_H;
    fill_rect(&pic, 0, y, W, BOT_H, BG);
    fill_rect(&pic, 0, y, W, 1, DIM);
    for (int b = 0; b < B_COUNT; b++)
        ui_button(&pic, bottom_x(b), y + 7, bottom_w(b), 24, bottom_labels[b], bottom_on(b) ? UI_NORMAL : UI_OFF);
    char t[160], *o = t;
    if (status[0]) put(t, status);
    else if (sel >= 0) {
        o = put(o, kind_names[kind_of(&items[sel])]);
        if (!items[sel].is_dir) { o = put(o, ", "); o = put_size(o, items[sel].size); }
        if (searching) { o = put(o, ", in "); put(o, item_dir[sel]); }
    } else {
        o = put_num(o, nitems);
        put(o, nitems == 1 ? " item" : " items");
    }
    int sx = bottom_x(B_COUNT) + 8;
    char shown[160];
    fit_text(shown, t, (W - sx - 8) / 8);
    draw_text(&pic, sx, y + 11, shown, status[0] ? FG : DIM, 1);
}

static void draw_all(void) {
    layout();
    clamp_scroll();
    fill_rect(&pic, 0, 0, W, H, BG);
    draw_items();
    draw_top();
    draw_places();
    draw_bottom();
    window_show(&pic);
}

static void set_title(void) {
    char t[PATH_MAX + 16], *o = put(t, "Files - ");
    put(o, searching ? "Search" : str_eq(here, "/") ? "Top folder" : last_part(here));
    window_title(t, "Files");
}

/* ---------- Moving around ---------- */
static void go(const char *folder, int remember) {
    int was_searching = searching;
    if (searching || search_box.len) { searching = 0; search_focus = 0; search_due = 0; text_box_set(&search_box, ""); }
    if (str_eq(folder, here)) {
        if (was_searching) { nitems = 0; sel = -1; scroll = 0; load(); if (nitems) sel = 0; set_title(); }
        return;
    }
    if (!is_folder(folder) && !str_eq(folder, "/")) {
        char msg[PATH_MAX + 40], *o = put(msg, "There's no folder ");
        put(o, folder);
        tell("Files", msg);
        return;
    }
    if (remember) {
        if (nhistory == 16) { for (int i = 1; i < 16; i++) put(history[i - 1], history[i]); nhistory--; }
        put(history[nhistory++], here);
    }
    put(here, folder);
    nitems = 0; sel = -1; scroll = 0; status[0] = 0;
    load();
    if (nitems) sel = 0;
    set_title();
}

static void back(void) {
    if (!nhistory) return;
    char to[PATH_MAX];
    put(to, history[--nhistory]);
    go(to, 0);
}

static void up(void) {
    if (str_eq(here, "/")) return;
    char to[PATH_MAX], was[64];
    put(was, last_part(here));
    put(to, here);
    parent_of(to);
    go(to, 1);
    for (int i = 0; i < nitems; i++) if (str_eq(items[i].name, was)) sel = i;   /* where we came from */
}

static void reveal(void) {                                   /* scrolls so the chosen one shows */
    if (sel < 0) return;
    int x, y, w, h;
    item_box(sel, &x, &y, &w, &h);
    if (y < ly) scroll -= ly - y;
    if (y + h > ly + lh) scroll += y + h - (ly + lh);
    clamp_scroll();
}

/* ---------- Doing things ---------- */
static void say(const char *s) { put(status, s); }

static void open_item(int i) {
    if (i < 0 || i >= nitems) return;
    char p[PATH_MAX], cmd[PATH_MAX + 8], msg[PATH_MAX + 40];
    item_path(i, p);
    int k = kind_of(&items[i]), r;
    if (k == K_FOLDER) { go(p, 1); return; }
    char *o;
    if (k == K_PROGRAM || k == K_WINDOWS) {           /* (Ed9 V3) Crimson OS itself asks you */
        say("Crimson OS is asking you about installing it...");
        draw_all();
        r = install_program(p);
        if (r == 0) o = put(msg, "Installed. Type its name in a terminal to run it ('installed' lists it).");
        else if (r == -48) o = put(msg, "Crimson can't run this Windows program ('security' says why).");
        else { o = put(msg, "Not installed: "); o = put(o, error_text(r)); }
        say(msg);
        return;
    }
    if (k == K_PICTURE) { r = launch("paint", p); o = put(msg, "Opening "); }
    else if (k == K_SCRIPT) { o = put(cmd, "run "); put(o, p); r = open_terminal(cmd); o = put(msg, "Running "); }
    else if (k == K_SOUND) { o = put(cmd, "play "); put(o, p); r = open_terminal(cmd); o = put(msg, "Playing "); }   /* (Ed9 V5) */
    else { r = launch("editor", p); o = put(msg, "Opening "); }
    put(o, items[i].name);
    if (r < 0) put(msg, "Crimson OS couldn't open it (too many windows?)");
    say(msg);
}

static void edit_item(int i) {
    if (i < 0 || items[i].is_dir) return;
    char p[PATH_MAX];
    item_path(i, p);
    launch("editor", p);
    say("Opening it in Editor");
}

static int good_name(const char *n) {
    if (!n[0] || contains(n, '/') || str_eq(n, ".") || str_eq(n, "..")) {
        tell("Files", "A name can't be empty, contain /, or be . or ..");
        return 0;
    }
    if (str_len(n) > 59) { tell("Files", "That name is too long (59 letters at most)."); return 0; }
    return 1;
}

static void select_name(const char *n) { for (int i = 0; i < nitems; i++) if (str_eq(items[i].name, n)) sel = i; reveal(); }

static void new_folder(void) {
    char name[64] = "new-folder", p[PATH_MAX];
    if (!ask_text("New folder", "Name for the new folder:", name, sizeof name) || !good_name(name)) return;
    join(p, here, name);
    int r = make_folder(p);
    if (r < 0) {
        char msg[120], *o = put(msg, "Can't make it: ");
        put(o, error_text(r));
        tell("New folder", msg);
        return;
    }
    refresh();
    load_places();
    select_name(name);
    say("Folder made");
}

static void rename_item(void) {
    if (sel < 0) return;
    char name[64], from[PATH_MAX], to[PATH_MAX];
    put(name, items[sel].name);
    if (!ask_text("Rename", "New name:", name, sizeof name) || !good_name(name) || str_eq(name, items[sel].name)) return;
    item_path(sel, from);
    join(to, dir_of(sel), name);
    int r = file_rename(from, to);
    if (r < 0) {
        char msg[120], *o = put(msg, "Can't rename it: ");
        put(o, error_text(r));
        tell("Rename", msg);
        return;
    }
    refresh();
    load_places();
    select_name(name);
    say("Renamed");
}

/* How many things are inside folder p (all the way down). */
static long count_inside(const char *p, int depth) {
    long n = 0, cursor = 0;
    struct entry e;
    char sub[PATH_MAX];
    while (list_folder(p, &cursor, &e) == 1) {
        n++;
        if (e.is_dir && depth < 32 && str_len(p) + str_len(e.name) + 2 < PATH_MAX) {
            join(sub, p, e.name);
            n += count_inside(sub, depth + 1);
        }
    }
    return n;
}

/* Deletes p, and everything in it if it's a folder. */
static long delete_all(const char *p, int depth) {
    if (is_folder(p) && depth < 32) {
        char sub[PATH_MAX];
        struct entry e;
        for (;;) {                                          /* always the first: the list shrinks */
            long cursor = 0;
            if (list_folder(p, &cursor, &e) != 1) break;
            if (str_len(p) + str_len(e.name) + 2 >= PATH_MAX) return -4;
            join(sub, p, e.name);
            long r = delete_all(sub, depth + 1);
            if (r < 0) return r;
        }
    }
    return file_delete(p);
}

static void delete_item(void) {
    if (sel < 0) return;
    char p[PATH_MAX], msg[200], *o;
    item_path(sel, p);
    if (items[sel].is_dir) {
        long n = count_inside(p, 0);
        o = put(msg, "Delete the folder ");
        o = put(o, items[sel].name);
        if (n) { o = put(o, "\nand the "); o = put_num(o, n); o = put(o, n == 1 ? " thing in it" : " things in it"); }
        put(o, "?\nThis can't be undone.");
    } else {
        o = put(msg, "Delete ");
        o = put(o, items[sel].name);
        put(o, "?\nThis can't be undone.");
    }
    if (ask_choice("Delete", msg, "Delete|Cancel") != 0) return;
    long r = delete_all(p, 0);
    if (r < 0) {
        o = put(msg, "Can't delete it: ");
        put(o, error_text(r));
        tell("Delete", msg);
    } else say("Deleted");
    int was = sel;
    refresh();
    load_places();
    sel = was < nitems ? was : nitems - 1;
}

/* Moves item i into folder `to`. */
static void move_to(int i, const char *to) {
    char from[PATH_MAX], dest[PATH_MAX], msg[PATH_MAX + 60], *o;
    item_path(i, from);
    if (str_eq(to, dir_of(i)) || str_eq(from, to)) return;
    if (str_len(to) + str_len(items[i].name) + 2 >= PATH_MAX) { tell("Move", "The path would be too long."); return; }
    join(dest, to, items[i].name);
    int r = file_rename(from, dest);
    if (r < 0) {
        o = put(msg, "Can't move it: ");
        put(o, error_text(r));
        tell("Move", msg);
        return;
    }
    o = put(msg, "Moved ");
    o = put(o, items[i].name);
    o = put(o, " to ");
    put(o, str_eq(to, "/") ? "the top folder" : last_part(to));
    say(msg);
    refresh();
    load_places();
}

/* ---------- Mouse and keys ---------- */
static long last_ms;
static int last_item = -1;
static int down_x, down_y, scrolling, sc_from, sc_start;

static int place_at(int x, int y) {
    for (int i = 0; i < nplaces; i++) {
        int py = TOP_H + 30 + i * 22;
        if (py + 22 > H - BOT_H) break;
        if (ui_inside(x, y, 6, py, PLACES_W - 16, 20)) return i;
    }
    return -1;
}

static void button(int b) {
    status[0] = 0;
    if (!bottom_on(b)) return;
    if (b == B_NEW) new_folder();
    else if (b == B_RENAME) rename_item();
    else if (b == B_DELETE) delete_item();
    else edit_item(sel);
}

static void press(int x, int y) {
    status[0] = 0;
    int sx = W - 164 - SEARCH_W;
    if (ui_inside(x, y, sx + SEARCH_W - 24, 8, 22, 22)) { stop_search(); return; }   /* [x] */
    if (ui_inside(x, y, sx, 8, SEARCH_W - 26, 22)) {
        search_focus = 1;
        text_box_click(&search_box, x - sx);
        return;
    }
    search_focus = 0;
    if (ui_inside(x, y, 8, 7, 28, 24)) { back(); return; }
    if (ui_inside(x, y, 40, 7, 28, 24)) { up(); return; }
    if (ui_inside(x, y, W - 156, 7, 70, 24)) { icons = 0; scroll = 0; reveal(); return; }
    if (ui_inside(x, y, W - 82, 7, 70, 24)) { icons = 1; scroll = 0; reveal(); return; }
    for (int i = 0; i < ncrumbs; i++)
        if (crumb_w[i] && ui_inside(x, y, crumb_x[i], 4, crumb_w[i], 30)) { go(crumb_path[i], 1); return; }
    int pl = place_at(x, y);
    if (pl >= 0) { go(places[pl], 1); return; }
    for (int b = 0; b < B_COUNT; b++)
        if (ui_inside(x, y, bottom_x(b), H - BOT_H + 7, bottom_w(b), 24)) { button(b); return; }
    if (ui_inside(x, y, lx + lw, ly, SBW, lh)) { scrolling = 1; sc_from = y; sc_start = scroll; return; }
    int i = item_at(x, y);
    long now = uptime_ms();
    if (i >= 0 && i == last_item && now - last_ms < 450) {   /* double-click */
        last_item = -1;
        open_item(i);
        return;
    }
    last_item = i; last_ms = now;
    sel = i;
    if (i >= 0 && !searching) { drag_item = i; drag_on = 0; down_x = x; down_y = y; }
}

static int drag(int x, int y) {                             /* 1 if anything to redraw */
    if (scrolling) {
        int total = content_h();
        if (total <= lh) return 0;
        scroll = sc_start + (y - sc_from) * total / lh;
        clamp_scroll();
        return 1;
    }
    if (drag_item < 0) return 0;
    if (!drag_on && (x - down_x) * (x - down_x) + (y - down_y) * (y - down_y) < 36) return 0;
    drag_on = 1;
    int t = item_at(x, y), p = place_at(x, y);
    if (t >= 0 && (!items[t].is_dir || t == drag_item)) t = -1;
    if (t != drop_target || p != drop_place) { drop_target = t; drop_place = p; say(t >= 0 || p >= 0 ? "Let go to move it there" : "Drag onto a folder to move it"); return 1; }
    return 0;
}

static void release(void) {
    scrolling = 0;
    if (drag_item >= 0 && drag_on) {
        status[0] = 0;
        char to[PATH_MAX];
        if (drop_target >= 0) { item_path(drop_target, to); move_to(drag_item, to); }
        else if (drop_place >= 0) move_to(drag_item, places[drop_place]);
        last_item = -1;
    }
    drag_item = -1; drag_on = 0; drop_target = drop_place = -1;
}

static void key(int k) {
    status[0] = 0;
    if (k == KEY_CTRL('f')) { search_focus = 1; return; }
    if (search_focus) {                                     /* typing in the search box */
        if (k == KEY_DOWN || k == '\t') { search_focus = 0; if (nitems && sel < 0) sel = 0; reveal(); return; }
        int before = search_box.len;
        char old[128];
        put(old, search_box.text);
        int r = text_box_key(&search_box, k);
        search_box.text[search_box.len] = 0;
        if (r == -1) { stop_search(); return; }
        if (r == 1) {                                       /* Enter: now, and into the results */
            search_due = 0;
            if (search_box.len) { run_search(); search_focus = 0; } else stop_search();
            return;
        }
        if (search_box.len != before || !str_eq(old, search_box.text))
            search_due = uptime_ms() + 350;                 /* when typing pauses */
        return;
    }
    if (k == KEY_ESCAPE && searching) { stop_search(); return; }
    int step = icons ? per_row() : 1;
    switch (k) {
    case KEY_UP:    sel = sel < 0 ? 0 : (sel - step >= 0 ? sel - step : sel); break;
    case KEY_DOWN:  sel = sel < 0 ? 0 : (sel + step < nitems ? sel + step : sel); break;
    case KEY_LEFT:  if (icons && sel > 0) sel--; else if (!icons) up(); break;
    case KEY_RIGHT: if (icons && sel + 1 < nitems) sel++; else if (!icons && sel >= 0 && items[sel].is_dir) open_item(sel); break;
    case KEY_HOME:  sel = nitems ? 0 : -1; break;
    case KEY_END:   sel = nitems - 1; break;
    case KEY_PAGE_UP:   sel = sel - lh / ROW_H * step; if (sel < 0) sel = nitems ? 0 : -1; break;
    case KEY_PAGE_DOWN: sel = sel + lh / ROW_H * step; if (sel >= nitems) sel = nitems - 1; break;
    case '\n': case '\r': open_item(sel); break;
    case '\b':      up(); break;
    case KEY_DELETE: delete_item(); break;
    case KEY_CTRL('n'): new_folder(); break;
    case KEY_CTRL('r'): rename_item(); break;
    case KEY_CTRL('l'): icons = !icons; break;
    default:
        if (k > ' ' && k <= '~') {                          /* jump to a name starting with it */
            for (int n = 1; n <= nitems; n++) {
                int i = (sel + n + nitems) % nitems;
                if (lower(items[i].name[0]) == lower(k)) { sel = i; break; }
            }
        }
        if (nitems == 0) sel = -1;
        break;
    }
    if (nitems == 0) sel = -1;
    reveal();
}

int main(int argc, char **argv) {
    if (window_open_resizable(760, 480, "Files", &pic) != 0) {
        print("Files needs the desktop.\n");
        return 1;
    }
    ui_picture = &pic;
    ui_redraw = draw_all;
    load_places();
    if (argc > 1 && is_folder(argv[1])) {                  /* files /some/folder */
        put(here, argv[1]);
        if (here[0] != '/') put(here, "/");                 /* (relative: just start at the top) */
    }
    load();
    if (nitems) sel = 0;
    set_title();
    draw_all();

    struct event e;
    long last_look = uptime_ms();
    for (;;) {
        if (search_due && uptime_ms() >= search_due) {      /* typing paused: search */
            search_due = 0;
            if (search_box.len) run_search(); else stop_search();
            search_focus = 1;
            draw_all();
        }
        if (!wait_event(&e, search_due ? 50 : 1000)) {
            if (!searching && uptime_ms() - last_look >= 2000) {   /* other programs may have changed things */
                last_look = uptime_ms();
                if (load()) draw_all();
            }
            continue;
        }
        switch (e.type) {
        case EVENT_MOUSE_DOWN: press(e.x, e.y); break;
        case EVENT_MOUSE_MOVE: if (!drag(e.x, e.y)) continue; break;
        case EVENT_MOUSE_UP:   release(); break;
        case EVENT_WHEEL:      scroll += e.key * (icons ? CELL_H / 2 : ROW_H * 2); clamp_scroll(); break;
        case EVENT_KEY:        key(e.key); break;
        case EVENT_RESIZE:     window_resize(&pic, e.x, e.y); break;
        case EVENT_CLOSE:      return 0;
        default: continue;
        }
        draw_all();
    }
}
