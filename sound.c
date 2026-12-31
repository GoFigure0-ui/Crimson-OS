/* sound.c — (Edition 9 V5) sound: Intel High Definition Audio ("HD
   Audio", "Azalia"), the sound card QEMU and UTM offer, and the PC
   speaker for beeps when there's no sound card.

   How HD Audio works, in short:
   - The controller is on the PCI bus; its registers are memory-mapped.
   - Behind it, one or more codecs (the chips with the converters and the
     sockets) are spoken to with 32-bit commands ("verbs"). We put them in
     a ring in memory (the CORB) and the codec's answers come back in a
     second ring (the RIRB).
   - Inside a codec, an "audio function group" holds widgets: converters
     (DACs turn numbers into sound), mixers, selectors and pins (the
     sockets: line out, speaker, headphones). We find a path from a DAC to
     each output pin, choose the right input at each step, and unmute it.
   - The sound itself goes by DMA: the controller reads a ring buffer in
     memory (described by a "buffer descriptor list") over and over, and
     the DAC listening to that stream plays it.

   Crimson plays everything as 48 kHz, 16-bit stereo. A kernel thread
   keeps ~100 ms of the ring filled ahead of where the card is reading,
   mixing up to eight voices (programs playing sound, each converted to
   48 kHz when it hands its samples over) and the beep tone, through the
   equalizer, at the volume you set (Ed11 V1). No interrupts are needed: the thread looks at the
   card's position (LPIB) every tick. */
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "sound.h"
#include "pci.h"
#include "pmm.h"
#include "heap.h"
#include "string.h"
#include "timer.h"
#include "thread.h"
#include "console.h"
#include "io.h"
#include "fs.h"
#include "wm.h"

/* ---------- Controller registers ---------- */
#define GCAP      0x00
#define GCTL      0x08
#define STATESTS  0x0E
#define INTCTL    0x20
#define CORBLBASE 0x40
#define CORBUBASE 0x44
#define CORBWP    0x48
#define CORBRP    0x4A
#define CORBCTL   0x4C
#define CORBSIZE  0x4E
#define RIRBLBASE 0x50
#define RIRBUBASE 0x54
#define RIRBWP    0x58
#define RINTCNT   0x5A
#define RIRBCTL   0x5C
#define RIRBSTS   0x5D
#define RIRBSIZE  0x5E
#define ICOI      0x60
#define ICII      0x64
#define ICIS      0x68
/* A stream descriptor's registers, from its base */
#define SD_CTL    0x00
#define SD_STS    0x03
#define SD_LPIB   0x04
#define SD_CBL    0x08
#define SD_LVI    0x0C
#define SD_FMT    0x12
#define SD_BDPL   0x18
#define SD_BDPU   0x1C

#define RATE      48000
#define FRAME     4                       /* bytes: 16-bit left + right */
#define RING      65536                   /* the card's ring: ~340 ms */
#define NBDL      4
#define LEAD      (RATE * FRAME / 10)     /* keep 100 ms ahead */
#define STREAM_TAG 1
#define FMT_48K_16_STEREO 0x0011

static volatile uint8_t *hda;
static inline uint32_t r32(uint32_t o) { return *(volatile uint32_t *)(hda + o); }
static inline uint16_t r16(uint32_t o) { return *(volatile uint16_t *)(hda + o); }
static inline uint8_t  r8(uint32_t o)  { return *(volatile uint8_t *)(hda + o); }
static inline void w32(uint32_t o, uint32_t v) { *(volatile uint32_t *)(hda + o) = v; }
static inline void w16(uint32_t o, uint16_t v) { *(volatile uint16_t *)(hda + o) = v; }
static inline void w8(uint32_t o, uint8_t v)   { *(volatile uint8_t *)(hda + o) = v; }

/* Waits (up to ms) for (reg & mask) == want; true if it got there. */
static bool wait_for(uint32_t reg, int width, uint32_t mask, uint32_t want, uint32_t ms) {
    uint32_t until = timer_ticks() + (ms * TIMER_HZ + 999) / 1000 + 1;
    for (;;) {
        uint32_t v = width == 32 ? r32(reg) : width == 16 ? r16(reg) : r8(reg);
        if ((v & mask) == want) return true;
        if ((int32_t)(timer_ticks() - until) >= 0) return false;
        for (volatile int i = 0; i < 1000; i++) {}
    }
}

/* ---------- Commands to the codec ---------- */
static volatile uint32_t *corb;
static volatile uint32_t *rirb;           /* two words per answer */
static unsigned corb_n, rirb_n, corb_wp, rirb_rp;
static bool immediate;                    /* the CORB didn't answer: one at a time instead */

/* (Ed11 V2) Finding out what's on the card takes a moment in QEMU, but a real card that answers slowly, or
   not at all, could keep the PC waiting for minutes at the boot screen. So there's an end to it. */
static uint32_t give_up_at;
static bool gave_up;
static bool cmd(uint32_t verb, uint32_t *resp) {
    *resp = 0;
    if (gave_up || (int32_t)(timer_ticks() - give_up_at) >= 0) { gave_up = true; return false; }
    if (immediate) {
        if (!wait_for(ICIS, 16, 1, 0, 20)) return false;
        w16(ICIS, 2);                                 /* (clear "answer ready") */
        w32(ICOI, verb);
        w16(ICIS, 1);
        if (!wait_for(ICIS, 16, 3, 2, 50)) return false;
        *resp = r32(ICII);
        w16(ICIS, 2);
        return true;
    }
    corb_wp = (corb_wp + 1) % corb_n;
    corb[corb_wp] = verb;
    w16(CORBWP, (uint16_t)corb_wp);
    uint32_t until = timer_ticks() + TIMER_HZ / 10 + 1;   /* 100 ms */
    while ((r16(RIRBWP) & 0xFF) == rirb_rp) {
        if ((int32_t)(timer_ticks() - until) >= 0) return false;
        for (volatile int i = 0; i < 200; i++) {}
    }
    rirb_rp = (rirb_rp + 1) % rirb_n;
    *resp = rirb[rirb_rp * 2];
    w8(RIRBSTS, 0x05);                                /* (lets the card send more) */
    return true;
}
static uint32_t verb(int codec, int nid, uint32_t v, uint32_t payload) {
    uint32_t c = (uint32_t)codec << 28 | (uint32_t)(nid & 0xFF) << 20;
    c |= v < 0x10 ? (v << 16 | (payload & 0xFFFF)) : (v << 8 | (payload & 0xFF));
    uint32_t r;
    return cmd(c, &r) ? r : 0;
}
static uint32_t param(int codec, int nid, int p) { return verb(codec, nid, 0xF00, (uint32_t)p); }

static unsigned ring_entries(uint8_t size_reg, uint8_t *pick) {
    uint8_t caps = size_reg >> 4;
    if (caps & 4) { *pick = 2; return 256; }
    if (caps & 2) { *pick = 1; return 16; }
    *pick = 0; return 2;
}

static bool rings_start(void) {
    uint32_t page = pmm_alloc_page();
    if (!page) return false;
    memset((void *)(uintptr_t)page, 0, 4096);
    corb = (volatile uint32_t *)(uintptr_t)page;                 /* up to 1 KB */
    rirb = (volatile uint32_t *)(uintptr_t)(page + 2048);        /* up to 2 KB */

    w8(CORBCTL, 0); wait_for(CORBCTL, 8, 2, 0, 10);
    w8(RIRBCTL, 0); wait_for(RIRBCTL, 8, 2, 0, 10);
    uint8_t pick;
    corb_n = ring_entries(r8(CORBSIZE), &pick);
    w8(CORBSIZE, (uint8_t)((r8(CORBSIZE) & ~3) | pick));
    rirb_n = ring_entries(r8(RIRBSIZE), &pick);
    w8(RIRBSIZE, (uint8_t)((r8(RIRBSIZE) & ~3) | pick));
    w32(CORBLBASE, page); w32(CORBUBASE, 0);
    w32(RIRBLBASE, page + 2048); w32(RIRBUBASE, 0);
    w16(CORBRP, 0x8000);                              /* reset where it reads from */
    wait_for(CORBRP, 16, 0x8000, 0x8000, 5);          /* (some cards show it; QEMU doesn't) */
    w16(CORBRP, 0);
    wait_for(CORBRP, 16, 0x8000, 0, 5);
    w16(CORBWP, 0);
    w16(RIRBWP, 0x8000);
    w16(RINTCNT, 0xFF);
    corb_wp = 0; rirb_rp = 0;
    w8(RIRBSTS, 0x05);
    w8(CORBCTL, 2);                                   /* go */
    w8(RIRBCTL, 2);
    wait_for(CORBCTL, 8, 2, 2, 10);
    return true;
}

/* ---------- The codec's widgets ---------- */
#define MAX_W 96
enum { W_OUT = 0, W_IN = 1, W_MIXER = 2, W_SELECTOR = 3, W_PIN = 4 };
struct widget { uint8_t nid, type, nconn; uint32_t caps, pincaps, config; uint8_t conn[16]; };
static struct widget widgets[MAX_W];
static int nwidgets, afg;
static uint32_t afg_out_amp, afg_in_amp;
static char card_name[64] = "none";
static int outputs;                                    /* pins that play */
/* (Ed11 V2) Every output found, on every chip: a PC can have two (the jacks', and the graphics card's for HDMI). */
static struct out { uint8_t codec, pin, dac; bool digital, on; uint32_t vendor, config, pincaps; } outs[12];
static int nouts;

static struct widget *widget_of(int nid) {
    for (int i = 0; i < nwidgets; i++) if (widgets[i].nid == nid) return &widgets[i];
    return NULL;
}

static void read_connections(int c, struct widget *w) {
    w->nconn = 0;
    if (!(w->caps & (1u << 8))) return;
    uint32_t len = param(c, w->nid, 0x0E);
    bool lng = len & 0x80;
    len &= 0x7F;
    int prev = 0;
    for (uint32_t i = 0; i < len && w->nconn < 16; ) {
        uint32_t r = verb(c, w->nid, 0xF02, i);
        int per = lng ? 2 : 4;
        for (int k = 0; k < per && i < len && w->nconn < 16; k++, i++) {
            uint32_t e = lng ? (r >> (16 * k)) & 0xFFFF : (r >> (8 * k)) & 0xFF;
            bool range = lng ? e & 0x8000 : e & 0x80;
            int n = (int)(e & (lng ? 0x7FFF : 0x7F));
            if (range && prev)
                for (int x = prev + 1; x <= n && w->nconn < 16; x++) w->conn[w->nconn++] = (uint8_t)x;
            else w->conn[w->nconn++] = (uint8_t)n;
            prev = n;
        }
    }
}

/* A path from widget nid back to a DAC: path[0] = nid ... path[len-1] = the DAC. */
static int steps_left;                    /* (Ed11 V2) wrong answers can look like a maze with millions of ways */
static bool find_dac(int nid, int depth, uint8_t *path, int *len) {
    struct widget *w = widget_of(nid);
    if (!w || depth > 5 || --steps_left < 0) return false;
    path[depth] = (uint8_t)nid;
    if (w->type == W_OUT) { *len = depth + 1; return true; }
    if (depth > 0 && w->type != W_MIXER && w->type != W_SELECTOR) return false;
    for (int i = 0; i < w->nconn; i++)
        if (find_dac(w->conn[i], depth + 1, path, len)) return true;
    return false;
}

/* Turns an amplifier fully on at 0 dB (its "offset" step), unmuted. */
static void amp_on(int c, struct widget *w, bool output, int index) {
    uint32_t caps = output ? param(c, w->nid, 0x12) : param(c, w->nid, 0x0D);
    if (!(w->caps & (1u << 3))) caps = output ? afg_out_amp : afg_in_amp;   /* (the group's, if not its own) */
    uint32_t gain = caps & 0x7F;
    uint32_t steps = (caps >> 8) & 0x7F;
    if (gain > steps) gain = steps;
    uint32_t payload = (output ? 0x8000u : 0x4000u) | 0x3000u | (uint32_t)(index & 0xF) << 8 | gain;
    verb(c, w->nid, 0x3, payload);
}

/* Reads one chip, and opens the way from its DACs to all its outputs. */
static void setup_codec(int c) {
    uint32_t vendor = param(c, 0, 0x00);
    if (!vendor) return;
    uint32_t sub = param(c, 0, 0x04);
    int start = (int)((sub >> 16) & 0xFF), count = (int)(sub & 0xFF);
    afg = 0;
    for (int n = start; n < start + count; n++)
        if ((param(c, n, 0x05) & 0xFF) == 1) { afg = n; break; }
    if (!afg) return;
    verb(c, afg, 0x705, 0);                           /* the group: fully on (D0) */
    timer_sleep_ms(20);                               /* (Ed11 V2: a real one needs a moment to wake up) */
    afg_out_amp = param(c, afg, 0x12);
    afg_in_amp = param(c, afg, 0x0D);
    sub = param(c, afg, 0x04);
    start = (int)((sub >> 16) & 0xFF); count = (int)(sub & 0xFF);
    nwidgets = 0;
    for (int n = start; n < start + count && nwidgets < MAX_W; n++) {
        struct widget *w = &widgets[nwidgets++];
        memset(w, 0, sizeof *w);
        w->nid = (uint8_t)n;
        w->caps = param(c, n, 0x09);
        w->type = (uint8_t)((w->caps >> 20) & 0xF);
        if (w->type == W_PIN) {
            w->pincaps = param(c, n, 0x0C);
            w->config = verb(c, n, 0xF1C, 0);
        }
        read_connections(c, w);
        if (w->caps & (1u << 10)) verb(c, n, 0x705, 0);   /* (each part that can sleep: awake) */
    }
    timer_sleep_ms(20);

    for (int i = 0; i < nwidgets && nouts < (int)(sizeof outs / sizeof outs[0]); i++) {
        struct widget *pin = &widgets[i];
        if (pin->type != W_PIN || !(pin->pincaps & (1u << 4))) continue;
        uint8_t path[8];
        int len = 0;
        steps_left = 5000;
        if (!find_dac(pin->nid, 0, path, &len)) continue;
        for (int k = 0; k < len; k++) {
            struct widget *w = widget_of(path[k]);
            if (k + 1 < len && w->nconn > 1 && w->type != W_MIXER)   /* this step's input: the next one */
                for (int j2 = 0; j2 < w->nconn; j2++) if (w->conn[j2] == path[k + 1]) { verb(c, w->nid, 0x701, (uint32_t)j2); break; }
            if (w->caps & (1u << 2)) amp_on(c, w, true, 0);
            if (w->type == W_MIXER && (w->caps & (1u << 1)) && k + 1 < len)
                for (int j2 = 0; j2 < w->nconn; j2++) if (w->conn[j2] == path[k + 1]) amp_on(c, w, false, j2);
        }
        if (pin->pincaps & (1u << 16)) verb(c, pin->nid, 0x70C, 2);                      /* external amplifier on */
        struct widget *dac = widget_of(path[len - 1]);
        verb(c, dac->nid, 0x706, STREAM_TAG << 4);                                       /* listen to our stream */
        verb(c, dac->nid, 0x2, FMT_48K_16_STEREO);
        bool digital = (pin->caps | dac->caps) & (1u << 9);
        if (digital) verb(c, dac->nid, 0x70D, 1);
        outs[nouts++] = (struct out){ (uint8_t)c, pin->nid, dac->nid, digital, false, vendor, pin->config, pin->pincaps };
    }
}

/* Switches on the outputs that play (only = -1), or just one of them: its pin, and the DAC behind it
   gets our stream. The rest are off. */
static void switch_outputs(int only) {
    for (int i = 0; i < nouts; i++) {
        const struct out *o = &outs[i];
        bool on = only < 0 ? o->on : i == only, dac = false;
        for (int k = 0; k < nouts; k++)                       /* (several outputs can share a DAC) */
            if (outs[k].codec == o->codec && outs[k].dac == o->dac && (only < 0 ? outs[k].on : k == only)) dac = true;
        verb(o->codec, o->pin, 0x707, !on ? 0 : 0x40 | (((o->config >> 20) & 0xF) == 2 || (o->pincaps & 8) ? 0x80 : 0));   /* out (+ headphone drive, if it has that) */
        verb(o->codec, o->dac, 0x706, dac ? STREAM_TAG << 4 : 0);
    }
}

/* Which of them play: the jacks and speakers that are really there; if there are none, any that
   aren't digital; and only then HDMI and the like. */
static bool good_out(const struct out *o, int pass) {
    uint32_t connect = o->config >> 30, device = (o->config >> 20) & 0xF;
    return pass == 2 || (!o->digital && (pass == 1 || (connect != 1 && device <= 2)));
}
static void choose_outputs(void) {
    outputs = 0;
    for (int pass = 0; pass < 3 && !outputs; pass++)
        for (int i = 0; i < nouts; i++) if (good_out(&outs[i], pass)) { outs[i].on = true; outputs++; }
    const struct out *first = NULL;
    switch_outputs(-1);
    for (int i = 0; i < nouts; i++) if (outs[i].on && !first) first = &outs[i];
    if (!first) return;
    static const char hex[] = "0123456789abcdef";
    const char *head = "Intel HD Audio, codec ";
    size_t k = 0;
    for (; head[k]; k++) card_name[k] = head[k];
    for (int sh = 28; sh >= 0; sh -= 4) { card_name[k++] = hex[(first->vendor >> sh) & 15]; if (sh == 16) card_name[k++] = ':'; }
    card_name[k] = '\0';
}

/* ---------- The stream ---------- */
struct bdl_entry { uint64_t addr; uint32_t len, ioc; };
static uint8_t *ring;                     /* what the card plays, over and over */
static uint32_t sd;                       /* our stream descriptor's registers */
static uint32_t wp;                       /* where we've filled up to (bytes in the ring) */
static bool ready;

static bool stream_start(void) {
    uint16_t gcap = r16(GCAP);
    int iss = (gcap >> 8) & 0xF, oss = (gcap >> 12) & 0xF;
    if (!oss) return false;
    sd = 0x80 + 0x20 * (uint32_t)iss;                 /* the first output stream */
    uint32_t pages = RING / 4096;
    uint32_t buf = pmm_alloc_pages(pages), bdlp = pmm_alloc_page();
    if (!buf || !bdlp) return false;
    ring = (uint8_t *)(uintptr_t)buf;
    memset(ring, 0, RING);
    struct bdl_entry *bdl = (struct bdl_entry *)(uintptr_t)bdlp;
    memset(bdl, 0, 4096);
    for (int i = 0; i < NBDL; i++) { bdl[i].addr = buf + (uint64_t)i * (RING / NBDL); bdl[i].len = RING / NBDL; }

    w8(sd + SD_CTL, (uint8_t)(r8(sd + SD_CTL) & ~2));    /* stopped, then reset */
    wait_for(sd + SD_CTL, 8, 2, 0, 10);
    w8(sd + SD_CTL, (uint8_t)(r8(sd + SD_CTL) | 1));
    wait_for(sd + SD_CTL, 8, 1, 1, 10);
    w8(sd + SD_CTL, (uint8_t)(r8(sd + SD_CTL) & ~1));
    wait_for(sd + SD_CTL, 8, 1, 0, 10);
    w8(sd + SD_STS, 0x1C);
    w32(sd + SD_BDPL, bdlp); w32(sd + SD_BDPU, 0);
    w32(sd + SD_CBL, RING);
    w16(sd + SD_LVI, NBDL - 1);
    w16(sd + SD_FMT, FMT_48K_16_STEREO);
    w8(sd + SD_CTL + 2, (uint8_t)(STREAM_TAG << 4));      /* stream number (bits 23:20) */
    wp = LEAD;
    w8(sd + SD_CTL, (uint8_t)(r8(sd + SD_CTL) | 2));      /* run */
    return true;
}

/* ---------- Voices and the mixer ---------- */
/* (Ed11 V1) Who may touch what: only the sound thread frees a voice. Whoever else uses one looks it up again
   after every wait, with interrupts off (there's one processor), since its program may have closed it, or
   ended, meanwhile. It used to be written to after it was freed. */
#define VOICES 8
#define VRING  RATE                       /* each voice holds up to a second, at 48 kHz */
struct voice {
    volatile bool used, closing;
    volatile bool drop;                   /* (Ed11 V1) forget what's waiting, up to drop_to (the sound thread does it) */
    volatile uint32_t drop_to;
    volatile bool paused;
    int owner;
    int rate, channels, bits;
    uint32_t step, phase;                 /* converting to 48 kHz: 16.16 */
    int16_t prev_l, prev_r;
    bool have_prev;
    int16_t *frames;                      /* VRING stereo frames */
    volatile uint32_t head, tail;         /* head: written up to; tail: played up to */
};
static struct voice voices[VOICES];
static volatile uint32_t tone_freq, tone_left, tone_total, tone_phase;   /* the beep */
static volatile int tone_sides = 3;       /* 1 left, 2 right */
static volatile bool testing;             /* (`sound test`) whatever you set the volume, left and right to */
static volatile uint64_t played_frames;

/* (Ed11 V1) What you set: how loud, left and right, and the equalizer (dB, -12 to 12). */
static volatile int volume = 70, left = 100, right = 100, linked = 0;    /* 0-100 */
static volatile int band[SOUND_BANDS];
/* What's playing, and what its buttons asked for (see sound_player_report). */
static struct { int owner, playing, want; long at_ms, long_ms; char title[SOUND_TITLE]; } player;
static int bumped[8];                     /* players that have to pause, because another one started */
static void bump(int owner) { for (int i = 0; i < 8; i++) if (!bumped[i]) { bumped[i] = owner; return; } }
static bool was_bumped(int owner) {       /* (only once) */
    bool was = false;
    for (int i = 0; i < 8; i++) if (bumped[i] == owner) { bumped[i] = 0; was = true; }
    return was;
}

static const int16_t sine[64] = {
    0, 3212, 6393, 9512, 12539, 15446, 18204, 20787, 23170, 25329, 27245, 28898, 30273, 31356, 32137, 32609,
    32767, 32609, 32137, 31356, 30273, 28898, 27245, 25329, 23170, 20787, 18204, 15446, 12539, 9512, 6393, 3212,
    0, -3212, -6393, -9512, -12539, -15446, -18204, -20787, -23170, -25329, -27245, -28898, -30273, -31356, -32137, -32609,
    -32767, -32609, -32137, -31356, -30273, -28898, -27245, -25329, -23170, -20787, -18204, -15446, -12539, -9512, -6393, -3212,
};

/* (Ed11 V1) The equalizer: a filter for each band and side, one after the other. Whole numbers with 8 bits
   more than the samples; what's rounded off is carried on, so the deep bands stay clean. */
#include "apps/build/eq_table.h"
struct filter { int32_t x1, x2, y1, y2, rest; };
static struct filter eq[SOUND_BANDS][2], meter[SOUND_BANDS];
static int now_step[SOUND_BANDS];         /* where each band is now: it goes to what you set a dB at a time, so it doesn't click */
static inline int32_t filter(const int32_t *c, struct filter *f, int32_t x) {
    int64_t a = (int64_t)c[0] * x + (int64_t)c[1] * f->x1 + (int64_t)c[2] * f->x2 - (int64_t)c[3] * f->y1 - (int64_t)c[4] * f->y2 + f->rest;
    int64_t y = a >> 28;
    f->rest = (int32_t)(a & ((1 << 28) - 1));
    if (y > (1 << 30)) y = 1 << 30;
    if (y < -(1 << 30)) y = -(1 << 30);
    f->x2 = f->x1; f->x1 = x;
    f->y2 = f->y1; f->y1 = (int32_t)y;
    return (int32_t)y;
}

/* How loud each band is, for the Sound app: measured before the volume, and only while someone looks. The
   levels handed out are those of 100 ms ago, when what's mixed now is heard. */
#define LATE 16
static int32_t peak[SOUND_BANDS], late[LATE][SOUND_BANDS];
static volatile unsigned late_at;
static volatile uint32_t looked_at;
static volatile bool looking;

static int32_t gain_l, gain_r;            /* where the gains are now, 65536 = 1 */
static int32_t limit = 65536;             /* the limiter: turned down at once when it would be too loud, back slowly */
static int32_t gain_for(int side) { return (int32_t)((int64_t)volume * volume * side * side * 65536 / 100000000); }   /* (squared: it feels even this way) */

static void mix(int16_t *out, uint32_t frames) {
    if (!frames) return;
    for (int v = 0; v < VOICES; v++) {
        uint64_t f = irq_save();
        if (voices[v].used && voices[v].drop) { voices[v].tail = voices[v].drop_to; voices[v].drop = false; }
        irq_restore(f);
    }
    bool any = false;
    for (int b = 0; b < SOUND_BANDS; b++) {
        if (now_step[b] == band[b]) { any |= now_step[b] != 0; continue; }
        if (!now_step[b]) memset(eq[b], 0, sizeof eq[b]);
        now_step[b] += band[b] > now_step[b] ? 1 : -1;
        any |= now_step[b] != 0;
    }
    if (looking && timer_ticks() - looked_at > TIMER_HZ) { looking = false; memset(meter, 0, sizeof meter); memset(peak, 0, sizeof peak); memset(late, 0, sizeof late); }
    int32_t to_l = testing ? 32000 : gain_for(left), to_r = testing ? 32000 : gain_for(right), from_l = gain_l, from_r = gain_r;
    bool glide = to_l != from_l || to_r != from_r;             /* (a new volume comes in over this piece, not at once: no click) */
    int32_t high[SOUND_BANDS] = { 0 };
    for (uint32_t f = 0; f < frames; f++) {
        int32_t l = 0, r = 0;
        for (int v = 0; v < VOICES; v++) {
            struct voice *x = &voices[v];
            if (!x->used || x->paused || x->tail == x->head) continue;
            uint32_t t = x->tail % VRING;
            l += x->frames[2 * t]; r += x->frames[2 * t + 1];
            x->tail = x->tail + 1;
        }
        if (tone_left) {
            /* A sine at tone_freq, 1/3 volume, faded in and out over 5 ms. */
            uint32_t done = tone_total - tone_left, fade = RATE / 200;
            int32_t s = sine[(tone_phase >> 26) & 63] / 3;
            if (done < fade) s = s * (int32_t)done / (int32_t)fade;
            if (tone_left < fade) s = s * (int32_t)tone_left / (int32_t)fade;
            tone_phase += (uint32_t)((uint64_t)tone_freq * 0x100000000ull / RATE);
            tone_left--;
            if (tone_sides & 1) l += s;
            if (tone_sides & 2) r += s;
        }
        if (any) {
            l *= 256; r *= 256;
            for (int b = 0; b < SOUND_BANDS; b++) {
                if (!now_step[b]) continue;
                const int32_t *c = eq_peak[b][now_step[b] + 12];
                l = filter(c, &eq[b][0], l);
                r = filter(c, &eq[b][1], r);
            }
            l = (l + 128) >> 8; r = (r + 128) >> 8;
        }
        if (looking) {
            int32_t m = (l + r) * 128;
            for (int b = 0; b < SOUND_BANDS; b++) {
                int32_t y = filter(eq_band[b], &meter[b], m);
                if (y < 0) y = -y;
                if (y > high[b]) high[b] = y;
            }
        }
        if (glide) {
            gain_l = from_l + (int32_t)((int64_t)(to_l - from_l) * (f + 1) / frames);
            gain_r = from_r + (int32_t)((int64_t)(to_r - from_r) * (f + 1) / frames);
        }
        l = (int32_t)(((int64_t)l * gain_l) >> 16);
        r = (int32_t)(((int64_t)r * gain_r) >> 16);
        int32_t top = l < 0 ? -l : l, tr = r < 0 ? -r : r;
        if (tr > top) top = tr;
        if (((int64_t)top * limit) >> 16 > 32767) limit = (int32_t)((int64_t)32767 * 65536 / top);
        if (limit < 65536) {
            l = (int32_t)(((int64_t)l * limit) >> 16);
            r = (int32_t)(((int64_t)r * limit) >> 16);
            limit += (65536 - limit) / 8192 + 1;              /* (back to full in half a second or so) */
        }
        out[2 * f] = (int16_t)(l > 32767 ? 32767 : l < -32768 ? -32768 : l);
        out[2 * f + 1] = (int16_t)(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
    }
    if (looking) {
        unsigned at = (late_at + 1) % LATE;
        for (int b = 0; b < SOUND_BANDS; b++) {
            peak[b] = high[b] >> 8 > peak[b] - peak[b] / 8 ? high[b] >> 8 : peak[b] - peak[b] / 8;
            late[at][b] = peak[b];
        }
        late_at = at;
    }
    played_frames += frames;
    for (int v = 0; v < VOICES; v++) {                       /* a closed voice that has finished: free */
        uint64_t f = irq_save();
        int16_t *old = NULL;
        if (voices[v].used && voices[v].closing && (voices[v].drop || voices[v].tail == voices[v].head)) {
            old = voices[v].frames;
            voices[v].frames = NULL;
            voices[v].used = false;
        }
        irq_restore(f);
        if (old) kfree(old);
    }
}

/* (Ed11 V2) Out of the processor's cache, for a card that doesn't look there. */
static void to_memory(const void *p, uint32_t n) {
    for (uintptr_t a = (uintptr_t)p & ~(uintptr_t)63; a < (uintptr_t)p + n; a += 64) __asm__ volatile ("clflush (%0)" :: "r"(a) : "memory");
    __asm__ volatile ("mfence" ::: "memory");
}
static void fill(void) {
    uint32_t lpib = r32(sd + SD_LPIB) % RING & ~(uint32_t)(FRAME - 1);
    uint32_t ahead = (wp + RING - lpib) % RING;
    if (ahead > 2 * LEAD) { wp = (lpib + FRAME * 64) % RING; ahead = FRAME * 64; }   /* (fell behind: start again just ahead) */
    if (ahead >= LEAD) return;
    uint32_t n = (LEAD - ahead) & ~(uint32_t)(FRAME - 1);
    while (n) {
        uint32_t room = RING - wp, k = n < room ? n : room;
        mix((int16_t *)(ring + wp), k / FRAME);
        to_memory(ring + wp, k);
        wp = (wp + k) % RING;
        n -= k;
    }
}

static void sound_thread(void *arg) {
    (void)arg;
    thread_protect();
    for (;;) {
        fill();
        thread_sleep_ticks(1);
    }
}

/* ---------- The PC speaker (beeps only, when there's no sound card) ---------- */
static void speaker(uint32_t freq, uint32_t ms) {
    if (freq < 20 || freq > 20000) { thread_sleep_ticks((ms * TIMER_HZ + 999) / 1000); return; }
    uint32_t div = 1193182 / freq;
    outb(0x43, 0xB6);
    outb(0x42, (uint8_t)div);
    outb(0x42, (uint8_t)(div >> 8));
    outb(0x61, inb(0x61) | 3);
    thread_sleep_ticks((ms * TIMER_HZ + 999) / 1000);
    outb(0x61, inb(0x61) & (uint8_t)~3);
}

/* ---------- Starting up ---------- */
bool sound_init(void) {
    const struct pci_device *d = pci_find_class(0x04, 0x03, 0xFF);
    if (!d || pci_bar_is_io(d->bar[0]) || !pci_bar_address(d->bar[0])) return false;
    if ((d->bar[0] & 6) == 4 && d->bar[1]) return false;      /* (64-bit, above 4 GB: not mapped) */
    uint32_t cmdreg = pci_config_read32(d->bus, d->slot, d->func, 0x04);
    pci_config_write32(d->bus, d->slot, d->func, 0x04, (cmdreg & 0xFFFF) | 0x406);   /* memory + bus master, no interrupts */
    hda = (volatile uint8_t *)(uintptr_t)pci_bar_address(d->bar[0]);

    give_up_at = timer_ticks() + 5 * TIMER_HZ;
    if (d->vendor_id == 0x8086) {                             /* (Ed11 V2) it reads memory as the processor left it, not an older copy */
        uint32_t v = pci_config_read32(d->bus, d->slot, d->func, 0x44);
        pci_config_write32(d->bus, d->slot, d->func, 0x44, v & ~7u);                  /* TCSEL: ordinary traffic */
        v = pci_config_read32(d->bus, d->slot, d->func, 0x78);
        pci_config_write32(d->bus, d->slot, d->func, 0x78, (v & 0xFFFFu) & ~(1u << 11));   /* no "no snoop" */
    }
    w32(INTCTL, 0);                                           /* no interrupts: the thread looks */
    w8(CORBCTL, 0); w8(RIRBCTL, 0);
    w32(GCTL, r32(GCTL) & ~1u);                                /* reset... */
    if (!wait_for(GCTL, 32, 1, 0, 100)) return false;
    timer_sleep_ms(1);
    w32(GCTL, r32(GCTL) | 1u);                                 /* ...and out of reset */
    if (!wait_for(GCTL, 32, 1, 1, 100)) return false;
    timer_sleep_ms(2);                                         /* (codecs announce themselves) */
    uint16_t codecs = r16(STATESTS);
    w16(STATESTS, codecs);
    if (!codecs) return false;
    if (!rings_start()) return false;
    uint32_t probe;
    if (!cmd(0x000F0000, &probe)) {                            /* the CORB didn't answer: one at a time */
        w8(CORBCTL, 0); w8(RIRBCTL, 0);
        immediate = true;
    }
    for (int c = 0; c < 15; c++)
        if (codecs & (1u << c)) setup_codec(c);
    if (!gave_up) choose_outputs();
    if (gave_up) {
        w8(CORBCTL, 0); w8(RIRBCTL, 0);
        nouts = outputs = 0;
        kprint("The sound card doesn't answer properly: going on without it.\n");
        return false;
    }
    if (!outputs) return false;
    if (!stream_start()) return false;
    ready = true;
    thread_create("sound", sound_thread, NULL);
    return true;
}

/* ---------- What programs and the shell use ---------- */
bool sound_ready(void) { return ready; }
const char *sound_card(void) { return ready ? card_name : "none"; }
int  sound_outputs(void) { return outputs; }

/* ---------- `sound outputs`, `sound test` (Ed11 V2) ----------
   For a real PC where nothing is heard: what the card says it has, and a tone on each output by itself. */
static struct mutex codec_lock = MUTEX_INIT;
static void ask_again(void) { give_up_at = timer_ticks() + 3 * TIMER_HZ; gave_up = false; }
static void print_hex(uint32_t v, int digits) { while (digits--) kputc("0123456789abcdef"[(v >> (4 * digits)) & 15]); }
static void print_out(int i) {
    static const char *const colour[16] = { "", "black ", "grey ", "blue ", "green ", "red ", "orange ", "yellow ", "purple ", "pink ", "", "", "", "", "white ", "" };
    static const char *const device[16] = { "line out", "speaker", "headphones", "CD", "S/PDIF", "HDMI or other digital", "modem", "modem", "line in",
                                            "aux", "microphone", "telephone", "S/PDIF in", "digital in", "?", "other" };
    static const char *const there[4] = { "jack", "not connected", "built in", "jack and built in" };
    const struct out *o = &outs[i];
    uint32_t c = o->config, place = (c >> 24) & 0xF;
    kprint("  "); kprint_dec((uint32_t)i + 1); kprint(o->on ? ". [plays] " : ". [quiet] ");
    kprint(colour[(c >> 12) & 15]); kprint(there[c >> 30]);
    kprint(place == 1 ? " at the back, " : place == 2 ? " at the front, " : ", ");
    kprint(device[(c >> 20) & 15]);
    if (o->pincaps & 4) {                                      /* it can tell whether something is plugged in */
        if (o->pincaps & 2) { verb(o->codec, o->pin, 0x709, 0); timer_sleep_ms(20); }
        if (verb(o->codec, o->pin, 0xF09, 0) >> 31) kprint(", plugged in");   /* (a real jack with a headset in it said no: so "empty" isn't said) */
    }
    kprint("  (chip "); kprint_dec(o->codec); kputc(' '); print_hex(o->vendor >> 16, 4); kputc(':'); print_hex(o->vendor & 0xFFFF, 4);
    kprint(", pin "); print_hex(o->pin, 2); kprint(", dac "); print_hex(o->dac, 2); kprint(", "); print_hex(c, 8); kprint(")\n");
}
void sound_show_outputs(void) {
    mutex_lock(&codec_lock);
    ask_again();
    for (int i = 0; i < nouts; i++) print_out(i);
    mutex_unlock(&codec_lock);
}
void sound_test_outputs(void) {
    mutex_lock(&codec_lock);
    testing = true;
    tone_sides = 1;                            /* (a phone's headset in a PC's jack: the same on both sides can cancel out) */
    for (int i = 0; i < nouts; i++) {
        ask_again();
        switch_outputs(i);
        print_out(i);
        for (int b = 0; b <= i; b++) { sound_beep(523, 180); thread_sleep_ticks(TIMER_HZ / 8); }   /* as many beeps as its number */
        thread_sleep_ticks(TIMER_HZ / 2);
    }
    tone_sides = 3;
    testing = false;
    ask_again();
    switch_outputs(-1);
    mutex_unlock(&codec_lock);
}
bool sound_use_output(int n) {
    if (n < 1 || n > nouts) return false;
    mutex_lock(&codec_lock);
    ask_again();
    for (int k = 0; k < nouts; k++) outs[k].on = k == n - 1;
    switch_outputs(-1);
    outputs = 1;
    mutex_unlock(&codec_lock);
    return true;
}
int  sound_volume(void) { return volume; }
static int within(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
void sound_set_volume(int v) { volume = within(v, 0, 100); }

int sound_open(int rate, int channels, int bits, int owner) {
    if (!ready) return SOUND_ERR_NO_CARD;
    if (rate < 4000 || rate > 192000 || (channels != 1 && channels != 2) || (bits != 8 && bits != 16)) return SOUND_ERR_FORMAT;
    int16_t *fr = kmalloc((size_t)VRING * FRAME);
    if (!fr) return SOUND_ERR_BUSY;
    int got = SOUND_ERR_BUSY, mine = 0;
    uint64_t f = irq_save();
    for (int v = 0; v < VOICES; v++) if (voices[v].used && voices[v].owner == owner) mine++;
    for (int v = 0; v < VOICES && mine < 2 && got < 0; v++) {
        struct voice *x = &voices[v];
        if (x->used) continue;
        x->frames = fr;
        x->owner = owner; x->rate = rate; x->channels = channels; x->bits = bits;
        x->step = (uint32_t)((uint64_t)rate * 65536 / RATE);
        x->phase = 0; x->have_prev = false;
        x->head = x->tail = 0;
        x->closing = x->drop = x->paused = false;
        x->used = true;
        got = v;
    }
    irq_restore(f);
    if (got < 0) kfree(fr);
    return got;
}

static struct voice *voice_of(int v, int owner) {
    if (v < 0 || v >= VOICES || !voices[v].used || voices[v].closing || voices[v].owner != owner) return NULL;
    return &voices[v];
}

/* Takes samples in the voice's own format; converts them to 48 kHz
   stereo. Returns the bytes taken: all of them, unless the voice stays
   full for wait_ms. */
long sound_write(int v, const void *data, size_t len, int owner, uint32_t wait_ms) {
    struct voice *x = voice_of(v, owner);
    if (!x) return SOUND_ERR_BAD;
    const uint8_t *s = data;
    size_t taken = 0;
    uint32_t until = timer_ticks() + (wait_ms * TIMER_HZ + 999) / 1000;
    for (;;) {
        uint8_t in[256];                                       /* (the program's memory is read before interrupts go off) */
        size_t n = len - taken < sizeof in ? len - taken : sizeof in, used = 0;
        memcpy(in, s + taken, n);
        bool full = false;
        uint64_t f = irq_save();
        x = voice_of(v, owner);
        if (!x) { irq_restore(f); return (long)taken; }         /* (closed meanwhile, by another of its threads) */
        size_t in_frame = (size_t)(x->channels * x->bits / 8);
        /* Room for what one input frame can make (at most 65536/step + 1 frames). */
        uint32_t need = (65536 / (x->step ? x->step : 1)) + 2;
        while (used + in_frame <= n) {
            if (VRING - (x->head - x->tail) < need) { full = true; break; }
            const uint8_t *c = in + used;
            int16_t l, r;
            if (x->bits == 16) {
                l = (int16_t)(c[0] | c[1] << 8);
                r = x->channels == 2 ? (int16_t)(c[2] | c[3] << 8) : l;
            } else {
                l = (int16_t)((c[0] - 128) << 8);
                r = x->channels == 2 ? (int16_t)((c[1] - 128) << 8) : l;
            }
            used += in_frame;
            if (!x->have_prev) { x->prev_l = l; x->prev_r = r; x->have_prev = true; continue; }
            while (x->phase < 65536) {                         /* between the last frame and this one */
                int32_t ol = x->prev_l + (int32_t)(((int64_t)(l - x->prev_l) * x->phase) >> 16);
                int32_t orr = x->prev_r + (int32_t)(((int64_t)(r - x->prev_r) * x->phase) >> 16);
                uint32_t h = x->head % VRING;
                x->frames[2 * h] = (int16_t)ol; x->frames[2 * h + 1] = (int16_t)orr;
                x->head = x->head + 1;
                x->phase += x->step;
            }
            x->phase -= 65536;
            x->prev_l = l; x->prev_r = r;
        }
        irq_restore(f);
        taken += used;
        if (full) {
            if ((int32_t)(timer_ticks() - until) >= 0) break;
            thread_sleep_ticks(1);
        } else if (!used) break;                               /* (all of it, but for a part of a frame) */
    }
    return (long)taken;
}

/* 0 = close now; 1 = wait until it has all played, then close; 2 = how
   many ms are waiting to be played; (Ed11 V1) 3 = pause, 4 = go on,
   5 = forget what's waiting. */
long sound_control(int v, int op, int owner) {
    struct voice *x = voice_of(v, owner);
    if (!x) return SOUND_ERR_BAD;
    if (op == 2) return (long)((x->head - x->tail) * 1000 / RATE) + LEAD * 1000 / (RATE * FRAME);
    if (op < 0 || op > 5) return SOUND_ERR_BAD;
    if (op != 0) {
        uint64_t f = irq_save();
        x = voice_of(v, owner);
        if (x && op == 5) { x->drop_to = x->head; x->drop = true; }
        else if (x) x->paused = op == 3;                         /* (4, and 1: it goes on) */
        irq_restore(f);
        if (!x) return SOUND_ERR_BAD;
        if (op != 1) return 0;
    }
    if (op == 1) {
        uint32_t until = timer_ticks() + 3 * TIMER_HZ;           /* (a second's worth at most, plus the card's) */
        while ((x = voice_of(v, owner)) && x->tail != x->head && (int32_t)(timer_ticks() - until) < 0) thread_sleep_ticks(1);
        thread_sleep_ticks((LEAD * TIMER_HZ) / (RATE * FRAME) + 1);   /* what's already in the card's ring */
    }
    uint64_t f = irq_save();
    x = voice_of(v, owner);
    if (x) { if (op == 0) { x->drop_to = x->head; x->drop = true; } x->closing = true; }
    irq_restore(f);
    return 0;
}

/* ---------- What you set, and what it looks like (Ed11 V1) ---------- */
void sound_get(struct sound_state *s) {
    memset(s, 0, sizeof *s);
    s->card = ready;
    s->volume = volume; s->left = left; s->right = right; s->linked = linked;
    looked_at = timer_ticks();
    looking = ready;
    unsigned at = (late_at + LATE - LEAD * TIMER_HZ / (RATE * FRAME)) % LATE;
    for (int b = 0; b < SOUND_BANDS; b++) { s->band[b] = band[b]; s->level[b] = late[at][b]; }
    uint64_t f = irq_save();
    s->playing = player.playing; s->at_ms = player.at_ms; s->long_ms = player.long_ms;
    memcpy(s->title, player.title, sizeof s->title);
    irq_restore(f);
}
bool sound_set(int what, int value) {
    if (what == SOUND_VOLUME) volume = within(value, 0, 100);
    else if (what == SOUND_LEFT) left = within(value, 0, 100);
    else if (what == SOUND_RIGHT) right = within(value, 0, 100);
    else if (what == SOUND_LINKED) linked = value != 0;
    else if (what >= SOUND_BAND && what < SOUND_BAND + SOUND_BANDS) band[what - SOUND_BAND] = within(value, -12, 12);
    else return false;
    return true;
}

/* Kept in /system/sound, a line each: "volume 70". Programs can't touch it, and whatever it says is brought
   within bounds. */
#define SOUND_FILE "/system/sound"
static const char *const setting[] = { "volume", "left", "right", "linked", "band1", "band2", "band3", "band4", "band5", "band6", "band7" };
#define SETTINGS (int)(sizeof setting / sizeof setting[0])
static int get_setting(int i) { return i == 0 ? volume : i == 1 ? left : i == 2 ? right : i == 3 ? linked : band[i - SOUND_BAND]; }
void sound_save(void) {
    char t[256], had[256];
    size_t n = 0, got = 0;
    for (int i = 0; i < SETTINGS; i++) {
        for (const char *c = setting[i]; *c; c++) t[n++] = *c;
        int v = get_setting(i);
        t[n++] = ' ';
        if (v < 0) { t[n++] = '-'; v = -v; }
        if (v >= 100) t[n++] = (char)('0' + v / 100);
        if (v >= 10) t[n++] = (char)('0' + v / 10 % 10);
        t[n++] = (char)('0' + v % 10);
        t[n++] = '\n';
    }
    if (fs_read(SOUND_FILE, 0, had, sizeof had, &got) == FS_OK && got == n && !memcmp(had, t, n)) return;
    if (fs_write(SOUND_FILE, t, n) == FS_OK) fs_sync();
}
void sound_load(void) {
    char t[257];
    size_t got = 0;
    if (fs_read(SOUND_FILE, 0, t, sizeof t - 1, &got) != FS_OK) return;
    t[got] = '\0';
    for (const char *p = t; *p; ) {
        const char *w = p;
        while (*p && *p != ' ' && *p != '\n') p++;
        size_t wl = (size_t)(p - w);
        int v = 0;
        bool neg = false, digit = false;
        if (*p == ' ') {
            p++;
            if (*p == '-') { neg = true; p++; }
            for (; *p >= '0' && *p <= '9'; p++) { digit = true; if (v < 1000) v = v * 10 + (*p - '0'); }
        }
        for (int i = 0; digit && i < SETTINGS; i++)
            if (strlen(setting[i]) == wl && !memcmp(setting[i], w, wl)) sound_set(i, neg ? -v : v);
        while (*p && *p != '\n') p++;
        if (*p) p++;
    }
}

/* ---------- What's playing (Ed11 V1) ----------
   A program that plays music says so: its title, whether it's playing, where it is. The Sound app and the
   taskbar show that, and their buttons leave a request here that the program takes with its next report. */
static void changed(void) { wm_player_changed(); }
int sound_player_report(int owner, const char *title, int playing, long at_ms, long long_ms) {
    uint64_t f = irq_save();
    bool new_one = player.owner != owner, other = false;
    if (!playing && !new_one) {                                /* it has stopped */
        memset(&player, 0, sizeof player);
        irq_restore(f);
        changed();
        return 0;
    }
    if (new_one) {
        bool pause = was_bumped(owner);                        /* (before anything else, or it would take over again) */
        if (pause || !playing || (playing == PLAYER_PAUSED && player.owner)) {   /* (one that's paused doesn't take over) */
            irq_restore(f);
            return pause && playing == PLAYER_PLAYING ? PLAYER_PAUSE : 0;
        }
        if (player.owner && player.playing == PLAYER_PLAYING) bump(player.owner);   /* one at a time: the other pauses */
        player.want = 0;
        player.owner = owner;
    }
    other = new_one || player.playing != playing;
    player.playing = playing; player.at_ms = at_ms; player.long_ms = long_ms;
    size_t n = 0;
    for (; title[n] && n < sizeof player.title - 1; n++) {
        char c = title[n] >= ' ' && title[n] <= '~' ? title[n] : '?';
        if (player.title[n] != c) player.title[n] = c;
    }
    player.title[n] = '\0';
    int want = player.want;
    player.want = 0;
    irq_restore(f);
    if (other) changed();
    return want;
}
bool sound_player_ask(int want) {
    if (want < PLAYER_TOGGLE || want > PLAYER_BACK) return false;
    uint64_t f = irq_save();
    bool there = player.owner != 0;
    if (there) player.want = want;
    irq_restore(f);
    return there;
}
int sound_player_state(void) { return player.owner ? player.playing : 0; }

void sound_release_owner(int owner) {
    uint64_t f = irq_save();
    for (int v = 0; v < VOICES; v++)
        if (voices[v].used && voices[v].owner == owner) { voices[v].drop_to = voices[v].head; voices[v].drop = true; voices[v].closing = true; }
    bool was = player.owner == owner;
    if (was) memset(&player, 0, sizeof player);
    was_bumped(owner);
    irq_restore(f);
    if (was) changed();
}

/* A tone of freq Hz for ms milliseconds; returns when it has finished. */
void sound_beep(uint32_t freq, uint32_t ms) {
    if (ms > 10000) ms = 10000;
    if (!ready) { speaker(freq, ms); return; }
    if (freq < 20 || freq > 20000) { thread_sleep_ticks((ms * TIMER_HZ + 999) / 1000); return; }
    tone_left = 0;
    tone_phase = 0;
    tone_freq = freq;
    tone_total = RATE * ms / 1000;
    tone_left = tone_total;
    thread_sleep_ticks((ms * TIMER_HZ + 999) / 1000 + (LEAD * TIMER_HZ) / (RATE * FRAME));
}

uint64_t sound_frames_played(void) { return played_frames; }
