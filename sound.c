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
   mixing up to four voices (programs playing sound, each converted to
   48 kHz when it hands its samples over) and the beep tone, at the
   volume you set. No interrupts are needed: the thread looks at the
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

static bool cmd(uint32_t verb, uint32_t *resp) {
    *resp = 0;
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
static int nwidgets, codec_addr = -1, afg;
static uint32_t afg_out_amp, afg_in_amp;
static char card_name[64] = "none";
static int outputs;                                    /* pins set up to play */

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
static bool find_dac(int nid, int depth, uint8_t *path, int *len) {
    struct widget *w = widget_of(nid);
    if (!w || depth > 5) return false;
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

static bool setup_codec(int c) {
    uint32_t vendor = param(c, 0, 0x00);
    if (!vendor) return false;
    uint32_t sub = param(c, 0, 0x04);
    int start = (int)((sub >> 16) & 0xFF), count = (int)(sub & 0xFF);
    afg = 0;
    for (int n = start; n < start + count; n++)
        if ((param(c, n, 0x05) & 0xFF) == 1) { afg = n; break; }
    if (!afg) return false;
    verb(c, afg, 0x705, 0);                           /* the group: fully on (D0) */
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

    /* Each output pin that's really there (line out, speaker,
       headphones; anything output-capable if none says so). */
    outputs = 0;
    for (int pass = 0; pass < 2 && !outputs; pass++)
        for (int i = 0; i < nwidgets; i++) {
            struct widget *pin = &widgets[i];
            if (pin->type != W_PIN || !(pin->pincaps & (1u << 4))) continue;
            uint32_t connect = pin->config >> 30, device = (pin->config >> 20) & 0xF;
            if (pass == 0 && (connect == 1 || device > 2)) continue;
            uint8_t path[8];
            int len = 0;
            if (!find_dac(pin->nid, 0, path, &len)) continue;
            for (int k = 0; k < len; k++) {
                struct widget *w = widget_of(path[k]);
                if (k + 1 < len && w->nconn > 1 && w->type != W_MIXER)   /* this step's input: the next one */
                    for (int j = 0; j < w->nconn; j++) if (w->conn[j] == path[k + 1]) { verb(c, w->nid, 0x701, (uint32_t)j); break; }
                if (w->caps & (1u << 2)) amp_on(c, w, true, 0);
                if (w->type == W_MIXER && (w->caps & (1u << 1)) && k + 1 < len)
                    for (int j = 0; j < w->nconn; j++) if (w->conn[j] == path[k + 1]) amp_on(c, w, false, j);
            }
            verb(c, pin->nid, 0x707, 0x40 | (((pin->config >> 20) & 0xF) == 2 ? 0x80 : 0));   /* out (+ headphone drive) */
            if (pin->pincaps & (1u << 16)) verb(c, pin->nid, 0x70C, 2);                      /* external amplifier on */
            struct widget *dac = widget_of(path[len - 1]);
            verb(c, dac->nid, 0x706, STREAM_TAG << 4);                                       /* listen to our stream */
            verb(c, dac->nid, 0x2, FMT_48K_16_STEREO);
            outputs++;
        }
    if (!outputs) return false;
    codec_addr = c;
    static const char hex[] = "0123456789abcdef";
    const char *head = "Intel HD Audio, codec ";
    size_t k = 0;
    for (; head[k]; k++) card_name[k] = head[k];
    for (int s = 28; s >= 0; s -= 4) { card_name[k++] = hex[(vendor >> s) & 15]; if (s == 16) card_name[k++] = ':'; }
    card_name[k] = '\0';
    return true;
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
#define VOICES 4
#define VRING  RATE                       /* each voice holds up to a second, at 48 kHz */
struct voice {
    volatile bool used, closing;
    int owner;
    int rate, channels, bits;
    uint32_t step, phase;                 /* converting to 48 kHz: 16.16 */
    int16_t prev_l, prev_r;
    bool have_prev;
    int16_t *frames;                      /* VRING stereo frames */
    volatile uint32_t head, tail;         /* head: written up to; tail: played up to */
};
static struct voice voices[VOICES];
static volatile int volume = 70;          /* 0-100 */
static volatile uint32_t tone_freq, tone_left, tone_total, tone_phase;   /* the beep */
static volatile uint64_t played_frames;

static const int16_t sine[64] = {
    0, 3212, 6393, 9512, 12539, 15446, 18204, 20787, 23170, 25329, 27245, 28898, 30273, 31356, 32137, 32609,
    32767, 32609, 32137, 31356, 30273, 28898, 27245, 25329, 23170, 20787, 18204, 15446, 12539, 9512, 6393, 3212,
    0, -3212, -6393, -9512, -12539, -15446, -18204, -20787, -23170, -25329, -27245, -28898, -30273, -31356, -32137, -32609,
    -32767, -32609, -32137, -31356, -30273, -28898, -27245, -25329, -23170, -20787, -18204, -15446, -12539, -9512, -6393, -3212,
};

static void mix(int16_t *out, uint32_t frames) {
    int32_t gain = volume * volume * 65536 / 10000;          /* (volume feels even this way) */
    for (uint32_t f = 0; f < frames; f++) {
        int32_t l = 0, r = 0;
        for (int v = 0; v < VOICES; v++) {
            struct voice *x = &voices[v];
            if (!x->used || x->tail == x->head) continue;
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
            l += s; r += s;
        }
        l = (int32_t)(((int64_t)l * gain) >> 16);
        r = (int32_t)(((int64_t)r * gain) >> 16);
        out[2 * f] = (int16_t)(l > 32767 ? 32767 : l < -32768 ? -32768 : l);
        out[2 * f + 1] = (int16_t)(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
    }
    played_frames += frames;
    for (int v = 0; v < VOICES; v++)                         /* a closed voice that has finished: free */
        if (voices[v].used && voices[v].closing && voices[v].tail == voices[v].head) {
            kfree(voices[v].frames);
            voices[v].frames = NULL;
            voices[v].used = false;
        }
}

static void fill(void) {
    uint32_t lpib = r32(sd + SD_LPIB) % RING;
    uint32_t ahead = (wp + RING - lpib) % RING;
    if (ahead > 2 * LEAD) { wp = (lpib + FRAME * 64) % RING; ahead = FRAME * 64; }   /* (fell behind: start again just ahead) */
    if (ahead >= LEAD) return;
    uint32_t n = (LEAD - ahead) & ~(uint32_t)(FRAME - 1);
    while (n) {
        uint32_t room = RING - wp, k = n < room ? n : room;
        mix((int16_t *)(ring + wp), k / FRAME);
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
    pci_config_write32(d->bus, d->slot, d->func, 0x04, (cmdreg | 0x6) & ~0x400u);   /* memory + bus master */
    hda = (volatile uint8_t *)(uintptr_t)pci_bar_address(d->bar[0]);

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
    for (int c = 0; c < 15 && codec_addr < 0; c++)
        if (codecs & (1u << c)) setup_codec(c);
    if (codec_addr < 0) return false;
    if (!stream_start()) return false;
    ready = true;
    thread_create("sound", sound_thread, NULL);
    return true;
}

/* ---------- What programs and the shell use ---------- */
bool sound_ready(void) { return ready; }
const char *sound_card(void) { return ready ? card_name : "none"; }
int  sound_outputs(void) { return outputs; }
int  sound_volume(void) { return volume; }
void sound_set_volume(int v) { volume = v < 0 ? 0 : v > 100 ? 100 : v; }

int sound_open(int rate, int channels, int bits, int owner) {
    if (!ready) return SOUND_ERR_NO_CARD;
    if (rate < 4000 || rate > 192000 || (channels != 1 && channels != 2) || (bits != 8 && bits != 16)) return SOUND_ERR_FORMAT;
    int mine = 0;
    for (int v = 0; v < VOICES; v++) if (voices[v].used && voices[v].owner == owner) mine++;
    if (mine >= 2) return SOUND_ERR_BUSY;
    for (int v = 0; v < VOICES; v++) {
        struct voice *x = &voices[v];
        if (x->used) continue;
        int16_t *fr = kmalloc((size_t)VRING * FRAME);
        if (!fr) return SOUND_ERR_BUSY;
        x->frames = fr;
        x->owner = owner; x->rate = rate; x->channels = channels; x->bits = bits;
        x->step = (uint32_t)((uint64_t)rate * 65536 / RATE);
        x->phase = 0; x->have_prev = false;
        x->head = x->tail = 0;
        x->closing = false;
        x->used = true;
        return v;
    }
    return SOUND_ERR_BUSY;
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
    size_t in_frame = (size_t)(x->channels * x->bits / 8);
    const uint8_t *s = data;
    size_t taken = 0;
    uint32_t until = timer_ticks() + (wait_ms * TIMER_HZ + 999) / 1000;
    while (taken + in_frame <= len) {
        /* Room for what one input frame can make (at most step/65536 + 1 frames). */
        uint32_t need = (65536 / (x->step ? x->step : 1)) + 2;
        if (VRING - (x->head - x->tail) < need) {
            if ((int32_t)(timer_ticks() - until) >= 0) break;
            thread_sleep_ticks(1);
            continue;
        }
        int16_t l, r;
        if (x->bits == 16) {
            l = (int16_t)(s[taken] | s[taken + 1] << 8);
            r = x->channels == 2 ? (int16_t)(s[taken + 2] | s[taken + 3] << 8) : l;
        } else {
            l = (int16_t)((s[taken] - 128) << 8);
            r = x->channels == 2 ? (int16_t)((s[taken + 1] - 128) << 8) : l;
        }
        taken += in_frame;
        if (!x->have_prev) { x->prev_l = l; x->prev_r = r; x->have_prev = true; continue; }
        while (x->phase < 65536) {                             /* between the last frame and this one */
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
    return (long)taken;
}

/* 0 = close now; 1 = wait until it has all played, then close; 2 = how
   many ms are waiting to be played. */
long sound_control(int v, int op, int owner) {
    struct voice *x = voice_of(v, owner);
    if (!x) return SOUND_ERR_BAD;
    if (op == 2) return (long)((x->head - x->tail) * 1000 / RATE) + LEAD * 1000 / (RATE * FRAME);
    if (op == 1) {
        uint32_t until = timer_ticks() + 3 * TIMER_HZ;           /* (a second's worth at most, plus the card's) */
        while (x->tail != x->head && (int32_t)(timer_ticks() - until) < 0) thread_sleep_ticks(1);
        thread_sleep_ticks((LEAD * TIMER_HZ) / (RATE * FRAME) + 1);   /* what's already in the card's ring */
    }
    if (op == 0) x->tail = x->head;                              /* (nothing more of it is played) */
    x->closing = true;
    return 0;
}

void sound_release_owner(int owner) {
    for (int v = 0; v < VOICES; v++)
        if (voices[v].used && voices[v].owner == owner) { voices[v].tail = voices[v].head; voices[v].closing = true; }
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
