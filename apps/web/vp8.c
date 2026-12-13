/* vp8.c — lossy WebP pictures: a VP8 key frame, decoded by Crimson OS's
   own code (Edition 10 V6), written from RFC 6386 (the VP8 specification).
   Its constant tables are in vp8_tables.h, generated from the RFC's text.

   The picture is coded as 16x16 macroblocks of luma (Y) and 8x8 of each
   chroma plane (U, V). Each block is predicted from the pixels already
   decoded above and to its left, then corrected by residues: 4x4 DCTs
   (with the luma DCs gathered into a Walsh-Hadamard block, "Y2", unless
   each 4x4 luma block is predicted by itself). Everything is read with a
   boolean (arithmetic) decoder. Last, a loop filter smooths the block
   edges, and the planes become RGB. */
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include "image.h"
#include "webp.h"
#include "vp8_tables.h"

/* ---------- The boolean decoder (RFC 6386, 7.3) ---------- */
struct bd { const unsigned char *p, *end; unsigned value, range; int bit_count; };
static void bd_init(struct bd *d, const unsigned char *p, long len) {
    d->p = p; d->end = p + (len > 0 ? len : 0);
    d->value = 0;
    for (int i = 0; i < 2; i++) d->value = d->value << 8 | (d->p < d->end ? *d->p++ : 0);
    d->range = 255; d->bit_count = 0;
}
static int read_bool(struct bd *d, int prob) {
    unsigned split = 1 + (((d->range - 1) * (unsigned)prob) >> 8), big = split << 8;
    int r;
    if (d->value >= big) { r = 1; d->range -= split; d->value -= big; }
    else { r = 0; d->range = split; }
    while (d->range < 128) {
        d->value <<= 1; d->range <<= 1;
        if (++d->bit_count == 8) { d->bit_count = 0; d->value |= d->p < d->end ? *d->p++ : 0; }
    }
    return r;
}
static unsigned literal(struct bd *d, int n) { unsigned v = 0; while (n--) v = v << 1 | (unsigned)read_bool(d, 128); return v; }
static int signed_value(struct bd *d, int n) { int v = (int)literal(d, n); return read_bool(d, 128) ? -v : v; }   /* magnitude, then sign */
static int tree_read(struct bd *d, const signed char *tree, const unsigned char *probs, int start) {
    int i = start;
    while ((i = tree[i + read_bool(d, probs[i >> 1])]) > 0) {}
    return -i;
}

/* ---------- Trees and small tables (RFC 6386, 11 and 13) ---------- */
enum { DC_PRED, V_PRED, H_PRED, TM_PRED, B_PRED };
enum { B_DC, B_TM, B_VE, B_HE, B_LD, B_RD, B_VR, B_VL, B_HD, B_HU };
static const signed char ymode_tree[8] = { -B_PRED, 2, 4, 6, -DC_PRED, -V_PRED, -H_PRED, -TM_PRED };
static const unsigned char kf_ymode_prob[4] = { 145, 156, 163, 128 };
static const signed char uv_mode_tree[6] = { -DC_PRED, 2, -V_PRED, 4, -H_PRED, -TM_PRED };
static const unsigned char kf_uv_mode_prob[3] = { 142, 114, 183 };
static const signed char bmode_tree[18] = { -B_DC, 2, -B_TM, 4, -B_VE, 6, 8, 12, -B_HE, 10, -B_RD, -B_VR, -B_LD, 14, -B_VL, 16, -B_HD, -B_HU };
#define EOB 11
static const signed char coeff_tree[22] = { -EOB, 2, -0, 4, -1, 6, 8, 12, -2, 10, -3, -4, 14, 16, -5, -6, 18, 20, -7, -8, -9, -10 };
static const unsigned char coeff_bands[17] = { 0, 1, 2, 3, 6, 4, 5, 6, 6, 6, 6, 6, 6, 6, 6, 7, 0 };
static const unsigned char pcat1[] = { 159, 0 }, pcat2[] = { 165, 145, 0 }, pcat3[] = { 173, 148, 140, 0 }, pcat4[] = { 176, 155, 140, 135, 0 },
                           pcat5[] = { 180, 157, 141, 134, 130, 0 }, pcat6[] = { 254, 254, 243, 230, 196, 177, 153, 140, 133, 130, 129, 0 };
static const unsigned char *const pcat[6] = { pcat1, pcat2, pcat3, pcat4, pcat5, pcat6 };
static const short cat_base[6] = { 5, 7, 11, 19, 35, 67 };

/* ---------- The decoder's state ---------- */
struct mb {                                  /* what the loop filter needs of a macroblock */
    unsigned char ymode, segment, coded;     /* coded: it had residues */
};
struct vp8 {
    int w, h, mbw, mbh;
    unsigned char *y, *u, *v;                /* planes, macroblock-sized: stride mbw*16 (Y), mbw*8 */
    int ys, uvs;
    unsigned char coeff_probs[4][8][3][11];
    int segmentation, update_map, seg_abs;
    int seg_quant[4], seg_lf[4];
    unsigned char seg_probs[3];
    int filter_type, filter_level, sharpness;
    int lf_adj, ref_lf_delta[4], mode_lf_delta[4];
    int nparts;
    struct bd part[8];
    short dq[4][3][2];                       /* by segment: [Y1, Y2, UV][DC, AC] */
    int no_skip_flag, prob_skip_false;
    struct mb *mbs;
    unsigned char *above_bmodes;             /* 4 per macroblock column */
    unsigned char *above_nz;                 /* 9 per column: Y 0-3, U 4-5, V 6-7, Y2 8 */
};

static int clamp_q(int q) { return q < 0 ? 0 : q > 127 ? 127 : q; }
static void make_dequant(struct vp8 *v, int y_ac, const int deltas[5]) {   /* deltas: y_dc, y2_dc, y2_ac, uv_dc, uv_ac */
    for (int s = 0; s < 4; s++) {
        int q = y_ac;
        if (v->segmentation) q = v->seg_abs ? v->seg_quant[s] : q + v->seg_quant[s];
        v->dq[s][0][0] = dc_qlookup[clamp_q(q + deltas[0])];
        v->dq[s][0][1] = ac_qlookup[clamp_q(q)];
        v->dq[s][1][0] = (short)(dc_qlookup[clamp_q(q + deltas[1])] * 2);
        int y2ac = ac_qlookup[clamp_q(q + deltas[2])] * 155 / 100;
        v->dq[s][1][1] = (short)(y2ac < 8 ? 8 : y2ac);
        int uvdc = dc_qlookup[clamp_q(q + deltas[3])];
        v->dq[s][2][0] = (short)(uvdc > 132 ? 132 : uvdc);
        v->dq[s][2][1] = ac_qlookup[clamp_q(q + deltas[4])];
    }
}

/* ---------- The frame header (RFC 6386, 9 and 19.2) ---------- */
static int read_header(struct vp8 *v, struct bd *d) {
    literal(d, 1); literal(d, 1);                            /* colour space, clamping type */
    v->segmentation = (int)literal(d, 1);
    if (v->segmentation) {
        v->update_map = (int)literal(d, 1);
        if (literal(d, 1)) {                                 /* segment feature data */
            v->seg_abs = (int)literal(d, 1);
            for (int i = 0; i < 4; i++) v->seg_quant[i] = literal(d, 1) ? signed_value(d, 7) : 0;
            for (int i = 0; i < 4; i++) v->seg_lf[i] = literal(d, 1) ? signed_value(d, 6) : 0;
        }
        if (v->update_map) for (int i = 0; i < 3; i++) v->seg_probs[i] = literal(d, 1) ? (unsigned char)literal(d, 8) : 255;
    }
    v->filter_type = (int)literal(d, 1);
    v->filter_level = (int)literal(d, 6);
    v->sharpness = (int)literal(d, 3);
    v->lf_adj = (int)literal(d, 1);
    if (v->lf_adj && literal(d, 1)) {
        for (int i = 0; i < 4; i++) if (literal(d, 1)) v->ref_lf_delta[i] = signed_value(d, 6);
        for (int i = 0; i < 4; i++) if (literal(d, 1)) v->mode_lf_delta[i] = signed_value(d, 6);
    }
    v->nparts = 1 << literal(d, 2);
    int y_ac = (int)literal(d, 7), deltas[5];
    for (int i = 0; i < 5; i++) deltas[i] = literal(d, 1) ? signed_value(d, 4) : 0;
    make_dequant(v, y_ac, deltas);
    literal(d, 1);                                           /* refresh entropy probs */
    memcpy(v->coeff_probs, default_coeff_probs, sizeof v->coeff_probs);
    for (int i = 0; i < 4; i++) for (int j = 0; j < 8; j++) for (int k = 0; k < 3; k++) for (int t = 0; t < 11; t++)
        if (read_bool(d, coeff_update_probs[((i * 8 + j) * 3 + k) * 11 + t])) v->coeff_probs[i][j][k][t] = (unsigned char)literal(d, 8);
    v->no_skip_flag = (int)literal(d, 1);
    v->prob_skip_false = v->no_skip_flag ? (int)literal(d, 8) : 0;
    return 0;
}

/* ---------- Residues (RFC 6386, 13) ---------- */
/* One block's coefficients, dequantized into out[16] (natural order). 1 = it had a non-zero one. */
static int read_block(struct vp8 *v, struct bd *d, int type, int ctx, int first, const short dq[2], short out[16]) {
    int i = first, nz = 0, prev_zero = 0;
    while (i < 16) {
        const unsigned char *p = v->coeff_probs[type][coeff_bands[i]][ctx];
        int tok = tree_read(d, coeff_tree, p, prev_zero ? 2 : 0);
        if (tok == EOB) break;
        int val;
        if (tok == 0) { val = 0; prev_zero = 1; ctx = 0; }
        else {
            if (tok <= 4) val = tok;
            else {
                const unsigned char *pc = pcat[tok - 5];
                int e = 0;
                while (*pc) e = e + e + read_bool(d, *pc++);
                val = cat_base[tok - 5] + e;
            }
            ctx = val == 1 ? 1 : 2;
            if (read_bool(d, 128)) val = -val;
            prev_zero = 0;
            nz = 1;
        }
        out[zigzag[i]] = (short)(val * dq[i > 0]);
        i++;
    }
    return nz;
}

/* ---------- Inverse transforms (RFC 6386, 14) ---------- */
static void inv_wht(const short in[16], short out[16]) {
    int t[16];
    for (int i = 0; i < 4; i++) {
        int a1 = in[i] + in[12 + i], b1 = in[4 + i] + in[8 + i], c1 = in[4 + i] - in[8 + i], d1 = in[i] - in[12 + i];
        t[i] = a1 + b1; t[4 + i] = c1 + d1; t[8 + i] = a1 - b1; t[12 + i] = d1 - c1;
    }
    for (int i = 0; i < 4; i++) {
        const int *ip = t + 4 * i;
        int a1 = ip[0] + ip[3], b1 = ip[1] + ip[2], c1 = ip[1] - ip[2], d1 = ip[0] - ip[3];
        out[4 * i + 0] = (short)((a1 + b1 + 3) >> 3);
        out[4 * i + 1] = (short)((c1 + d1 + 3) >> 3);
        out[4 * i + 2] = (short)((a1 - b1 + 3) >> 3);
        out[4 * i + 3] = (short)((d1 - c1 + 3) >> 3);
    }
}
#define C1 20091                             /* cos(pi/8)*sqrt(2) - 1, 16-bit */
#define S1 35468                             /* sin(pi/8)*sqrt(2), 16-bit */
static unsigned char clamp8(int v) { return (unsigned char)(v < 0 ? 0 : v > 255 ? 255 : v); }
/* the inverse DCT of in, added to the 4x4 pixels at dst */
static void idct_add(const short in[16], unsigned char *dst, int stride) {
    int t[16];
    for (int i = 0; i < 4; i++) {
        int a1 = in[i] + in[8 + i], b1 = in[i] - in[8 + i];
        int c1 = ((in[4 + i] * S1) >> 16) - (in[12 + i] + ((in[12 + i] * C1) >> 16));
        int d1 = (in[4 + i] + ((in[4 + i] * C1) >> 16)) + ((in[12 + i] * S1) >> 16);
        t[i] = a1 + d1; t[12 + i] = a1 - d1; t[4 + i] = b1 + c1; t[8 + i] = b1 - c1;
    }
    for (int i = 0; i < 4; i++) {
        const int *ip = t + 4 * i;
        int a1 = ip[0] + ip[2], b1 = ip[0] - ip[2];
        int c1 = ((ip[1] * S1) >> 16) - (ip[3] + ((ip[3] * C1) >> 16));
        int d1 = (ip[1] + ((ip[1] * C1) >> 16)) + ((ip[3] * S1) >> 16);
        unsigned char *row = dst + i * stride;
        row[0] = clamp8(row[0] + ((a1 + d1 + 4) >> 3));
        row[3] = clamp8(row[3] + ((a1 - d1 + 4) >> 3));
        row[1] = clamp8(row[1] + ((b1 + c1 + 4) >> 3));
        row[2] = clamp8(row[2] + ((b1 - c1 + 4) >> 3));
    }
}

/* ---------- Prediction (RFC 6386, 12) ----------
   Edges: above the picture is 127 (the corner too), left of it 129. */
static void predict_block(int mode, unsigned char *dst, int stride, int size, int bx, int by) {
    unsigned char above[16], left[16], p;
    for (int i = 0; i < size; i++) {
        above[i] = by ? dst[-stride + i] : 127;
        left[i] = bx ? dst[i * stride - 1] : 129;
    }
    p = !by ? 127 : !bx ? 129 : dst[-stride - 1];
    int shift = size == 16 ? 4 : 3;
    for (int r = 0; r < size; r++) {
        unsigned char *row = dst + r * stride;
        for (int c = 0; c < size; c++) {
            int v;
            if (mode == V_PRED) v = above[c];
            else if (mode == H_PRED) v = left[r];
            else if (mode == TM_PRED) v = clamp8(left[r] + above[c] - p);
            else {                                           /* DC */
                if (r == 0 && c == 0) {
                    int sum = 0;
                    if (bx && by) { for (int i = 0; i < size; i++) sum += above[i] + left[i]; v = (sum + (1 << shift)) >> (shift + 1); }
                    else if (by) { for (int i = 0; i < size; i++) sum += above[i]; v = (sum + (1 << (shift - 1))) >> shift; }
                    else if (bx) { for (int i = 0; i < size; i++) sum += left[i]; v = (sum + (1 << (shift - 1))) >> shift; }
                    else v = 128;
                    p = (unsigned char)v;                     /* (kept for the rest: the DC value) */
                }
                v = p;
            }
            row[c] = (unsigned char)v;
        }
    }
}
static unsigned char avg3(int x, int y, int z) { return (unsigned char)((x + y + y + z + 2) >> 2); }
static unsigned char avg2(int x, int y) { return (unsigned char)((x + y + 1) >> 1); }
/* A[-1..7] (A[-1] = P), L[0..3] */
static void predict_sub(int mode, unsigned char *dst, int stride, const unsigned char *A, const unsigned char *L) {
    unsigned char B[4][4], E[9];
    E[0] = L[3]; E[1] = L[2]; E[2] = L[1]; E[3] = L[0]; E[4] = A[-1]; E[5] = A[0]; E[6] = A[1]; E[7] = A[2]; E[8] = A[3];
    switch (mode) {
    case B_DC: { int v = 4; for (int i = 0; i < 4; i++) v += A[i] + L[i]; v >>= 3; for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) B[r][c] = (unsigned char)v; break; }
    case B_TM: for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) B[r][c] = clamp8(L[r] + A[c] - A[-1]); break;
    case B_VE: for (int c = 0; c < 4; c++) B[0][c] = B[1][c] = B[2][c] = B[3][c] = avg3(A[c - 1], A[c], A[c + 1]); break;
    case B_HE: {
        B[3][0] = B[3][1] = B[3][2] = B[3][3] = avg3(L[2], L[3], L[3]);
        for (int r = 2; r >= 0; r--) { unsigned char v = avg3(r ? L[r - 1] : A[-1], L[r], L[r + 1]); B[r][0] = B[r][1] = B[r][2] = B[r][3] = v; }
        break;
    }
    case B_LD:
        B[0][0] = avg3(A[0], A[1], A[2]);
        B[0][1] = B[1][0] = avg3(A[1], A[2], A[3]);
        B[0][2] = B[1][1] = B[2][0] = avg3(A[2], A[3], A[4]);
        B[0][3] = B[1][2] = B[2][1] = B[3][0] = avg3(A[3], A[4], A[5]);
        B[1][3] = B[2][2] = B[3][1] = avg3(A[4], A[5], A[6]);
        B[2][3] = B[3][2] = avg3(A[5], A[6], A[7]);
        B[3][3] = avg3(A[6], A[7], A[7]);
        break;
    case B_RD:
        B[3][0] = avg3(E[0], E[1], E[2]);
        B[3][1] = B[2][0] = avg3(E[1], E[2], E[3]);
        B[3][2] = B[2][1] = B[1][0] = avg3(E[2], E[3], E[4]);
        B[3][3] = B[2][2] = B[1][1] = B[0][0] = avg3(E[3], E[4], E[5]);
        B[2][3] = B[1][2] = B[0][1] = avg3(E[4], E[5], E[6]);
        B[1][3] = B[0][2] = avg3(E[5], E[6], E[7]);
        B[0][3] = avg3(E[6], E[7], E[8]);
        break;
    case B_VR:
        B[3][0] = avg3(E[1], E[2], E[3]);
        B[2][0] = avg3(E[2], E[3], E[4]);
        B[3][1] = B[1][0] = avg3(E[3], E[4], E[5]);
        B[2][1] = B[0][0] = avg2(E[4], E[5]);
        B[3][2] = B[1][1] = avg3(E[4], E[5], E[6]);
        B[2][2] = B[0][1] = avg2(E[5], E[6]);
        B[3][3] = B[1][2] = avg3(E[5], E[6], E[7]);
        B[2][3] = B[0][2] = avg2(E[6], E[7]);
        B[1][3] = avg3(E[6], E[7], E[8]);
        B[0][3] = avg2(E[7], E[8]);
        break;
    case B_VL:
        B[0][0] = avg2(A[0], A[1]);
        B[1][0] = avg3(A[0], A[1], A[2]);
        B[2][0] = B[0][1] = avg2(A[1], A[2]);
        B[1][1] = B[3][0] = avg3(A[1], A[2], A[3]);
        B[2][1] = B[0][2] = avg2(A[2], A[3]);
        B[3][1] = B[1][2] = avg3(A[2], A[3], A[4]);
        B[2][2] = B[0][3] = avg2(A[3], A[4]);
        B[3][2] = B[1][3] = avg3(A[3], A[4], A[5]);
        B[2][3] = avg3(A[4], A[5], A[6]);
        B[3][3] = avg3(A[5], A[6], A[7]);
        break;
    case B_HD:
        B[3][0] = avg2(E[0], E[1]);
        B[3][1] = avg3(E[0], E[1], E[2]);
        B[2][0] = B[3][2] = avg2(E[1], E[2]);
        B[2][1] = B[3][3] = avg3(E[1], E[2], E[3]);
        B[2][2] = B[1][0] = avg2(E[2], E[3]);
        B[2][3] = B[1][1] = avg3(E[2], E[3], E[4]);
        B[1][2] = B[0][0] = avg2(E[3], E[4]);
        B[1][3] = B[0][1] = avg3(E[3], E[4], E[5]);
        B[0][2] = avg3(E[4], E[5], E[6]);
        B[0][3] = avg3(E[5], E[6], E[7]);
        break;
    default:                                                 /* B_HU */
        B[0][0] = avg2(L[0], L[1]);
        B[0][1] = avg3(L[0], L[1], L[2]);
        B[0][2] = B[1][0] = avg2(L[1], L[2]);
        B[0][3] = B[1][1] = avg3(L[1], L[2], L[3]);
        B[1][2] = B[2][0] = avg2(L[2], L[3]);
        B[1][3] = B[2][1] = avg3(L[2], L[3], L[3]);
        B[2][2] = B[2][3] = B[3][0] = B[3][1] = B[3][2] = B[3][3] = L[3];
        break;
    }
    for (int r = 0; r < 4; r++) memcpy(dst + r * stride, B[r], 4);
}

/* ---------- One macroblock ---------- */
static void decode_mb(struct vp8 *v, struct bd *hdr, int mx, int my, unsigned char left_bmodes[4], unsigned char left_nz[9]) {
    struct mb *m = &v->mbs[my * v->mbw + mx];
    m->segment = v->update_map ? (unsigned char)(read_bool(hdr, v->seg_probs[0]) ? 2 + read_bool(hdr, v->seg_probs[2]) : read_bool(hdr, v->seg_probs[1])) : 0;
    int skip = v->no_skip_flag ? read_bool(hdr, v->prob_skip_false) : 0;
    int ymode = tree_read(hdr, ymode_tree, kf_ymode_prob, 0);
    unsigned char bmodes[16];
    unsigned char *above_b = v->above_bmodes + mx * 4;
    if (ymode == B_PRED) {
        for (int i = 0; i < 16; i++) {
            int a = i < 4 ? above_b[i] : bmodes[i - 4], l = (i & 3) ? bmodes[i - 1] : left_bmodes[i >> 2];
            bmodes[i] = (unsigned char)tree_read(hdr, bmode_tree, &kf_bmode_prob[(a * 10 + l) * 9], 0);
        }
    } else {
        static const unsigned char as_b[4] = { B_DC, B_VE, B_HE, B_TM };
        memset(bmodes, as_b[ymode], 16);
    }
    for (int i = 0; i < 4; i++) { above_b[i] = bmodes[12 + i]; left_bmodes[i] = bmodes[i * 4 + 3]; }
    int uvmode = tree_read(hdr, uv_mode_tree, kf_uv_mode_prob, 0);
    m->ymode = (unsigned char)ymode;

    /* residues */
    short coeffs[25][16];
    memset(coeffs, 0, sizeof coeffs);
    unsigned char *anz = v->above_nz + mx * 9;
    int coded = 0;
    const short (*dq)[2] = v->dq[m->segment];
    if (!skip) {
        struct bd *d = &v->part[my % v->nparts];
        int first = 0;
        if (ymode != B_PRED) {                               /* Y2 */
            short y2[16] = { 0 };
            int nz = read_block(v, d, 1, anz[8] + left_nz[8], 0, dq[1], y2);
            anz[8] = left_nz[8] = (unsigned char)nz;
            coded |= nz;
            short dc[16];
            inv_wht(y2, dc);
            for (int i = 0; i < 16; i++) coeffs[i][0] = dc[i];
            first = 1;
        }
        for (int i = 0; i < 16; i++) {
            int bx = i & 3, by = i >> 2;
            short blk[16] = { 0 };
            int nz = read_block(v, d, first ? 0 : 3, anz[bx] + left_nz[by], first, dq[0], blk);
            anz[bx] = left_nz[by] = (unsigned char)nz;
            coded |= nz;
            for (int k = first; k < 16; k++) coeffs[i][k] = blk[k];
        }
        for (int i = 0; i < 8; i++) {                        /* U 0-3, V 4-7 */
            int bx = i & 1, by = (i >> 1) & 1, plane = i >> 2;
            int ai = 4 + plane * 2 + bx, li = 4 + plane * 2 + by;
            int nz = read_block(v, d, 2, anz[ai] + left_nz[li], 0, dq[2], coeffs[16 + i]);
            anz[ai] = left_nz[li] = (unsigned char)nz;
            coded |= nz;
        }
    } else {
        memset(anz, 0, 8); memset(left_nz, 0, 8);
        if (ymode != B_PRED) anz[8] = left_nz[8] = 0;
    }
    m->coded = (unsigned char)coded;

    /* prediction and reconstruction: luma */
    unsigned char *yd = v->y + (long)my * 16 * v->ys + mx * 16;
    if (ymode == B_PRED) {
        /* the 4 pixels above and right of the macroblock, for its right column of subblocks */
        unsigned char tr[4];
        if (my == 0) memset(tr, 127, 4);
        else if (mx == v->mbw - 1) memset(tr, yd[-v->ys + 15], 4);
        else memcpy(tr, yd - v->ys + 16, 4);
        for (int i = 0; i < 16; i++) {
            int bx = i & 3, by = i >> 2;
            unsigned char *dst = yd + by * 4 * v->ys + bx * 4;
            unsigned char Abuf[9], L[4], *A = Abuf + 1;
            int top = my == 0 && by == 0, leftedge = mx == 0 && bx == 0;
            A[-1] = top ? 127 : leftedge ? 129 : dst[-v->ys - 1];
            for (int k = 0; k < 4; k++) A[k] = top ? 127 : dst[-v->ys + k];
            for (int k = 0; k < 4; k++) {
                if (bx == 3) A[4 + k] = by == 0 ? tr[k] : tr[k];
                else A[4 + k] = top ? 127 : dst[-v->ys + 4 + k];
            }
            if (bx == 3 && by == 0 && my == 0) memset(A + 4, 127, 4);
            for (int k = 0; k < 4; k++) L[k] = leftedge ? 129 : dst[k * v->ys - 1];
            predict_sub(bmodes[i], dst, v->ys, A, L);
            idct_add(coeffs[i], dst, v->ys);
        }
    } else {
        predict_block(ymode, yd, v->ys, 16, mx, my);
        for (int i = 0; i < 16; i++) idct_add(coeffs[i], yd + (i >> 2) * 4 * v->ys + (i & 3) * 4, v->ys);
    }
    /* chroma */
    for (int plane = 0; plane < 2; plane++) {
        unsigned char *cd = (plane ? v->v : v->u) + (long)my * 8 * v->uvs + mx * 8;
        predict_block(uvmode, cd, v->uvs, 8, mx, my);
        for (int i = 0; i < 4; i++) idct_add(coeffs[16 + plane * 4 + i], cd + (i >> 1) * 4 * v->uvs + (i & 1) * 4, v->uvs);
    }
}

/* ---------- The loop filter (RFC 6386, 15) ---------- */
static int sc(int v) { return v < -128 ? -128 : v > 127 ? 127 : v; }         /* clamp to a signed byte */
static int u2s(unsigned char v) { return (int)v - 128; }
static unsigned char s2u(int v) { return (unsigned char)(sc(v) + 128); }
static int common_adjust(int outer, unsigned char *P1, unsigned char *P0, unsigned char *Q0, unsigned char *Q1) {
    int p1 = u2s(*P1), p0 = u2s(*P0), q0 = u2s(*Q0), q1 = u2s(*Q1);
    int a = sc((outer ? sc(p1 - q1) : 0) + 3 * (q0 - p0));
    int b = sc(a + 3) >> 3;
    a = sc(a + 4) >> 3;
    *Q0 = s2u(q0 - a);
    *P0 = s2u(p0 + b);
    return a;
}
/* p: the pixel just after the edge; step: from one pixel to the next across it */
static void simple_seg(unsigned char *p, int step, int edge) {
    unsigned char *P1 = p - 2 * step, *P0 = p - step, *Q0 = p, *Q1 = p + step;
    if (abs(*P0 - *Q0) * 2 + abs(*P1 - *Q1) / 2 <= edge) common_adjust(1, P1, P0, Q0, Q1);
}
static int filter_yes(int I, int E, const unsigned char *p, int step) {
    int p3 = p[-4 * step], p2 = p[-3 * step], p1 = p[-2 * step], p0 = p[-step], q0 = p[0], q1 = p[step], q2 = p[2 * step], q3 = p[3 * step];
    return abs(p0 - q0) * 2 + abs(p1 - q1) / 2 <= E && abs(p3 - p2) <= I && abs(p2 - p1) <= I && abs(p1 - p0) <= I &&
           abs(q3 - q2) <= I && abs(q2 - q1) <= I && abs(q1 - q0) <= I;
}
static int hev(int t, const unsigned char *p, int step) { return abs(p[-2 * step] - p[-step]) > t || abs(p[step] - p[0]) > t; }
static void subblock_seg(unsigned char *p, int step, int I, int E, int hevt) {
    if (!filter_yes(I, E, p, step)) return;
    int hv = hev(hevt, p, step);
    int p1 = u2s(p[-2 * step]), q1 = u2s(p[step]);
    int a = (common_adjust(hv, p - 2 * step, p - step, p, p + step) + 1) >> 1;
    if (!hv) { p[step] = s2u(q1 - a); p[-2 * step] = s2u(p1 + a); }
}
static void mb_seg(unsigned char *p, int step, int I, int E, int hevt) {
    if (!filter_yes(I, E, p, step)) return;
    if (!hev(hevt, p, step)) {
        int p2 = u2s(p[-3 * step]), p1 = u2s(p[-2 * step]), p0 = u2s(p[-step]), q0 = u2s(p[0]), q1 = u2s(p[step]), q2 = u2s(p[2 * step]);
        int w = sc(sc(p1 - q1) + 3 * (q0 - p0));
        int a = sc((27 * w + 63) >> 7);
        p[0] = s2u(q0 - a); p[-step] = s2u(p0 + a);
        a = sc((18 * w + 63) >> 7);
        p[step] = s2u(q1 - a); p[-2 * step] = s2u(p1 + a);
        a = sc((9 * w + 63) >> 7);
        p[2 * step] = s2u(q2 - a); p[-3 * step] = s2u(p2 + a);
    } else common_adjust(1, p - 2 * step, p - step, p, p + step);
}
/* an edge of n pixels starting at p, running along `along`, filtered across `across` */
static void edge(unsigned char *p, int along, int across, int n, int kind, int I, int E, int hevt, int simple) {
    for (int i = 0; i < n; i++, p += along) {
        if (simple) simple_seg(p, across, E);
        else if (kind) mb_seg(p, across, I, E, hevt);
        else subblock_seg(p, across, I, E, hevt);
    }
}
static void loop_filter(struct vp8 *v) {
    if (!v->filter_level) return;
    int simple = v->filter_type == 1;
    for (int my = 0; my < v->mbh; my++)
        for (int mx = 0; mx < v->mbw; mx++) {
            const struct mb *m = &v->mbs[my * v->mbw + mx];
            int level = v->filter_level;
            if (v->segmentation) level = v->seg_abs ? v->seg_lf[m->segment] : level + v->seg_lf[m->segment];
            if (v->lf_adj) { level += v->ref_lf_delta[0]; if (m->ymode == B_PRED) level += v->mode_lf_delta[0]; }
            level = level < 0 ? 0 : level > 63 ? 63 : level;
            if (!level) continue;
            int I = level;
            if (v->sharpness) { I >>= v->sharpness > 4 ? 2 : 1; if (I > 9 - v->sharpness) I = 9 - v->sharpness; }
            if (!I) I = 1;
            int hevt = level >= 40 ? 2 : level >= 15 ? 1 : 0;
            int mbE = (level + 2) * 2 + I, subE = level * 2 + I;
            int inner = m->ymode == B_PRED || m->coded;
            unsigned char *yd = v->y + (long)my * 16 * v->ys + mx * 16;
            unsigned char *ud = v->u + (long)my * 8 * v->uvs + mx * 8, *vd = v->v + (long)my * 8 * v->uvs + mx * 8;
            if (mx > 0) {
                edge(yd, v->ys, 1, 16, 1, I, mbE, hevt, simple);
                if (!simple) { edge(ud, v->uvs, 1, 8, 1, I, mbE, hevt, 0); edge(vd, v->uvs, 1, 8, 1, I, mbE, hevt, 0); }
            }
            if (inner) {
                for (int k = 4; k < 16; k += 4) edge(yd + k, v->ys, 1, 16, 0, I, subE, hevt, simple);
                if (!simple) { edge(ud + 4, v->uvs, 1, 8, 0, I, subE, hevt, 0); edge(vd + 4, v->uvs, 1, 8, 0, I, subE, hevt, 0); }
            }
            if (my > 0) {
                edge(yd, 1, v->ys, 16, 1, I, mbE, hevt, simple);
                if (!simple) { edge(ud, 1, v->uvs, 8, 1, I, mbE, hevt, 0); edge(vd, 1, v->uvs, 8, 1, I, mbE, hevt, 0); }
            }
            if (inner) {
                for (int k = 4; k < 16; k += 4) edge(yd + k * v->ys, 1, v->ys, 16, 0, I, subE, hevt, simple);
                if (!simple) { edge(ud + 4 * v->uvs, 1, v->uvs, 8, 0, I, subE, hevt, 0); edge(vd + 4 * v->uvs, 1, v->uvs, 8, 0, I, subE, hevt, 0); }
            }
        }
}

/* ---------- To RGB ----------
   Chroma is upsampled smoothly (each pixel from its four nearest chroma
   samples, weighted 9:3:3:1), then BT.601: R = 1.164(Y-16) + 1.596(V-128)... */
static unsigned *to_rgb(const struct vp8 *v) {
    unsigned *px = malloc((size_t)v->w * v->h * sizeof *px);
    if (!px) return 0;
    int cw = (v->w + 1) / 2, ch = (v->h + 1) / 2;
    for (int y = 0; y < v->h; y++) {
        int cy = y >> 1, cy2 = (y & 1) ? cy + 1 : cy - 1;
        if (cy2 < 0) cy2 = 0;
        if (cy2 >= ch) cy2 = ch - 1;
        const unsigned char *u1 = v->u + (long)cy * v->uvs, *u2 = v->u + (long)cy2 * v->uvs;
        const unsigned char *v1 = v->v + (long)cy * v->uvs, *v2 = v->v + (long)cy2 * v->uvs;
        const unsigned char *yr = v->y + (long)y * v->ys;
        unsigned *out = px + (long)y * v->w;
        for (int x = 0; x < v->w; x++) {
            int cx = x >> 1, cx2 = (x & 1) ? cx + 1 : cx - 1;
            if (cx2 < 0) cx2 = 0;
            if (cx2 >= cw) cx2 = cw - 1;
            int U = (9 * u1[cx] + 3 * u1[cx2] + 3 * u2[cx] + u2[cx2] + 8) >> 4;
            int V = (9 * v1[cx] + 3 * v1[cx2] + 3 * v2[cx] + v2[cx2] + 8) >> 4;
            int c = 298 * (yr[x] - 16), d = U - 128, e = V - 128;
            int r = (c + 409 * e + 128) >> 8, g = (c - 100 * d - 208 * e + 128) >> 8, b = (c + 516 * d + 128) >> 8;
            out[x] = 0xFF000000u | (unsigned)clamp8(r) << 16 | (unsigned)clamp8(g) << 8 | clamp8(b);
        }
    }
    return px;
}

unsigned *vp8_decode(const unsigned char *d, long len, int *w, int *h) {
    if (len < 10) return 0;
    unsigned tag = d[0] | d[1] << 8 | (unsigned)d[2] << 16;
    if (tag & 1) return 0;                                   /* (an inter frame: not in a picture) */
    long first_size = tag >> 5 & 0x7FFFF;
    if (d[3] != 0x9D || d[4] != 0x01 || d[5] != 0x2A) return 0;
    struct vp8 v;
    memset(&v, 0, sizeof v);
    v.w = (d[6] | d[7] << 8) & 0x3FFF;
    v.h = (d[8] | d[9] << 8) & 0x3FFF;
    if (!v.w || !v.h || v.w > IMAGE_MAX_SIDE || v.h > IMAGE_MAX_SIDE || (long)v.w * v.h > IMAGE_MAX_PIXELS) return 0;
    if (10 + first_size > len) return 0;
    v.mbw = (v.w + 15) / 16; v.mbh = (v.h + 15) / 16;
    v.ys = v.mbw * 16; v.uvs = v.mbw * 8;
    struct bd hdr;
    bd_init(&hdr, d + 10, first_size);
    read_header(&v, &hdr);
    /* the token partitions: their sizes (3 bytes each, all but the last), then the data */
    const unsigned char *pp = d + 10 + first_size, *end = d + len;
    const unsigned char *data = pp + 3 * (v.nparts - 1);
    if (data > end) return 0;
    for (int i = 0; i < v.nparts; i++) {
        long sz = i < v.nparts - 1 ? (long)(pp[3 * i] | pp[3 * i + 1] << 8 | pp[3 * i + 2] << 16) : end - data;
        if (sz > end - data) sz = end - data;
        bd_init(&v.part[i], data, sz);
        data += sz;
    }
    v.y = calloc((size_t)v.ys * v.mbh * 16, 1);
    v.u = calloc((size_t)v.uvs * v.mbh * 8, 1);
    v.v = calloc((size_t)v.uvs * v.mbh * 8, 1);
    v.mbs = calloc((size_t)v.mbw * v.mbh, sizeof *v.mbs);
    v.above_bmodes = calloc((size_t)v.mbw * 4, 1);
    v.above_nz = calloc((size_t)v.mbw * 9, 1);
    unsigned *px = 0;
    if (v.y && v.u && v.v && v.mbs && v.above_bmodes && v.above_nz) {
        for (int my = 0; my < v.mbh; my++) {
            unsigned char left_bmodes[4] = { 0 }, left_nz[9] = { 0 };
            for (int mx = 0; mx < v.mbw; mx++) decode_mb(&v, &hdr, mx, my, left_bmodes, left_nz);
        }
        loop_filter(&v);
        px = to_rgb(&v);
        *w = v.w; *h = v.h;
    }
    free(v.y); free(v.u); free(v.v); free(v.mbs); free(v.above_bmodes); free(v.above_nz);
    return px;
}
