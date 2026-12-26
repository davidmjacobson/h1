/* h1 - PONY (TWANG, with a horse): plucked strings. Each voice is a real delay-line string, loaded at the note with the
 * shape a plectrum leaves in it. The screen is a horse (below, "picture").
 *
 *   K1 DAMP    how soon the string dies, and how dull     the grass grows
 *   K2 PICK    where it is plucked: middle .. the bridge  her mane and tail grow
 *   K3 TONE    soft thumb .. hard nail                    curly .. sleek
 *   K4 BUZZ    the string rattles on its bridge           dust and sparks from her hooves
 */
#include "internal.h"
#include "dsp.h"
#include "smp.h"
#include "str.h"

/* ---- sound ------------------------------------------------------------------------------
 * Seven of the eight are the string of str.h, fed with the first moments of a recorded pluck (smp.h): the
 * finger or the plectrum, and the instrument's body answering it. The string's decay starts from what was
 * measured on the recording, and DAMP moves it from there. BOW is a recorded cello, held. */
typedef struct TAlgo {
    uint8_t bank;
    f32 ring;                    /* decay time, against the recording's */
    f32 bright;                  /* loop filter, against the recording's */
    f32 transpose;
    f32 level;
    uint8_t second;              /* 0 none, 1 an octave string beside it, 2 a sympathetic drone */
} TAlgo;

static const TAlgo TA[NALGO] = {
    /* HARP   */ {SMP_CONCERTHARP, 1.0f, 1.0f, 0.0f, 1.0f, 0},
    /* NYLON  */ {SMP_GUITAR_SOFT, 0.6f, 0.9f, 0.0f, 1.15f, 0},
    /* TWELVE */ {SMP_GUITAR_HARD, 1.0f, 1.0f, 0.0f, 0.8f, 1},
    /* SITAR  */ {SMP_SITAR, 1.0f, 1.0f, 0.0f, 0.9f, 2},
    /* BANJO  */ {SMP_BANJO, 1.0f, 1.0f, 0.0f, 1.0f, 0},
    /* KOTO   */ {SMP_KOTO, 1.0f, 1.0f, 0.0f, 1.0f, 0},
    /* BASS   */ {SMP_BASS, 1.0f, 1.0f, -12.0f, 1.3f, 0},
    /* BOW    */ {SMP_CELLO, 1.0f, 1.0f, 0.0f, 1.0f, 0},
};

#define T_LEVEL 3.4f             /* a string's level against the other instruments (inside, it stays small: the
                                  * bridge only rattles when BUZZ says so) */
#define T_BOW 3.0f
#define T_FADE 48                /* samples in which a string that is plucked again lets go of what it held */

static struct {
    int algo;
    f32 ts, gs, pick, comb, tone, buzz, thr, drone, drive, idrive, mute;
} T;
static f32 dc_y;

static void twang_block(const Blk *b)
{
    const TAlgo *a = &TA[b->algo];
    f32 d = b->k[0], p = b->k[1], t = b->k[2];
    T.algo = b->algo;
    /* DAMP: at its default the string is the recording's; either way from there it rings on or is muted */
    T.ts = exp2fx((0.25f - d) * 5.5f) * a->ring;
    T.gs = lerpf(1.1f, 0.3f, d * sqrtfx(d)) * a->bright;
    T.mute = d;
    /* PICK: where along the string, as a comb on what it gives. Its default is the player's own. */
    T.pick = b->algo == 4 ? lerpf(0.25f, 0.03f, p) : lerpf(0.5f, 0.04f, p);
    T.comb = 0.75f * sat(absf(p - 0.35f) * 4.0f);
    T.tone = t;
    T.buzz = b->algo == 3 ? 0.5f + 0.5f * b->k[3] : b->k[3];
    T.thr = T.buzz < 0.01f ? 100.0f : lerpf(0.75f, 0.012f, sqrtfx(T.buzz));
    T.drive = 1.0f + T.buzz * 2.5f;
    T.idrive = 1.0f / (1.0f + T.buzz * 0.8f);
    T.drone = mtof(48.0f + (f32)st.keys[0] + b->bend);
}

static void twang_note(Voice *v, const Blk *b)
{
    const TAlgo *a = &TA[T.algo];
    f32 pitch = v->target + b->bend + a->transpose;
    Str s;
    if (!v->u[2]) v->u[2] = 0x9E3779B9u + v->idx * 7919u;
    v->q[1] = (uint32_t)smp_pick(a->bank, pitch);
    if (T.algo == 7) {                           /* BOW: from the note's start, or straight on if it is still sounding */
        if (v->env < 0.001f) {
            smp_start(&v->r[0]);
            v->s[6] = v->s[7] = 0.0f;
        }
        v->s[10] = 0.0f;
        return;
    }
    smp_fit(smp_zone(a->bank, v->q[1], pitch), pitch, &v->s[8], &v->s[9]);
    str_set(&s, mtof(pitch), 0.5f, 1.0f, b->sr);
    smp_start(&v->r[0]);                         /* the pluck starts */
    v->q[3] = smp_inc(smp_zone(a->bank, v->q[1], pitch), pitch, b->isr);
    v->q[2] = (uint32_t)s.len + 4u;              /* and for one trip round, what the string held is let go */
    v->s[13] = (f32)v->q[2];
    v->s[12] = 0.0f;
}

/* BOW: a cello, as long as the key is down. */
static void bow_render(Voice *v, const Blk *b, f32 *out, int n, f32 pitch)
{
    const SmpZone *z = smp_zone(SMP_CELLO, v->q[1], pitch);
    f32 lp = v->s[6], hp = v->s[7], fade = v->s[10];
    f32 kl = onepole_k(1.0f / (H1_TAU * (350.0f + 9000.0f * (1.0f - T.mute) * (1.0f - T.mute))), b->sr);
    f32 kh = onepole_k(1.0f / (H1_TAU * 900.0f), b->sr), edge = (T.pick < 0.2f ? (0.2f - T.pick) * 9.0f : 0.0f) + T.tone * 1.2f - 0.5f;
    int i;
    v->ph[2] = fractf(v->ph[2] + 5.3f * (f32)n * b->isr);
    pitch += 0.14f * tsin(v->ph[2]) * sat(v->age * 2.0f - 0.7f);
    smp_read(z, &v->r[0], smp_inc(z, pitch, b->isr), z->gain * T_BOW, out, n, 0);
    for (i = 0; i < n; i++) {
        f32 x = out[i];
        hp += kh * (x - hp);
        x += edge * (x - hp);                    /* TONE and a bow near the bridge: more of the top */
        lp += kl * (x - lp);                     /* DAMP: a mute on the bridge */
        fade += (1.0f - fade) * 0.01f;
        out[i] = softclip(lp * T.drive) * T.idrive * fade;
    }
    v->s[6] = lp;
    v->s[7] = hp;
    v->s[10] = fade;
}

static void twang_render(Voice *v, const Blk *b, f32 *out, int n)
{
    const TAlgo *a = &TA[T.algo];
    const SmpZone *z;
    f32 *line = ks_line[v->idx][0], *line2 = ks_line[v->idx][1];
    f32 e[CTRL], pitch = v->pitch + b->bend + a->transpose, thr = T.thr, tl = v->s[12], amp, lev = a->level * T_LEVEL;
    f32 ta = T.tone < 0.45f ? lerpf(0.12f, 1.0f, T.tone * (1.0f / 0.45f)) : 1.0f + (T.tone - 0.45f) * 3.0f;
    Str s1, s2;
    uint32_t w = v->u[0] & STR_MASK, w2 = v->u[1] & STR_MASK, kill = v->q[2], pk;
    int i, second = a->second, fed;

    if (n > CTRL) n = CTRL;
    if (T.algo == 7) {
        bow_render(v, b, out, n, pitch);
        return;
    }
    z = smp_zone(a->bank, v->q[1], pitch);
    if (T.algo == 5)                             /* KOTO: the hand behind the bridge, once the note has settled */
        pitch += 0.12f * tsin(v->age * 5.5f) * sat(v->age * 2.0f - 0.6f);
    str_set(&s1, mtof(pitch), clampf(v->s[8] * T.gs, 0.05f, 0.985f), maxf(v->s[9], 0.05f) * T.ts, b->sr);
    s2 = s1;
    if (second == 1)
        str_set(&s2, mtof(pitch + 12.0f) * 1.002f, clampf(v->s[8] * T.gs, 0.05f, 0.985f), maxf(v->s[9], 0.05f) * T.ts * 0.7f, b->sr);
    else if (second == 2)
        str_set(&s2, T.drone, 0.9f, 5.0f, b->sr);

    /* what the string is fed: the recorded pluck at the note's speed, rounded off or sharpened (what with) */
    amp = z->gain;
    fed = !smp_done(z, &v->r[0]);
    if (fed) {
        smp_read(z, &v->r[0], v->q[3], amp, e, n, 0);
        for (i = 0; i < n; i++) {
            tl += 0.16f * (e[i] - tl);
            e[i] = tl + ta * (e[i] - tl);
        }
    } else
        for (i = 0; i < n; i++)
            e[i] = 0.0f;
    pk = (uint32_t)clampf(T.pick * s1.len, 1.0f, (f32)(KS_LEN - 8));

    for (i = 0; i < n; i++) {
        f32 fb = str_back(line, w, &s1, &v->s[0]), o, y;
        int old = kill != 0;
        if (kill) {                              /* (the first trip round still carries the last note) */
            fb *= maxf(0.0f, 1.0f - (v->s[13] - (f32)kill) * (1.0f / (f32)T_FADE));
            kill--;
        }
        o = e[i] + fb;
        if (o > thr) o = thr + (o - thr) * 0.2f;                 /* the bridge: one-sided, so it rattles */
        line[w] = o;
        y = o - T.comb * line[(w - pk) & STR_MASK];              /* PICK: where along the string */
        w = (w + 1u) & STR_MASK;
        if (second) {
            f32 o2 = str_back(line2, w2, &s2, &v->s[2]);
            if (second == 1) {
                if (old)
                    o2 = 0.0f;
                o2 += e[i] * 0.8f;
            } else
                o2 += o * 0.012f;
            line2[w2] = o2;
            w2 = (w2 + 1u) & STR_MASK;
            y += o2 * (second == 2 ? 0.8f : 0.75f);
        }
        out[i] = softclip(y * T.drive) * T.idrive * lev;
    }
    v->u[0] = w;
    v->u[1] = w2;
    v->q[2] = kill;
    v->s[12] = tl;
}

static void twang_post(const Blk *b, f32 *l, f32 *r, int n)
{
    int i;
    (void)b;
    for (i = 0; i < n; i++) {
        /* the one-sided bridge leaves an offset behind: take it out */
        f32 m = (l[i] + r[i]) * 0.5f;
        dc_y += 0.0025f * (m - dc_y);
        l[i] -= dc_y;
        r[i] -= dc_y;
    }
}

/* ---- picture: a horse --------------------------------------------------------------------
 * She stands and swishes her tail; notes make her canter, three keys at once and she jumps a fence.
 *   DAMP  the grass grows      PICK  her mane and tail grow
 *   TONE  they go from curly to sleek          BUZZ  dust and sparks fly from her hooves
 * Each algorithm has its own horse and its own place, in its own colours (pony_pal): the ink's 256 levels are
 * four ranges, SKY 0..58, LAND 62..100, COAT 108..192 and HAIR 204..255, so everything here is painted at a
 * level, never dimmed: a dimmer coat would be another colour. */
#define GROUND 200.0f
#define NNOTES 5
#define SHN 132
static struct {
    f32 ph, sp, dist, jump, jumpv, fence, nod, nodv, flap, tw;
    int chord, leap;
    uint32_t seen;
    struct { f32 x, y, t; } fl[NNOTES];
    int nfl;
} H;
static f32 sh_xy[SHN * 2];                       /* the outline being filled */
static int16_t sh_row[FB_W + 4], sh_run[FB_W + 4];
static const uint8_t DITH[16] = {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};

/* fill any outline (n points, n <= SHN), its level running from a at row ya to b at row yb */
static APART void shape(const f32 *xy, int n, f32 ya, f32 a, f32 yb, f32 b)
{
    f32 lo = 1e9f, hi = -1e9f, xl = 1e9f, xh = -1e9f, k = (b - a) / maxf(yb - ya, 1.0f);
    int i, j, y, y0, y1, x, x0, x1, s;
    G_POLL();
    for (i = 0; i < n; i++) {
        lo = minf(lo, xy[2 * i + 1]); hi = maxf(hi, xy[2 * i + 1]);
        xl = minf(xl, xy[2 * i]); xh = maxf(xh, xy[2 * i]);
    }
    if (hi < 0.0f || lo > 239.0f || xh < 0.0f || xl > 239.0f)
        return;
    y0 = imax(0, ifloor(lo)); y1 = imin(FB_H - 1, ifloor(hi) + 1);
    x0 = imax(0, ifloor(xl)); x1 = imin(FB_W - 1, ifloor(xh) + 1);
    for (y = y0; y <= y1; y++) {
        uint8_t *p = &g_fb[y * FB_W];
        const uint8_t *dt = &DITH[(y & 3) * 4];
        int flat[4], run = 0, lev = (int)((a + k * (clampf((f32)y, minf(ya, yb), maxf(ya, yb)) - ya)) * 16.0f);
        f32 ex[14], ey[14], es[14], e0[14], e1[14];
        int ed[14], en = 0;
        for (i = 0, j = n - 1; i < n; j = i++) {         /* the edges that cross this row */
            f32 ay = xy[2 * j + 1], by = xy[2 * i + 1], l = minf(ay, by), h = maxf(ay, by);
            if (h <= (f32)y - 0.375f || l > (f32)y + 0.375f || en >= 14 || l == h)
                continue;
            ey[en] = ay;
            ex[en] = xy[2 * j] + 0.5f;
            es[en] = (xy[2 * i] - xy[2 * j]) / (by - ay);
            e0[en] = l;
            e1[en] = h;
            ed[en++] = by > ay ? 1 : -1;
        }
        if (!en)
            continue;
        for (x = x0; x <= x1 + 1; x++)
            sh_row[x] = sh_run[x] = 0;
        for (s = 0; s < 4; s++) {
            f32 cx[14], yy = (f32)y - 0.375f + 0.25f * (f32)s;
            int cd[14], c = 0, w = 0;
            for (i = 0; i < en; i++) {
                f32 t;
                int q;
                if (yy < e0[i] || yy >= e1[i])
                    continue;
                t = ex[i] + (yy - ey[i]) * es[i];
                for (q = c++; q > 0 && cx[q - 1] > t; q--) {
                    cx[q] = cx[q - 1];
                    cd[q] = cd[q - 1];
                }
                cx[q] = t;
                cd[q] = ed[i];
            }
            for (i = 0; i + 1 < c; i++) {
                f32 l, r;
                int il, ir;
                w += cd[i];
                if (!w)
                    continue;
                l = clampf(cx[i], (f32)x0, (f32)x1 + 1.0f);
                r = clampf(cx[i + 1], (f32)x0, (f32)x1 + 1.0f);
                if (r <= l)
                    continue;
                il = (int)l; ir = (int)r;
                if (il == ir)
                    sh_row[il] = (int16_t)(sh_row[il] + (int)((r - l) * 64.0f));
                else {
                    sh_row[il] = (int16_t)(sh_row[il] + (int)(((f32)il + 1.0f - l) * 64.0f));
                    sh_run[il + 1] = (int16_t)(sh_run[il + 1] + 64);
                    sh_run[ir] = (int16_t)(sh_run[ir] - 64);
                    sh_row[ir] = (int16_t)(sh_row[ir] + (int)((r - (f32)ir) * 64.0f));
                }
            }
        }
        for (x = 0; x < 4; x++)
            flat[x] = iclamp((lev + dt[x] * 4 - 30) >> 4, 0, 250);
        for (x = x0; x <= x1; x++) {
            int c, v, o;
            run += sh_run[x];
            c = run + sh_row[x];
            if (c <= 4)
                continue;
            v = flat[x & 3];
            if (c >= 250) {
                p[x] = (uint8_t)v;
                continue;
            }
            {                                    /* an edge: between what is there and this, but not through another range */
                o = p[x];
                if (o < 104 && v >= 104 && v < 200) {
                    if (c < 90) continue;
                    if (o + (((v - o) * c) >> 8) < 108) v = 108;
                    else v = o + (((v - o) * c) >> 8);
                } else if (o < 200 && v >= 200) {
                    if (c < 112) continue;
                } else if (o < 60 && v >= 60) {
                    if (c < 128) continue;
                } else if (o >= 60 && v < 60) {
                    if (c < 128) continue;
                } else
                    v = o + (((v - o) * c) >> 8);
            }
            p[x] = (uint8_t)(v < 0 ? 0 : v > 250 ? 250 : v);
        }
    }
}

/* a smooth closed curve through m points, filled */
static APART void curve(const f32 *c, int m, int sub, f32 ya, f32 a, f32 yb, f32 b)
{
    int i, j, k, n = 0;
    for (i = 0; i < m; i++) {
        const f32 *p0 = c + 2 * ((i + m - 1) % m), *p1 = c + 2 * i, *p2 = c + 2 * ((i + 1) % m), *p3 = c + 2 * ((i + 2) % m);
        for (j = 0; j < sub && n < SHN; j++, n++) {
            f32 t = (f32)j / (f32)sub, t2 = t * t, t3 = t2 * t;
            for (k = 0; k < 2; k++)
                sh_xy[2 * n + k] = 0.5f * (2.0f * p1[k] + (p2[k] - p0[k]) * t + (2.0f * p0[k] - 5.0f * p1[k] + 4.0f * p2[k] - p3[k]) * t2 + (3.0f * (p1[k] - p2[k]) + p3[k] - p0[k]) * t3);
        }
    }
    shape(sh_xy, n, ya, a, yb, b);
}

/* a tapering stroke through m points (m <= 7), as wide at each as w says: a limb, a lock of hair, a feather */
static APART void tube(const f32 *c, const f32 *w, int m, int sub, f32 ya, f32 a, f32 yb, f32 b)
{
    f32 o[28];
    int i;
    for (i = 0; i < m; i++) {
        const f32 *p = c + 2 * imax(0, i - 1), *q = c + 2 * imin(m - 1, i + 1);
        f32 dx = q[0] - p[0], dy = q[1] - p[1], r = rsqrtf(dx * dx + dy * dy + 0.001f) * 0.5f * w[i];
        o[2 * i] = c[2 * i] - dy * r;
        o[2 * i + 1] = c[2 * i + 1] + dx * r;
        o[2 * (2 * m - 1 - i)] = c[2 * i] + dy * r;
        o[2 * (2 * m - 1 - i) + 1] = c[2 * i + 1] - dx * r;
    }
    curve(o, 2 * m, sub, ya, a, yb, b);
}

/* light or shade, soft, only on what is painted in the range lo..hi */
static APART void tint(f32 cx, f32 cy, f32 rx, f32 ry, f32 amt, int lo, int hi)
{
    int x, y, x0 = imax(0, ifloor(cx - rx)), x1 = imin(FB_W - 1, ifloor(cx + rx)), y0 = imax(0, ifloor(cy - ry)), y1 = imin(FB_H - 1, ifloor(cy + ry));
    f32 ix = 1.0f / rx, iy = 1.0f / ry;
    G_POLL();
    for (y = y0; y <= y1; y++) {
        f32 dy = ((f32)y - cy) * iy, e = 1.0f - dy * dy;
        uint8_t *p = &g_fb[y * FB_W];
        for (x = x0; x <= x1; x++) {
            f32 dx, f;
            int v = p[x];
            if (v < lo || v > hi)
                continue;
            dx = ((f32)x - cx) * ix;
            f = e - dx * dx;
            if (f <= 0.0f)
                continue;
            v += ifloor(f * f * amt + (f32)DITH[(y & 3) * 4 + (x & 3)] * 0.0625f);
            p[x] = (uint8_t)(v < lo ? lo : v > hi ? hi : v);
        }
    }
}

/* the sky, a row at a time: from level a at the top to b at row yb */
static APART void sky(f32 a, f32 b, f32 yb, int rows)
{
    int x, y;
    for (y = 0; y < rows; y++) {
        uint32_t *p = &g_fb_w[y * (FB_W / 4)], w;
        uint8_t *q = (uint8_t *)&w;
        int lev = (int)((a + (b - a) * sat((f32)y / yb)) * 16.0f);
        for (x = 0; x < 4; x++) {
            int v = (lev + DITH[(y & 3) * 4 + x] * 5) >> 4;
            q[x] = (uint8_t)(v > 58 ? 58 : v);
        }
        for (x = 0; x < FB_W / 4; x++)
            p[x] = w;
        if (!(y & 31))
            G_POLL();
    }
}

typedef struct Pose { f32 x, y, s, c, sn; } Pose;        /* where her middle is, how big, how she is tilted */
static APART void at(const Pose *p, f32 x, f32 y, f32 *o)
{
    o[0] = p->x + p->s * (x * p->c - y * p->sn);
    o[1] = p->y + p->s * (x * p->sn + y * p->c);
}
static f32 roll(f32 x, f32 w) { return fractf(x / w) * w; }
#define INK(v) ((v) * (1.0f / 255.0f))

/* a leg: the hoof goes back along the ground and forward through the air, hock or knee where the two bones
 * meet, then the fetlock and a sloping pastern that folds as the foot comes up */
static APART void leg(const Pose *p, f32 hx, f32 hy, f32 ph, f32 stride, f32 tuck, int hind, int kind, int far)
{
    f32 u, fx, lift = 0.0f, h[2], f[2], c[12], w[6], dx, dy, d, k, q, r, s = p->s, l1 = (hind ? 27.0f : 25.5f) * s, l2 = (hind ? 28.0f : 25.5f) * s, kx, ky, px, py, fold;
    f32 big = kind == 6 ? 1.3f : 1.0f, hi = far ? 128.0f : 153.5f, lo = far ? 112.0f : 126.5f;
    int i;
    ph = fractf(ph);
    if (ph < 0.42f)
        fx = stride * (1.0f - 2.0f * ph / 0.42f);
    else {
        u = (ph - 0.42f) / 0.58f;
        fx = stride * (2.0f * smooth01(u) - 1.0f);
        lift = sin_turns(u * 0.5f) * stride * (hind ? 0.62f : 0.85f);
    }
    fold = sat(lift * 0.05f + tuck * 0.8f);
    at(p, hx, hy, h);
    f[0] = h[0] + s * (fx + (hind ? -7.0f : 0.0f) + tuck * (hind ? -16.0f : 12.0f));
    f[1] = p->y + s * (55.0f - lift - tuck * 26.0f);
    dx = f[0] - h[0];
    dy = f[1] - h[1];
    d = sqrtfx(dx * dx + dy * dy);
    k = (l1 + l2) * 0.99f;
    if (d > k) {
        dx *= k / d;
        dy *= k / d;
        d = k;
        f[0] = h[0] + dx;
        f[1] = h[1] + dy;
    }
    d = maxf(d, 5.0f);
    q = (l1 * l1 - l2 * l2 + d * d) / (2.0f * d);
    k = sqrtfx(maxf(0.0f, l1 * l1 - q * q)) * (hind ? -1.0f : 1.0f);
    kx = h[0] + dx / d * q + dy / d * k;
    ky = h[1] + dy / d * q - dx / d * k;
    px = 0.55f - 1.35f * fold;                   /* the pastern's way */
    py = 0.84f - 0.35f * fold;
    r = rsqrtf(px * px + py * py);
    px *= r;
    py *= r;
    c[0] = h[0]; c[1] = h[1];
    c[2] = lerpf(h[0], kx, 0.55f) + (hind ? 1.5f : 0.5f) * s; c[3] = lerpf(h[1], ky, 0.55f);
    c[4] = kx; c[5] = ky;
    c[6] = lerpf(kx, f[0], 0.5f); c[7] = lerpf(ky, f[1], 0.5f);
    c[8] = f[0]; c[9] = f[1];
    c[10] = f[0] + px * 6.5f * s; c[11] = f[1] + py * 6.5f * s;
    w[0] = (hind ? 27.0f : 17.0f) * s; w[1] = (hind ? 14.5f : 11.0f) * s; w[2] = (hind ? 8.6f : 7.6f) * s * big;
    w[3] = 5.2f * s * big; w[4] = 6.6f * s * big; w[5] = 5.4f * s * big;
    tube(c, w, 6, 3, p->y - 4.0f * s, hi, p->y + 34.0f * s, lo);
    if (kind == 1 || kind == 4 || kind == 6 || (kind == 2 && hind)) {        /* white socks; the shire's are feathered */
        f32 z = far ? 206.0f : 226.0f;
        c[6] = lerpf(kx, f[0], kind == 6 ? 0.4f : 0.62f); c[7] = lerpf(ky, f[1], kind == 6 ? 0.4f : 0.62f);
        w[3] = 5.6f * s * big; w[4] = (kind == 6 ? 12.0f : 7.0f) * s; w[5] = (kind == 6 ? 15.0f : 6.0f) * s;
        tube(c + 6, w + 3, 3, 3, f[1] - 8.0f * s, z, f[1] + 6.0f * s, z - 2.0f);
    }
    for (i = 0; i < 2; i++) {                    /* hoof */
        c[2 * i] = f[0] + px * (6.0f + 5.5f * (f32)i) * s;
        c[2 * i + 1] = f[1] + py * (6.0f + 5.5f * (f32)i) * s;
    }
    w[0] = 6.0f * s * big; w[1] = 9.0f * s * big;
    tube(c, w, 2, 2, 0.0f, 110.0f, 1.0f, 110.0f);
}

/* a lock of mane or tail: streams back as she goes, waved by TONE */
static APART void lock(const Pose *p, f32 x, f32 y, f32 dx, f32 dy, f32 len, f32 wave, f32 seed, f32 wd, f32 lev)
{
    static const f32 W[5] = {0.75f, 1.0f, 0.85f, 0.55f, 0.08f};
    f32 xy[10], w[5], r = rsqrtf(dx * dx + dy * dy + 0.001f), fall = 0.42f * (1.0f - 0.75f * H.sp);
    int i;
    dx *= r;
    dy *= r;
    for (i = 0; i < 5; i++) {
        f32 u = (f32)i * 0.25f, o = (sin_turns(H.tw * 1.3f - u * 0.9f + seed) * 0.8f + sin_turns(u * 1.6f + seed * 3.0f) * 0.5f) * wave * u;
        at(p, x + dx * len * u - dy * o, y + dy * len * u + dx * o + len * fall * u * u, xy + 2 * i);
        w[i] = wd * W[i] * p->s;
    }
    tube(xy, w, 5, 3, xy[1], lev, xy[9] + 0.5f, lev - 9.0f);
}

static APART void horse(const Pose *pp, const Vis *vis, f32 ph, int kind)
{
    /* her outline from the tail over her back: these, then the neck, the head and the breast (below) */
    static const int8_t BACK[12] = {-48, -8, -40, -17, -26, -20, -9, -15, 7, -15, 18, -20};
    static const int8_t HEAD[18] = {5, -5, 15, 2, 25, 9, 31, 14, 30, 20, 24, 21, 15, 15, 7, 15, -1, 11};
    static const int8_t BELLY[20] = {40, -6, 42, 4, 36, 13, 24, 16, 8, 17, -10, 15, -25, 8, -35, 10, -45, 8, -50, 0};
    Pose p = *pp, hd;
    f32 st = 25.0f * sqrtfx(H.sp), s = p.s, o[2], q[2], c[60], w[6], nk, px, py, tuck, len, wave, top, bot, dark = INK(kind == 1 || kind == 2 || kind == 4 || kind == 5 ? 108.0f : kind == 3 ? 62.0f : 2.0f);
    int i, n = 0;
    tuck = sat(H.jump * 0.05f) * (kind == 7 ? 0.5f : 1.0f);
    nk = H.nod * 0.12f + (H.sp > 0.05f ? sin_turns(ph + 0.35f) * 4.0f * H.sp : sin_turns(vis->t * 0.17f) * 2.0f);
    len = lerpf(13.0f, 40.0f, vis->k[1]);
    wave = lerpf(12.0f, 2.0f, vis->k[2]);
    px = 54.0f - nk * 0.4f;                      /* the poll, at the top of her neck */
    py = -47.0f + nk;
    hd = p;                                      /* the head turns about it */
    at(&p, px, py, o);
    hd.x = o[0];
    hd.y = o[1];
    {
        f32 t = (nk * 0.6f + 1.5f) * 0.01f;
        hd.c = p.c * cos_turns(t) - p.sn * sin_turns(t);
        hd.sn = p.sn * cos_turns(t) + p.c * sin_turns(t);
    }

    leg(&p, -31.0f, 3.0f, ph, st, tuck, 1, kind, 1);                  /* the far side's legs: a canter, three beats and a float */
    leg(&p, 25.0f, 6.0f, ph - 0.30f, st, tuck, 0, kind, 1);
    for (i = 0; i < 7; i++)                      /* tail */
        lock(&p, -46.0f, -11.0f + (f32)i * 0.9f, -1.0f, 1.15f - 0.13f * (f32)i - 0.85f * H.sp, len * 1.2f + 14.0f + (f32)(i % 3) * 5.0f, wave, (f32)i * 0.06f, 7.0f, (i & 1) ? 236.0f : 217.0f);
    if (kind == 7) {                             /* the far wing */
        f32 b = sin_turns(H.flap - 0.04f);
        for (i = 0; i < 6; i++) {
            f32 t = 0.72f + 0.032f * (f32)i - 0.075f * b, l = (58.0f - 5.0f * (f32)i);
            f32 x = 12.0f - 3.0f * (f32)i;
            at(&p, x, -12.0f, c); at(&p, x + cos_turns(t) * l * 0.55f, -12.0f + sin_turns(t) * l * 0.55f, c + 2);
            at(&p, x + cos_turns(t - 0.025f) * l, -12.0f + sin_turns(t - 0.025f) * l, c + 4);
            w[0] = 6.0f; w[1] = 10.0f; w[2] = 2.0f;
            tube(c, w, 3, 3, 0.0f, 208.0f, 1.0f, 208.0f);
        }
    }
    {                                            /* the far ear */
        at(&hd, 4.0f, -3.0f, c); at(&hd, 6.5f, -9.0f, c + 2); at(&hd, 8.0f, -15.0f, c + 4);
        w[0] = 5.0f * s; w[1] = 5.0f * s; w[2] = 0.6f;
        tube(c, w, 3, 3, 0.0f, 126.0f, 1.0f, 126.0f);
    }

    for (i = 0; i < 6; i++, n++)
        at(&p, BACK[2 * i], BACK[2 * i + 1], c + 2 * n);
    at(&p, 29.0f, -31.0f + nk * 0.35f, c + 2 * n++);
    at(&p, 40.0f, -45.0f + nk * 0.75f, c + 2 * n++);
    at(&p, px - 4.0f, py - 4.0f, c + 2 * n++);
    for (i = 0; i < 9; i++, n++)
        at(&hd, HEAD[2 * i], HEAD[2 * i + 1], c + 2 * n);
    at(&p, 46.0f, -22.0f + nk * 0.4f, c + 2 * n++);
    for (i = 0; i < 10; i++, n++)
        at(&p, BELLY[2 * i], BELLY[2 * i + 1] * (kind == 6 && i > 1 ? 1.12f : 1.0f), c + 2 * n);
    top = p.y - 50.0f * s;
    bot = p.y + 18.0f * s;
    curve(c, n, 4, top, 186.0f, bot, 138.0f);
    leg(&p, -34.0f, 2.0f, ph - 0.27f, st, tuck, 1, kind, 0);          /* the near side's */
    leg(&p, 28.0f, 5.0f, ph - 0.55f, st, tuck, 0, kind, 0);

    {                                            /* light from above, and the shape of her under it */
        static const int8_t L[11][5] = {
            {-32, -9, 17, 12, 24}, {-6, -10, 26, 8, 20}, {27, -6, 13, 14, 20}, {38, -28, 11, 15, 15},
            {-4, 14, 32, 10, -26}, {-15, 3, 11, 17, -11}, {13, 4, 10, 16, -12}, {40, 6, 7, 11, -14}, {48, -20, 7, 12, -18},
            {-46, 4, 8, 14, -18}, {-33, 24, 8, 12, 10}};
        for (i = 0; i < 11; i++) {
            at(&p, L[i][0], L[i][1], o);
            tint(o[0], o[1], (f32)L[i][2] * s, (f32)L[i][3] * s, (f32)L[i][4], 108, 192);
        }
        at(&hd, 7.0f, 7.0f, o);
        tint(o[0], o[1], 8.0f * s, 8.0f * s, 16.0f, 108, 192);        /* cheek */
        at(&hd, 14.0f, 14.0f, o);
        tint(o[0], o[1], 7.0f * s, 5.0f * s, -20.0f, 108, 192);
        at(&hd, 28.0f, 17.0f, o);
        tint(o[0], o[1], 8.0f * s, 7.0f * s, -26.0f, 108, 192);       /* muzzle */
        if (kind == 5)                           /* a dapple grey */
            for (i = 0; i < 26; i++) {
                f32 a = fractf((f32)i * 0.7549f), b = fractf((f32)i * 0.5698f);
                at(&p, -45.0f + 78.0f * a, -13.0f + 23.0f * b, o);
                tint(o[0], o[1], 3.9f * s, 3.5f * s, 22.0f - 10.0f * a, 108, 192);
            }
    }
    if (kind == 4) {                             /* a paint horse: her patches */
        static const int8_t P1[16] = {-38, -14, -24, -17, -14, -8, -20, 2, -30, 5, -36, 0, -44, 3, -46, -6};
        static const int8_t P2[14] = {8, -12, 18, -15, 25, -6, 20, 6, 12, 11, 2, 7, 4, -3};
        for (i = 0; i < 8; i++) at(&p, P1[2 * i], P1[2 * i + 1], c + 2 * i);
        curve(c, 8, 4, p.y - 16.0f * s, 238.0f, p.y + 10.0f * s, 216.0f);
        for (i = 0; i < 7; i++) at(&p, P2[2 * i], P2[2 * i + 1], c + 2 * i);
        curve(c, 7, 4, p.y - 16.0f * s, 238.0f, p.y + 12.0f * s, 214.0f);
    }
    if (kind == 1 || kind == 2 || kind == 4 || kind == 6) {           /* a blaze down her nose */
        at(&hd, 8.0f, -0.5f, c); at(&hd, 17.0f, 5.5f, c + 2); at(&hd, 26.0f, 11.5f, c + 4);
        w[0] = 3.6f * s; w[1] = 2.4f * s; w[2] = 3.0f * s;
        tube(c, w, 3, 3, 0.0f, 238.0f, 1.0f, 238.0f);
    }
    at(&hd, -1.5f, -2.0f, c); at(&hd, -1.0f, -10.0f, c + 2); at(&hd, 1.5f, -17.0f, c + 4);                  /* the near ear */
    w[0] = 6.0f * s; w[1] = 6.0f * s; w[2] = 0.6f;
    tube(c, w, 3, 3, 0.0f, 172.0f, 1.0f, 172.0f);
    at(&hd, -0.6f, -5.0f, c); at(&hd, -0.4f, -9.5f, c + 2); at(&hd, 1.0f, -13.5f, c + 4);
    w[0] = 2.4f * s; w[1] = 2.6f * s; w[2] = 0.5f;
    tube(c, w, 3, 3, 0.0f, 124.0f, 1.0f, 124.0f);

    for (i = 0; i < 11; i++) {                   /* mane, from the withers up to between her ears */
        f32 u = (f32)i / 10.0f, mx, my;
        mx = lerpf(20.0f, px - 3.0f, u) - 4.0f * sin_turns(u * 0.5f);
        my = lerpf(-19.0f, py - 3.0f, u) + nk * 0.3f * sin_turns(u * 0.5f);
        lock(&p, mx, my, -0.75f - 0.3f * H.sp, 1.0f - 0.85f * H.sp, len * (0.62f + 0.22f * sin_turns(u * 0.5f)) + 5.0f, wave * 0.6f, u * 0.8f, 6.0f, i % 3 == 0 ? 216.0f : i % 3 == 1 ? 242.0f : 230.0f);
    }
    lock(&hd, 1.5f, -4.0f, 1.0f, 0.75f - 0.6f * H.sp, 10.0f + len * 0.12f, wave * 0.3f, 0.4f, 4.4f, 236.0f);
    if (kind == 0) {                             /* the horn */
        at(&hd, 8.0f, -3.0f, c); at(&hd, 24.0f, -32.0f, c + 2);
        w[0] = 5.6f * s; w[1] = 0.8f;
        tube(c, w, 2, 2, 0.0f, 249.0f, 1.0f, 249.0f);
        g_mode(G_PAINT);
        for (i = 1; i < 5; i++) {
            at(&hd, 8.0f + 3.1f * (f32)i - 2.4f, -3.0f - 5.6f * (f32)i - 0.4f, o);
            at(&hd, 8.0f + 3.1f * (f32)i + 2.2f, -3.0f - 5.6f * (f32)i + 1.6f, q);
            g_line(o[0], o[1], q[0], q[1], 0.9f, INK(214.0f));
        }
    }
    if (kind == 7) {                             /* the near wing: long feathers, then short ones over them */
        f32 b = sin_turns(H.flap);
        int m;
        for (m = 0; m < 2; m++)
            for (i = 0; i < 8 - 2 * m; i++) {
                f32 t = 0.665f + 0.034f * (f32)i - 0.085f * b * (1.0f - 0.07f * (f32)i), l = (m ? 36.0f : 68.0f) - (m ? 2.5f : 5.0f) * (f32)i;
                f32 x = 13.0f - 2.8f * (f32)i, y = -8.0f + 0.5f * (f32)i;
                at(&p, x, y, c); at(&p, x + cos_turns(t) * l * 0.55f, y + sin_turns(t) * l * 0.55f, c + 2);
                at(&p, x + cos_turns(t - 0.03f) * l, y + sin_turns(t - 0.03f) * l, c + 4);
                w[0] = 6.0f; w[1] = 10.5f; w[2] = 2.5f;
                tube(c, w, 3, 3, 0.0f, (i & 1 ? 228.0f : 244.0f) - 6.0f * (f32)m, 1.0f, (i & 1 ? 228.0f : 244.0f) - 6.0f * (f32)m);
            }
    }
    g_mode(G_PAINT);
    at(&hd, 10.0f, 4.0f, o);
    if (fractf(vis->t * 0.21f) > 0.035f) {       /* eye (she blinks) */
        g_disc(o[0], o[1], 2.7f * s, dark);
        g_disc(o[0] + 0.8f * s, o[1] - 0.9f * s, 0.9f * s, INK(250.0f));
    } else
        g_line(o[0] - 2.5f * s, o[1] + 0.5f, o[0] + 2.5f * s, o[1] + 0.5f, 1.3f, dark);
    at(&hd, 28.5f, 14.0f, o);
    g_disc(o[0], o[1], 1.2f * s, dark);     /* nostril, and a little smile */
    at(&hd, 23.0f, 17.6f, o);
    at(&hd, 28.5f, 18.4f, q);
    g_line(o[0], o[1], q[0], q[1], 0.9f, INK(110.0f));
}

/* a four-pointed sparkle */
static APART void star(f32 x, f32 y, f32 r, f32 lev)
{
    f32 k = r * 0.22f, xy[16] = {x, y - r, x + k, y - k, x + r, y, x + k, y + k, x, y + r, x - k, y + k, x - r, y, x - k, y - k};
    if (r > 0.7f)
        shape(xy, 8, 0.0f, lev, 1.0f, lev);
}

static APART void ball(f32 x, f32 y, f32 r, f32 a, f32 b)        /* a round thing with a clean edge */
{
    f32 c[16];
    int i;
    for (i = 0; i < 8; i++) {
        c[2 * i] = x + r * cos_turns((f32)i * 0.125f);
        c[2 * i + 1] = y + r * sin_turns((f32)i * 0.125f);
    }
    curve(c, 8, r > 8.0f ? 6 : 2, y - r, a, y + r, b);
}

/* a line of hills, dunes or cloud, scrolled by d; lit along its top */
static APART void ridge(f32 y, f32 h, f32 wd, f32 d, f32 a, f32 b, f32 depth)
{
    f32 *xy = sh_xy;
    int j;
    for (j = 0; j < 41; j++) {
        f32 x = (f32)j * 6.2f - 4.0f, u = (x + d) / wd;
        xy[2 * j] = x;
        xy[2 * j + 1] = y - h * (sin_turns(u) + 0.4f * sin_turns(u * 2.0f + 0.3f));
    }
    xy[82] = 246.0f; xy[83] = 198.0f;
    xy[84] = -4.0f; xy[85] = 198.0f;
    shape(xy, 43, y - h, a, y - h + depth, b);
}

static APART void puff(f32 x, f32 y, f32 s, f32 a, f32 b)        /* a cloud */
{
    f32 c[18] = {-30, 6, -26, -4, -14, -6, -6, -15, 8, -14, 14, -6, 26, -5, 31, 5, 0, 9};
    int i;
    for (i = 0; i < 9; i++) {
        c[2 * i] = x + c[2 * i] * s;
        c[2 * i + 1] = y + c[2 * i + 1] * s;
    }
    curve(c, 9, 4, y - 14.0f * s, a, y + 9.0f * s, b);
}

/* where she is */
static APART void place(int k, const Vis *vis)
{
    static const uint8_t SKY_A[8] = {5, 4, 4, 6, 6, 6, 2, 4}, SKY_B[8] = {54, 54, 57, 57, 56, 54, 44, 56};
    int i, j;
    f32 d = H.dist, x;
    sky(SKY_A[k], SKY_B[k], 176.0f, k == 7 ? FB_H : 197);
    g_mode(G_PAINT);
    if (k == 0 || k == 2 || k == 6 || k == 7)    /* stars */
        for (i = 0; i < 16; i++) {
            f32 h = fractf((f32)i * 0.618f), g = fractf((f32)i * 0.367f), tw = sat(0.5f + sin_turns(vis->t * 0.25f + h * 7.0f));
            f32 y = 8.0f + g * (k == 6 ? 120.0f : 74.0f);
            x = roll(h * 260.0f - d * 0.03f, 260.0f) - 10.0f;
            if (k < 6 || absf(x - 48.0f) + absf(y - 48.0f) > 32.0f)   /* (not inside the moon) */
                star(x, y, 1.2f + 2.6f * tw * h, 232.0f);
        }
    if (k == 0) {                                /* a rainbow, in all its colours */
        int y;
        for (y = 34; y < 176; y++) {
            uint8_t *p = &g_fb[y * FB_W];
            f32 dy = (f32)y - 208.0f, r0 = 138.0f, r1 = 172.0f, e = sqrtfx(r1 * r1 - dy * dy), in = r0 * r0 - dy * dy;
            int xa, xb = in > 0.0f ? (int)sqrtfx(in) : 0, m;
            xa = imin((int)e, 119);
            for (m = xb; m <= xa; m++) {
                int v = 62 + (int)((sqrtfx((f32)(m * m) + dy * dy) - r0) * (38.0f / 34.0f));
                if (v < 62 || v > 100 || ((m + y) & 1 && (v < 65 || v > 97)))
                    continue;
                p[120 + m] = p[120 - m] = (uint8_t)v;
            }
        }
    }
    if (k == 1 || k == 3 || k == 4) {            /* the sun, its glow in the sky */
        f32 r = k == 3 ? 30.0f : 17.0f, y = k == 3 ? 62.0f : 46.0f;
        tint(50.0f, y, r * 3.2f, r * 3.2f, 44.0f, 0, 58);
        ball(50.0f, y, r, 250.0f, 236.0f);
    }
    if (k == 2) {                                /* the sun going down */
        tint(176.0f, 158.0f, 120.0f, 70.0f, 30.0f, 0, 58);
        ball(176.0f, 152.0f, 25.0f, 246.0f, 222.0f);
    }
    if (k == 6 || k == 7) {                      /* the moon */
        f32 c[24];
        tint(48.0f, 48.0f, 58.0f, 58.0f, 30.0f, 0, 58);
        for (i = 0; i < 12; i++) {
            f32 t = i < 7 ? 0.10f + 0.65f * (f32)i / 6.0f : 0.0f, u = (f32)(i - 6) / 6.0f, a;
            if (i < 7) { c[2 * i] = 48.0f + 21.0f * cos_turns(t); c[2 * i + 1] = 48.0f + 21.0f * sin_turns(t); }
            else { a = 0.72f - 0.59f * u; c[2 * i] = 55.0f + 16.5f * cos_turns(a); c[2 * i + 1] = 43.0f + 16.5f * sin_turns(a); }
        }
        curve(c, 12, 4, 27.0f, 249.0f, 69.0f, 228.0f);
    }
    if (k == 1)
        for (i = 0; i < 3; i++)
            puff(roll((f32)i * 113.0f - d * 0.05f + vis->t * 2.0f, 340.0f) - 50.0f, 34.0f + 26.0f * (f32)(i & 1), 0.7f + 0.2f * (f32)i, 246.0f, 226.0f);
    if (k == 2 || k == 3)                        /* long evening clouds */
        for (i = 0; i < 4; i++) {
            f32 c[6], w[3] = {0.5f, 5.0f, 0.5f};
            x = roll((f32)i * 97.0f - d * 0.04f, 380.0f) - 80.0f;
            c[0] = x - 44.0f; c[2] = x; c[4] = x + 48.0f;
            c[1] = c[3] = c[5] = (k == 3 ? 102.0f : 46.0f) + (k == 3 ? 13.0f : 17.0f) * (f32)i;
            tube(c, w, 3, 4, 0.0f, 58.0f, 1.0f, 58.0f);
        }
    if (k == 5) {                                /* a mountain with snow on it */
        f32 m[14] = {-40, 184, 20, 118, 58, 66, 78, 52, 98, 64, 140, 116, 212, 184}, c[22] = {41, 88, 58, 66, 78, 52, 98, 64, 119, 90, 108, 84, 100, 93, 90, 82, 78, 95, 66, 82, 55, 95};
        shape(m, 7, 52.0f, 80.0f, 180.0f, 70.0f);
        shape(c, 11, 52.0f, 100.0f, 95.0f, 94.0f);
    }
    if (k == 4)                                  /* mesas */
        for (i = 0; i < 3; i++) {
            f32 m[16], h = 40.0f + 16.0f * (f32)(i & 1);
            static const int8_t M[16] = {-52, 0, -36, 45, -30, 50, -28, 100, 26, 100, 29, 55, 36, 45, 54, 0};
            x = roll((f32)i * 128.0f - d * 0.10f, 384.0f) - 60.0f;
            for (j = 0; j < 8; j++) {
                m[2 * j] = x + (f32)M[2 * j];
                m[2 * j + 1] = 178.0f - h * 0.01f * (f32)M[2 * j + 1];
            }
            shape(m, 8, 178.0f - h, 100.0f, 178.0f, 88.0f);
        }
    if (k == 0) {
        ridge(166.0f, 7.0f, 210.0f, d * 0.12f, 34.0f, 22.0f, 40.0f);
        ridge(180.0f, 6.0f, 150.0f, d * 0.3f, 20.0f, 10.0f, 40.0f);
    } else if (k == 7) {
        for (i = 0; i < 5; i++)
            puff(roll((f32)i * 74.0f - d * 0.25f, 370.0f) - 60.0f, 186.0f + 6.0f * (f32)(i & 1), 1.1f, 88.0f, 70.0f);
        for (i = 0; i < 5; i++)
            puff(roll((f32)i * 80.0f - d * 0.6f, 400.0f) - 70.0f, 216.0f + 7.0f * (f32)(i & 1), 1.7f, 100.0f, 80.0f);
    } else {
        f32 h = k == 3 ? 12.0f : 7.0f;
        ridge(162.0f, h, 210.0f, d * 0.12f, k == 3 ? 92.0f : k == 4 ? 90.0f : 84.0f, k == 4 ? 88.0f : 74.0f, 40.0f);
        ridge(180.0f, h * 0.8f, 150.0f, d * 0.3f, k == 3 ? 98.0f : k == 4 ? 96.0f : 90.0f, k == 4 ? 89.0f : 78.0f, 40.0f);
    }
    if (k == 4)                                  /* cactuses */
        for (i = 0; i < 2; i++) {
            f32 a = INK(74.0f), b = INK(66.0f);
            x = roll((f32)i * 170.0f - d * 0.3f, 340.0f) - 40.0f;
            for (j = 0; j < 2; j++) {            /* (its dark side, then the lit one a little to the left) */
                f32 q = j ? a : b, z = j ? 1.5f : 0.0f, w = j ? 3.5f : 0.0f;
                g_line(x - z, 196.0f, x - z, 130.0f, 12.0f - w, q);
                g_line(x - z, 168.0f, x - 19.0f - z, 168.0f, 8.0f - w, q);
                g_line(x - 19.0f - z, 168.0f, x - 19.0f - z, 148.0f, 8.0f - w, q);
                g_line(x + 19.0f - z, 158.0f, x + 19.0f - z, 138.0f, 8.0f - w, q);
                g_line(x - z, 158.0f, x + 19.0f - z, 158.0f, 8.0f - w, q);
            }
        }
    if (k != 7) {                                /* the ground she runs on */
        f32 g[8] = {-2, 196, 242, 196, 242, 242, -2, 242};
        f32 a = k == 0 ? 12.0f : k == 4 ? 94.0f : k == 5 ? 98.0f : k == 3 ? 90.0f : 82.0f, b = k == 0 ? 2.0f : k == 4 ? 88.0f : k == 5 ? 84.0f : 63.0f;
        shape(g, 4, 196.0f, a, 240.0f, b);
    }
}

static APART void grass(int k, const Vis *vis, f32 h, int front)
{
    int i;
    f32 lev = k == 0 ? 26.0f : k == 3 ? 72.0f : k == 4 ? 72.0f : k == 5 ? 76.0f : 90.0f;
    if (k == 7)
        return;
    for (i = front; i < 44; i += k == 5 ? 6 : 2) {
        f32 r = fractf((f32)i * 0.618f), x = roll((f32)i * 5.9f + r * 5.0f - H.dist * (front ? 1.0f : 0.85f), 260.0f) - 10.0f;
        f32 l = (5.0f + h * 44.0f) * (0.55f + 0.55f * r), b = (sin_turns(vis->t * 0.3f + r) * 2.0f + 3.0f - 7.0f * H.sp) * (0.35f + h), y = front ? GROUND + 13.0f : GROUND + 1.0f;
        f32 c[6] = {x, y, x + b * 0.35f, y - l * 0.55f, x + b * 1.5f, y - l}, w[3] = {3.4f, 2.4f, 0.4f};
        tube(c, w, 3, 2, y - l, lev + 9.0f, y, lev - 6.0f);
        if (k <= 1 && i % 6 == front) {          /* flowers */
            int j;
            for (j = 0; j < 5; j++)
                g_disc(c[4] + 2.7f * cos_turns((f32)j * 0.2f + r), c[5] - 1.0f + 2.7f * sin_turns((f32)j * 0.2f + r), 1.8f, INK(i % 4 < 2 ? 246.0f : 216.0f));
            g_disc(c[4], c[5] - 1.0f, 1.4f, INK(k ? 170.0f : 88.0f));
        }
    }
}

static APART void fence(f32 x)
{
    int i;
    for (i = 0; i < 2; i++) {
        f32 z = i ? 1.2f : 0.0f, a = INK(i ? 236.0f : 210.0f), w = i ? 2.4f : 0.0f;
        g_line(x - z, GROUND + 8.0f, x - z, GROUND - 26.0f, 5.0f - w, a);
        g_line(x + 18.0f - z, GROUND + 8.0f, x + 18.0f - z, GROUND - 26.0f, 5.0f - w, a);
        g_line(x - 6.0f, GROUND - 19.0f - z, x + 24.0f, GROUND - 19.0f - z, 4.5f - w, a);
        g_line(x - 6.0f, GROUND - 7.0f - z, x + 24.0f, GROUND - 7.0f - z, 4.5f - w, a);
    }
}

static SMALL void twang_draw(const Vis *vis)
{
    f32 dt = vis->dt, want = 0.0f, sway, hz;
    int i, gates = 0, k = vis->algo & 7;
    Pose p;
    if (vis->fresh) {
        H.seen = vis->notes;
        H.sp = H.jump = H.jumpv = H.nod = H.nodv = 0.0f;
        H.fence = -100.0f;
        for (i = 0; i < NNOTES; i++)
            H.fl[i].t = 1.0f;
    }
    for (i = 0; i < NVOICE; i++)
        if (vis->v[i].on) {
            gates += vis->v[i].gate;
            want = maxf(want, vis->v[i].gate ? 0.75f : sat(vis->v[i].env) * 0.35f);
        }
    if (vis->notes != H.seen) {                  /* a note: off she goes, with a toss of the head and a note in the air */
        H.seen = vis->notes;
        H.sp = minf(1.0f, H.sp + 0.34f);
        H.nodv -= 90.0f;
        H.fl[H.nfl].x = 212.0f;
        H.fl[H.nfl].y = 88.0f - clampf((vis->last_pitch - 60.0f) * 1.6f, -30.0f, 40.0f);
        H.fl[H.nfl].t = 0.0f;
        H.nfl = (H.nfl + 1) % NNOTES;
    }
    if (H.sp < want) H.sp = minf(want, H.sp + dt * 2.0f);
    else H.sp = maxf(want, H.sp - dt * 0.45f);
    if (H.sp < 0.03f) H.sp = 0.0f;
    if (gates >= 3 && !H.chord && H.jump <= 0.0f && k != 7) {        /* a chord: over the fence */
        H.jumpv = 165.0f;
        H.leap = 1;
        H.fence = 182.0f;
        H.sp = 1.0f;
    }
    H.chord = gates >= 3;
    if (H.jumpv != 0.0f || H.jump > 0.0f) {
        H.jump += H.jumpv * dt;
        H.jumpv -= 400.0f * dt;
        if (H.jump <= 0.0f) H.jump = H.jumpv = 0.0f;
    }
    hz = H.sp > 0.0f ? 0.7f + 1.2f * H.sp : 0.0f;
    H.ph = fractf(H.ph + dt * hz * (H.jump > 0.0f ? 0.35f : 1.0f));
    H.dist = roll(H.dist + dt * 190.0f * H.sp, 1190700.0f);
    H.tw = fractf((H.tw + dt * (0.35f + 1.1f * H.sp)) * 0.1f) * 10.0f;
    H.flap = fractf(H.flap + dt * (0.5f + 1.5f * H.sp));
    H.fence -= dt * 175.0f;
    spring_z(&H.nod, &H.nodv, 0.0f, 13.0f, 0.4f, dt);

    g_dim(1.0f);                                 /* (the name's dimming is in the palette) */
    place(k, vis);
    grass(k, vis, vis->k[0], 0);
    p.s = k == 6 ? 1.12f : (k == 2 ? 0.98f : 1.05f);
    p.x = k == 2 ? 84.0f : 106.0f;
    if (k != 7) {                                /* her shadow */
        f32 z = 1.0f - 0.35f * sat(H.jump * 0.03f), a = INK(k == 0 ? 3.0f : k == 4 ? 84.0f : k == 5 ? 78.0f : 66.0f);
        g_ellipse(p.x + 2.0f, GROUND + 4.0f, 52.0f * z * p.s, 4.0f * z, 0.0f, a);
        if (k == 2) g_ellipse(187.0f, GROUND + 4.0f, 26.0f * z, 2.5f * z, 0.0f, a);
    }
    if (H.fence > -30.0f && H.leap)
        fence(H.fence);
    p.y = GROUND - 65.0f * p.s - H.jump + (H.jump > 0.0f ? 0.0f : 3.5f * H.sp * sin_turns(H.ph + 0.45f));
    if (k == 7)
        p.y -= 12.0f + 6.0f * sin_turns(vis->t * 0.35f) - 3.0f * sin_turns(H.flap);
    sway = (H.jump > 0.0f ? -H.jumpv * 0.00030f : 0.016f * H.sp * sin_turns(H.ph + 0.7f)) + vis->k[3] * 0.003f * sin_turns(vis->t * 11.0f);
    p.c = cos_turns(sway);
    p.sn = sin_turns(sway);
    horse(&p, vis, H.ph, k);
    if (k == 2) {                                /* her foal, half a stride ahead */
        Pose f = p;
        f.s = 0.5f;
        f.x = 186.0f;
        f.y = GROUND - 65.0f * f.s - H.jump * 0.8f + (H.jump > 0.0f ? 0.0f : 2.5f * H.sp * sin_turns(H.ph + 0.95f));
        horse(&f, vis, H.ph + 0.5f, 3);
    }
    grass(k, vis, vis->k[0], 1);

    if (vis->k[3] > 0.02f && (H.sp > 0.05f || k == 7))              /* BUZZ: what her hooves throw up */
        for (i = 0; i < 16; i++) {
            f32 r = fractf((f32)i * 0.618f), t = fractf(H.dist * 0.012f + r), z = fractf(r * 7.3f + 0.2f);
            f32 x = p.x - 20.0f + 50.0f * z - 110.0f * t, y = GROUND + 2.0f - (14.0f + 46.0f * z) * sin_turns(t * 0.5f), b = vis->k[3] * (1.0f - t);
            if (i & 1) g_disc(x, y, 7.0f * b, INK(k == 0 ? 50.0f : 97.0f));
            else star(x, y, 1.0f + 6.0f * b, 244.0f);
        }
    if (k == 0 || k == 7)                        /* a little magic behind her */
        for (i = 0; i < 12; i++) {
            f32 r = fractf((f32)i * 0.618f), t = fractf(H.dist * 0.004f + vis->t * 0.12f + r);
            star(66.0f - 90.0f * t, p.y - 6.0f + 60.0f * (r - 0.5f) + 12.0f * sin_turns(t + r), (3.0f + 4.0f * H.sp) * (1.0f - t) * sat(t * 6.0f), i & 1 ? 250.0f : 222.0f);
        }
    if (k == 6)                                  /* fireflies */
        for (i = 0; i < 9; i++) {
            f32 h = fractf((f32)i * 0.618f), g = sat(sin_turns(vis->t * 0.3f + h * 5.0f));
            f32 x = roll(h * 777.0f - H.dist * 0.7f + 9.0f * sin_turns(vis->t * 0.11f + h), 260.0f) - 10.0f, y = 158.0f + 40.0f * fractf(h * 7.7f) + 5.0f * sin_turns(vis->t * 0.17f + h);
            star(x, y, 4.5f * g, 246.0f);
        }
    if (k == 5)                                  /* blossom on the wind */
        for (i = 0; i < 16; i++) {
            f32 h = fractf((f32)i * 0.618f), t = fractf(vis->t * 0.07f + h), a = vis->t * 0.4f + h * 3.0f, x = roll(h * 700.0f - H.dist * 0.5f + 14.0f * sin_turns(t * 2.0f), 260.0f) - 10.0f;
            f32 c[4] = {x - 2.6f * cos_turns(a), t * 214.0f - 1.6f * sin_turns(a), x + 2.6f * cos_turns(a), t * 214.0f + 1.6f * sin_turns(a)}, w[2] = {3.0f, 2.2f};
            tube(c, w, 2, 2, 0.0f, 210.0f, 1.0f, 210.0f);
        }

    for (i = 0; i < NNOTES; i++)
        if (H.fl[i].t < 1.0f) {                  /* the notes she sings */
            f32 t = H.fl[i].t += dt * 0.65f, z = minf(1.0f, 2.2f * (1.0f - sat(t))), x = H.fl[i].x - 22.0f * t + 5.0f * sin_turns(t * 1.5f), y = H.fl[i].y - 38.0f * t;
            if (z < 0.15f) continue;
            ball(x, y, 4.4f * z, 248.0f, 248.0f);
            {
                f32 c[8] = {x + 3.4f * z, y, x + 3.4f * z, y - 17.0f * z, x + 5.5f * z, y - 15.5f * z, x + 10.5f * z, y - 9.0f * z}, w[2] = {2.2f * z, 2.2f * z}, w2[2] = {4.6f * z, 1.6f * z};
                tube(c, w, 2, 1, 0.0f, 248.0f, 1.0f, 248.0f);
                c[0] = x + 3.4f * z; c[1] = y - 15.5f * z; c[2] = c[6]; c[3] = c[7];
                tube(c, w2, 2, 1, 0.0f, 248.0f, 1.0f, 248.0f);
            }
        }
    g_mode(G_MAX);
}

/* her colours, a scene a row: at the levels 0 28 58, 62 75 88 100, 108 150 192, 204 255 (ui.c, build_palette) */
static const uint8_t pony_pal[8][12][3] = {
    {{8,5,34},{54,26,104},{206,92,150}, {146,104,232},{84,196,206},{250,222,116},{250,112,112}, {112,88,168},{204,186,236},{252,246,255}, {255,120,186},{255,232,244}},
    {{22,74,140},{70,150,206},{186,224,226}, {14,56,38},{38,106,52},{92,156,60},{168,206,92}, {70,28,16},{162,76,34},{236,152,84}, {240,186,104},{255,248,222}},
    {{16,18,62},{104,54,118},{255,156,92}, {24,20,44},{58,38,66},{104,64,80},{170,104,90}, {56,26,26},{136,72,48},{226,158,104}, {255,196,120},{255,244,218}},
    {{70,20,70},{190,62,70},{255,178,96}, {84,30,50},{140,54,54},{204,96,60},{248,166,96}, {92,66,86},{196,170,170},{255,244,230}, {255,210,140},{255,250,232}},
    {{22,66,104},{76,146,156},{250,212,144}, {14,48,40},{52,116,72},{134,50,36},{224,120,70}, {76,38,20},{172,102,46},{240,184,108}, {226,196,160},{255,248,232}},
    {{34,44,100},{112,130,192},{248,200,212}, {46,58,112},{92,110,166},{172,188,224},{244,248,255}, {40,42,62},{118,122,148},{212,216,232}, {255,140,176},{255,244,248}},
    {{3,6,26},{14,32,82},{52,96,152}, {5,16,28},{12,38,46},{26,66,66},{66,116,100}, {20,20,42},{62,70,114},{150,170,218}, {186,200,232},{255,252,228}},
    {{20,14,72},{84,70,172},{252,176,196}, {128,96,180},{186,136,200},{244,190,212},{255,240,240}, {118,108,172},{212,208,242},{255,255,255}, {255,204,124},{255,248,226}},
};

const InstDef inst_twang = {
    "PONY",
    {255, 196, 60},
    {"DAMP", "PICK", "TONE", "BUZZ"},
    {"HARP", "NYLON", "TWELVE", "SITAR", "BANJO", "KOTO", "BASS", "BOW"},
    {{25, 35, 45, 0}, 0, {0, 50, 100, 38}, {0, 55, 0, 0}, {14, 3, 22, 50}, {0, 3, 1, 60}, {0, 0, 0}},
    0.3f,
    twang_block, twang_note, twang_render, twang_post, twang_draw,
    .pal = pony_pal,
};
