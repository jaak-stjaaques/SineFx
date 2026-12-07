/* SPDX-License-Identifier: GPL-3.0-only */
/* SINEFX's sound: everything here runs in the audio interrupt (or is set up for it by the main loop).
 *
 *   THE SINES     four sine voices, one envelope each. Nothing else: the sound is made by what comes after.
 *   THE CHAIN     fourteen effects IN SERIES. FX rolls them: a new order and new settings for every one of them.
 *                 Nobody edits an effect: the roll is the sound design. Some land almost dry, so each roll is
 *                 clearly another sound.
 *   THE WASP      a 12 dB state-variable filter after the whole chain, in the manner of the Doepfer A-124: low,
 *                 band, high pass and notch in one morph, and its CMOS-inverter dirt (soft clipping inside the loop).
 *   THE LEVEL     every roll comes out about as loud as the one before: a test tone measures the new chain when it is
 *                 rolled (makeup), a leveler settles it in the first moment of sound, a limiter keeps the peaks.
 *
 * The chain and the Wasp run at half the rate, 22.05 kHz, 16 bits in their memories (the FM-1's processor and its
 * pool get a break), and are drawn back up to 44.1 kHz in straight lines.
 * Every number is an integer (no FPU): pitches in 1/256 semitone (Q8), levels Q15 (32768 = 1.0), envelopes Q24.
 * The control rate is a block of 16 frames (8 at the half rate). */
#include "sinefx_tables.h"

#define SUB 16u
#define HB 8u                                   /* half-rate samples a block */
#define Q15 32767
#define ENV_ONE (1 << 24)
#define VOICES 4u
#define NFX 14u
#define VOICE_AMP 9830                          /* one voice at its loudest, Q15 (0.30) */
#define INC_HZ2 194783u                         /* 2^32 / 22050: a phase step a half-rate sample, per Hz */

#ifdef DINGHY_HOST
#define POOL
#else
#define POOL __attribute__((section(".pool")))
#endif

static inline int32_t sinq(uint32_t ph)         /* 2^32 a cycle -> -32767..32767 */
{
    uint32_t i = ph >> 22, f = (ph >> 6) & 0xFFFFu;
    int32_t a = sine1k[i], b = sine1k[i + 1u];
    return a + (((b - a) * (int32_t)f) >> 16);
}
static inline int32_t cosq(uint32_t ph) { return sinq(ph + 0x40000000u); }
static inline int32_t clampi(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : v > hi ? hi : v; }
static inline int32_t mul15(int32_t a, int32_t b) { return (int32_t)(((int64_t)a * b) >> 15); }
static inline int32_t softq(int32_t v)          /* tanh-like, Q15 in (+-4.0 = +-131072) -> Q15 out (+-32767) */
{
    v = clampi(v, -131072, 131071) + 131072;
    uint32_t i = (uint32_t)v >> 8, f = (uint32_t)v & 255u;
    int32_t a = soft_tab[i], b = soft_tab[i + 1u];
    return a + (((b - a) * (int32_t)f) >> 8);
}
static uint32_t rnd_next(uint32_t *s) { *s = *s * 1664525u + 1013904223u; return *s >> 16; }   /* 0..65535 */
static uint32_t isqrt32(uint32_t v)
{
    uint32_t r = 0, b = 1u << 30;
    while (b > v) b >>= 2;
    while (b) { if (v >= r + b) { v -= r + b; r = (r >> 1) + b; } else r >>= 1; b >>= 2; }
    return r;
}

static uint32_t pitch_inc(int32_t p)            /* a pitch (Q8 semitones) -> the phase step a 44.1 kHz frame */
{
    p = clampi(p, 0, 135 * 256);
    uint32_t oct = (uint32_t)p / 3072u, r = (uint32_t)p - oct * 3072u, i = r >> 2, f = r & 3u;
    uint32_t a = exp2_q30[i], ratio = a + (((exp2_q30[i + 1u] - a) * f) >> 2);
    return (uint32_t)(((uint64_t)INC_NOTE0 * ratio) >> 30) << oct;
}

/* ================================================================================================ the chain */
enum { FX_FOLD, FX_DRIVE, FX_SUB, FX_RING, FX_SHIFT, FX_CRUSH, FX_VOWEL, FX_PHASER, FX_CHORUS, FX_FLANGE, FX_SLICE,
       FX_TAPE, FX_REVERSE, FX_VERB };
static const char *const fx_names[NFX] = {"FOLD", "DRIVE", "SUB", "RING", "SHIFT", "CRUSH", "VOWEL", "PHASER",
                                          "CHORUS", "FLANGE", "SLICE", "TAPE", "REVERSE", "VERB"};
enum { FAM_TONE, FAM_ODD, FAM_MOVE, FAM_SPACE };   /* (the screen's colours) */
static const uint8_t fx_family[NFX] = {FAM_TONE, FAM_TONE, FAM_TONE, FAM_TONE, FAM_ODD, FAM_ODD, FAM_ODD,
                                       FAM_MOVE, FAM_MOVE, FAM_MOVE, FAM_MOVE, FAM_SPACE, FAM_SPACE, FAM_SPACE};

typedef struct {
    uint8_t amount;                             /* 0..100: how strongly it was rolled (the screen's bar) */
    uint8_t pad;
    int16_t mix;                                /* Q15 dry / wet */
    int32_t p[6];                               /* its settings, meaning by effect (fx_roll) */
} fxset_t;

typedef struct {                                /* one roll: everything that brings a sound back (HISTORY, SAVE) */
    uint8_t order[NFX];                         /* the chain, first to last: effect ids */
    int16_t makeup_q12;                         /* the test tone's gain */
    fxset_t fx[NFX];                            /* by effect id */
} roll_t;

typedef struct { int32_t s[36]; } fxst_t;       /* an effect's running state (filters, phases, flip-flops) */

typedef struct {                                /* what an effect works out once a block */
    int32_t a, b, c, d;
    int32_t f[3];
    uint32_t u;
} fxblk_t;

/* the memories (16 bits, half rate), in the pool */
#define CHORUS_N 1024u
#define FLANGE_N 256u
#define TAPE_N 32768u                           /* 1.49 s */
#define REV_N 16384u                            /* 0.74 s */
static const uint16_t verb_len[6] = {557, 691, 809, 947, 113, 173};   /* four lines, two all-passes (samples) */
#define VERB_N 1024u                            /* each line's memory: one write position for all six */
static int16_t chorus_buf[CHORUS_N] POOL, flange_buf[FLANGE_N] POOL, tape_buf[TAPE_N] POOL, rev_buf[REV_N] POOL;
static int16_t verb_buf[6][VERB_N] POOL;
static uint32_t chorus_w, flange_w, tape_w, rev_w, verb_w;

static inline void ring_push(int16_t *b, uint32_t mask, uint32_t *w, int32_t x)
{
    b[*w & mask] = (int16_t)clampi(x >> 1, -32767, 32767);   /* (stored at half: +-2.0 of headroom) */
    *w = (*w + 1u) & mask;
}
static inline int32_t ring_read(const int16_t *b, uint32_t mask, uint32_t w, int32_t d_q8)   /* d >= 1 sample back */
{
    uint32_t di = (uint32_t)d_q8 >> 8;
    int32_t fr = d_q8 & 255;
    int32_t a = b[(w - di) & mask], c = b[(w - di - 1u) & mask];
    return (a + (((c - a) * fr) >> 8)) * 2;
}
static inline int32_t line_tap(uint32_t k)      /* the reverb's lines: their length back */
{
    return verb_buf[k][(verb_w - verb_len[k]) & (VERB_N - 1u)] * 2;
}
static inline void line_put(uint32_t k, int32_t x)   /* (then verb_w moves on, once for all six) */
{
    verb_buf[k][verb_w & (VERB_N - 1u)] = (int16_t)clampi(x >> 1, -32767, 32767);
}

static void chain_clear(void)                   /* a new roll starts clean: no echo of the old sound */
{
    for (uint32_t i = 0; i < CHORUS_N; i++) chorus_buf[i] = 0;
    for (uint32_t i = 0; i < FLANGE_N; i++) flange_buf[i] = 0;
    for (uint32_t i = 0; i < TAPE_N; i++) tape_buf[i] = 0;
    for (uint32_t i = 0; i < REV_N; i++) rev_buf[i] = 0;
    for (uint32_t k = 0; k < 6u; k++) for (uint32_t i = 0; i < VERB_N; i++) verb_buf[k][i] = 0;
    verb_w = 0;
}

/* ---- the roll: new settings for one effect. WILD (0..100) widens the dice. */
static const int16_t ring_ratio_q12[] = {2048, 4096, 6144, 8192, 12288, 1024, 4125, 8233, 11305, 14459, 22118, 2908};
static const uint16_t vowel_hz[5][2] = {{800, 1150}, {400, 1700}, {300, 2200}, {450, 800}, {330, 650}};   /* A E I O U */
static const uint16_t tape_beats_q8[] = {64, 96, 128, 192, 85, 171};   /* 1/16, 3/32, 1/8, 3/16, 1/12, 1/6 bar */
static const uint8_t slice_div[] = {1, 2, 2, 4};   /* in 32nds: 1/32, 1/16, 1/16, 1/8 */
#define RQ(s) ((int32_t)rnd_next(s) >> 1)       /* a random number 0..32767 (Q15 0..1) */

static int32_t pow_q15(int32_t r, int32_t e_q8)  /* r^e for r in Q15 0..1, e 0.5..1.6: in exponent steps (close enough) */
{
    /* r^e = 2^(e log2 r): log2 from the top bit and a straight line inside the octave */
    if (r <= 0) return 0;
    int32_t lg = 0, v = r;                      /* log2(r / 32768), Q8 (negative) */
    while (v < 16384) { v <<= 1; lg -= 256; }
    lg += ((v - 16384) * 256) / 16384 - 256;
    int32_t y = (lg * e_q8) >> 8;               /* Q8, <= 0 */
    int32_t oct = (-y) >> 8, fr = (-y) & 255;
    int32_t m = 32768 - (fr * 16384) / 256;     /* 2^-fr, a straight line */
    return oct > 15 ? 0 : (m >> oct) > 32767 ? 32767 : m >> oct;
}

static void fx_roll(fxset_t *f, uint32_t id, uint32_t wild, uint32_t *s)
{
    int32_t w = (int32_t)wild * 327;            /* Q15 */
    int32_t amt;
    f->pad = 0;
    for (uint32_t i = 0; i < 6u; i++) f->p[i] = 0;
    if (RQ(s) < 13107 - (8192 * w >> 15)) amt = (RQ(s) * 3932) >> 15;   /* (40 % .. 15 %: almost dry, 0 .. 0.12) */
    else amt = 4915 + mul15(27853, pow_q15(RQ(s), 410 - (282 * w >> 15)));   /* 0.15 .. 1, wilder: nearer 1 */
    amt = clampi(amt, 0, 32767);
    f->amount = (uint8_t)(amt * 100 >> 15);
    int32_t m = 0, r;
    uint8_t quiet = amt < 3932;
    switch (id) {
    case FX_FOLD:
        f->p[0] = 4096 + (amt * (8192 + (20480 * w >> 15)) >> 15);           /* gain Q12: 1 .. 8 */
        f->p[1] = mul15(RQ(s) - 16384, 26214) * amt >> 15;                   /* bias: even harmonics */
        m = quiet ? amt : 16384 + (amt >> 1);
        break;
    case FX_DRIVE:
        f->p[0] = 256 + (int32_t)((int64_t)amt * amt * 4608 >> 30);            /* Q8: 1 .. 19 */
        m = 9830 + mul15(22937, amt);
        break;
    case FX_SUB:
        f->p[0] = RQ(s) < 22937 ? 1 : 2;                                     /* an octave or two down */
        f->p[1] = 655 + (RQ(s) * 13107 >> 15);                               /* roundness */
        m = mul15(amt, 29491);
        break;
    case FX_RING: {
        uint32_t n = sizeof ring_ratio_q12 / sizeof ring_ratio_q12[0];
        uint32_t i = rnd_next(s) % (wild > 50u ? n : 8u);
        f->p[0] = ring_ratio_q12[i];
        m = mul15(amt, 27853);
        break;
    }
    case FX_SHIFT: {
        int32_t sign = RQ(s) < 16384 ? -1 : 1, mhz;
        r = RQ(s);
        if (r < 18022) mhz = 300 + (RQ(s) * 6000 >> 15);                    /* slow beating */
        else if (r < 27853) mhz = 10000 + (RQ(s) * 60000 >> 15);            /* dissonant */
        else mhz = 80000 + (int32_t)((int64_t)RQ(s) * 400000 * w >> 30);     /* metallic */
        f->p[0] = sign * (int32_t)((uint32_t)mhz * (INC_HZ2 / 1000u));       /* the shift's phase step */
        f->p[1] = mul15(RQ(s), 18022) * amt >> 15;                           /* feedback */
        m = 8192 + mul15(19661, amt);
        break;
    }
    case FX_CRUSH: {
        int32_t bits = 12 - ((amt * (4 + (5 * w >> 15))) >> 15);
        f->p[0] = clampi(bits, 3, 12);
        int32_t hold = 1 + (int32_t)((int64_t)amt * amt * (6 + (18 * w >> 15)) >> 30);   /* (at 44.1 kHz) */
        f->p[1] = (hold + 1) >> 1 ? (hold + 1) >> 1 : 1;
        m = 13107 + mul15(19660, amt);
        break;
    }
    case FX_VOWEL:
        f->p[0] = (int32_t)(rnd_next(s) % 5u);
        f->p[1] = (int32_t)(rnd_next(s) % 5u);
        f->p[2] = (int32_t)((50u + (uint32_t)(mul15(RQ(s), RQ(s)) * 1500 >> 15)) * (INC_HZ2 / 1000u));   /* 0.05 .. 1.55 Hz */
        f->p[3] = 32768 / (3 + (RQ(s) * 9 >> 15));                          /* 1/Q, Q15 */
        m = amt;
        break;
    case FX_PHASER:
        f->p[0] = (int32_t)((50u + (uint32_t)(mul15(RQ(s), RQ(s)) * 2500 >> 15)) * (INC_HZ2 / 1000u));
        f->p[1] = 9830 + mul15(22937, RQ(s));                                /* depth */
        f->p[2] = mul15(mul15(24576, amt), RQ(s));                           /* feedback */
        f->p[3] = 250 + (RQ(s) * 1800 >> 15);                                /* centre, Hz */
        m = (amt >> 1) + (quiet ? 0 : 3277);
        break;
    case FX_CHORUS:
        f->p[0] = (int32_t)((100u + (uint32_t)(RQ(s) * 1400 >> 15)) * (INC_HZ2 / 1000u));
        f->p[1] = (22 + (amt * 132 >> 15)) * 256;                            /* depth, samples Q8 (1 .. 7 ms) */
        m = mul15(amt, 18022);
        break;
    case FX_FLANGE:
        f->p[0] = (int32_t)((40u + (uint32_t)(mul15(RQ(s), RQ(s)) * 800 >> 15)) * (INC_HZ2 / 1000u));
        f->p[1] = (7 + (RQ(s) * 55 >> 15)) * 256;                            /* base, samples Q8 (0.3 .. 2.8 ms) */
        f->p[2] = (7 + (RQ(s) * 88 >> 15)) * 256;                            /* sweep */
        f->p[3] = mul15(mul15(RQ(s) - 16384, 55705), amt);                   /* feedback +- */
        m = amt >> 1;
        break;
    case FX_SLICE: {
        uint32_t bits = (rnd_next(s) | rnd_next(s)) & 0xFFFFu;              /* a dense pattern of 16 */
        if (RQ(s) < 16384) bits |= 0x1111u;                                  /* (the downbeats kept) */
        f->p[0] = slice_div[rnd_next(s) & 3u];
        f->p[1] = (int32_t)bits;
        f->p[2] = RQ(s) * 13107 >> 15;                                       /* how low the gate falls */
        m = quiet ? 0 : mul15(amt, 13107 + mul15(19660, w));
        {   /* the energy the gate leaves -> its makeup (Q12) */
            uint32_t on = 0;
            for (uint32_t k = 0; k < 16u; k++) on += bits >> k & 1u;
            int32_t duty = (int32_t)(on * 22938u / 16u);                     /* x 0.7: the open part of a step */
            int32_t fl = 32767 - mul15(m, 32767 - f->p[2]);
            int32_t pw = duty + mul15(32767 - duty, mul15(fl, fl));
            f->p[3] = clampi((int32_t)(4096u * 181u / (isqrt32((uint32_t)pw) + 1u)), 4096, 10240);   /* 1/sqrt, 1 .. 2.5 */
        }
        break;
    }
    case FX_TAPE:
        f->p[0] = tape_beats_q8[rnd_next(s) % (sizeof tape_beats_q8 / sizeof tape_beats_q8[0])];
        f->p[1] = 4915 + mul15(mul15(19661, RQ(s)), 16384 + (amt >> 1));    /* feedback */
        f->p[2] = (int32_t)((51 + (((int64_t)RQ(s) * 1075 * w) >> 30)) * 8);   /* wow depth, samples Q8 */
        f->p[3] = 13107 + mul15(19660, RQ(s));                               /* tone */
        m = mul15(amt, 18022);
        break;
    case FX_REVERSE:
        f->p[0] = 1500 + (RQ(s) * 4300 >> 15);                               /* a chunk, samples (70 .. 260 ms) */
        f->p[1] = mul15(RQ(s), 14746);
        m = mul15(amt, 21299);
        break;
    default:                                    /* FX_VERB */
        f->p[0] = 18022 + mul15(12452, RQ(s));                               /* decay */
        f->p[1] = 4915 + mul15(19661, RQ(s));                                /* damping */
        m = mul15(amt, 18022);
        break;
    }
    f->mix = (int16_t)clampi(m, 0, 32767);
}

/* the playing pitch's phase step at the half rate, and the tempo: for RING, SLICE, TAPE */
static volatile uint32_t note_inc2 = 0x01400000u;
static volatile uint32_t fx_bpm = 120;

/* once a block: what an effect works out from its settings and its state */
static void fx_prep(const fxset_t *f, fxst_t *st, uint32_t id, fxblk_t *k, uint32_t ninc)
{
    int32_t *s = st->s;
    switch (id) {
    case FX_RING: k->u = (uint32_t)(((uint64_t)ninc * (uint32_t)f->p[0]) >> 12); break;
    case FX_CRUSH: {
        int32_t sc = ((s[2] * 3) >> 1) + 64;
        k->a = sc;
        k->b = (int32_t)((1u << (uint32_t)(f->p[0] - 1 + 16)) / (uint32_t)sc);
        break;
    }
    case FX_VOWEL: {
        s[10] += f->p[2] * (int32_t)HB;
        int32_t t = (32767 - cosq((uint32_t)s[10])) >> 1;
        for (uint32_t j = 0; j < 2u; j++) {
            int32_t a = vowel_hz[f->p[0]][j], b = vowel_hz[f->p[1]][j];
            uint32_t hz = (uint32_t)(a + (((b - a) * t) >> 15));
            k->f[j] = sinq((hz * INC_HZ2) >> 1) * 2;
        }
        break;
    }
    case FX_PHASER: {
        s[10] += f->p[0] * (int32_t)HB;
        int32_t dep = mul15(f->p[1], 29491);
        int32_t fc = f->p[3] + mul15(f->p[3], mul15(dep, sinq((uint32_t)s[10])));
        int32_t wv = fc * 9337 / 1000;          /* pi fc / 22050, Q16 */
        k->a = ((65536 - wv) << 14) / (65536 + wv);
        break;
    }
    case FX_CHORUS: {
        s[10] += f->p[0] * (int32_t)HB;
        for (uint32_t j = 0; j < 3u; j++)
            k->f[j] = 265 * 256 + mul15(f->p[1], 16384 + (sinq((uint32_t)s[10] + j * 0x55555555u) >> 1));
        break;
    }
    case FX_FLANGE: {
        s[10] += f->p[0] * (int32_t)HB;
        k->a = clampi(f->p[1] + mul15(f->p[2], 16384 + (sinq((uint32_t)s[10]) >> 1)), 256, (int32_t)(FLANGE_N - 4u) * 256);
        break;
    }
    case FX_SLICE: {
        uint32_t bpm = fx_bpm ? fx_bpm : 120u;
        k->a = (int32_t)(82688u * (uint32_t)f->p[0] / bpm);   /* a step, samples: 1/32 = 22050 x 60 / bpm / 8 */
        if (k->a < 64) k->a = 64;
        k->b = k->a * 7 / 10;
        break;
    }
    case FX_TAPE: {
        uint32_t bpm = fx_bpm ? fx_bpm : 120u;
        int32_t dly = (int32_t)((uint32_t)f->p[0] * (4u * 1323000u / 256u) / bpm);   /* beats of a bar */
        dly = clampi(dly, 64, (int32_t)TAPE_N - 600);
        s[10] += (int32_t)(INC_HZ2 * 6u / 10u * HB);      /* wow 0.6 Hz */
        s[11] += (int32_t)(INC_HZ2 * 73u / 10u * HB);     /* flutter 7.3 Hz */
        k->a = dly * 256 + mul15(f->p[2] * 8, sinq((uint32_t)s[10])) + mul15(f->p[2] * 6 / 10, sinq((uint32_t)s[11])) + 512;
        break;
    }
    case FX_REVERSE: k->u = 0xFFFFFFFFu / (uint32_t)f->p[0]; break;
    default: break;
    }
}

/* 32 bits only, on the hot path (the chip is a 32-bit one: a 64-bit multiply costs it several): the signal is kept
 * within +-65535 (2.0) between the effects, so a level (Q15) times it always fits */
#define SIG 65535
static inline int32_t m15(int32_t a, int32_t b) { return (a * b) >> 15; }   /* |a| <= 65535, |b| <= 32767 */
static inline int32_t mixq(int32_t x, int32_t y, int32_t m) { return ((x * (32767 - m)) >> 15) + ((y * m) >> 15); }
static inline int32_t sig(int32_t v) { return v < -SIG ? -SIG : v > SIG ? SIG : v; }

static const int16_t hil_a[4] = {11344, 15337, 16191, 16364}, hil_b[4] = {6590, 14028, 15930, 16307};   /* Q14 */

/* one effect over a block of n half-rate samples, in place. measure: the silent test tone (SLICE stays open) */
static void fx_run(const fxset_t *f, fxst_t *st, uint32_t id, const fxblk_t *k, int32_t *buf, uint32_t n, int measure)
{
    int32_t *s = st->s, m = f->mix;
    switch (id) {
    case FX_FOLD: {
        uint32_t g = (uint32_t)f->p[0], b = (uint32_t)f->p[1] << 15;
        for (uint32_t i = 0; i < n; i++) {
            int32_t x = sig(buf[i]);
            buf[i] = mixq(x, sinq(((uint32_t)x * g << 4) + b) >> 1, m);
        }
        break;
    }
    case FX_DRIVE: {
        int32_t g = f->p[0];
        for (uint32_t i = 0; i < n; i++) { int32_t x = sig(buf[i]); buf[i] = mixq(x, softq((x * g) >> 7) >> 1, m); }
        break;
    }
    case FX_SUB: {
        /* s0 the last input, s1 s2 the flip-flops, s3 the rounded square, s4 the level */
        int32_t last = s[0], f1 = s[1], f2 = s[2], sq_s = s[3], lv = s[4], c = f->p[1], two = f->p[0] > 1;
        for (uint32_t i = 0; i < n; i++) {
            int32_t x = sig(buf[i]);
            if (x > 0 && last <= 0) { f1 = f1 > 0 ? -1 : 1; if (f1 > 0) f2 = f2 > 0 ? -1 : 1; }
            last = x;
            int32_t sq = (two ? f2 : f1) > 0 ? 32767 : -32767;
            sq_s += ((sq - sq_s) * c) >> 15;
            int32_t a = x < 0 ? -x : x;
            lv += ((a - lv) * (a > lv ? 655 : 33)) >> 15;
            int32_t t = sig((m15(sq_s, lv) * 22937) >> 14);
            buf[i] = x + m15(t, m);
        }
        s[0] = last; s[1] = f1; s[2] = f2; s[3] = sq_s; s[4] = lv;
        break;
    }
    case FX_RING: {
        uint32_t ph = (uint32_t)s[0], inc = k->u;
        for (uint32_t i = 0; i < n; i++) {
            int32_t x = sig(buf[i]);
            ph += inc;
            buf[i] = mixq(x, sig((m15(x, sinq(ph)) * 23099) >> 14), m);
        }
        s[0] = (int32_t)ph;
        break;
    }
    case FX_SHIFT: {
        /* two all-pass chains 90 degrees apart (Niemitalo), path B a sample late: s0 the shift's phase, s1 the
         * feedback, s2 path B's last, s3.. the sections (x1 x2 y1 y2 each) */
        uint32_t ph = (uint32_t)s[0];
        for (uint32_t i = 0; i < n; i++) {
            int32_t x = sig(buf[i]);
            int32_t in = clampi(x + m15(s[1], f->p[1]), -49151, 49151), a = in, b = in;
            for (uint32_t j = 0; j < 4u; j++) {
                int32_t *h = &s[3 + j * 4];
                int32_t o = clampi(((hil_a[j] * (a + h[3])) >> 14) - h[1], -49151, 49151);
                h[1] = h[0]; h[0] = a; h[3] = h[2]; h[2] = o; a = o;
                h = &s[19 + j * 4];
                o = clampi(((hil_b[j] * (b + h[3])) >> 14) - h[1], -49151, 49151);
                h[1] = h[0]; h[0] = b; h[3] = h[2]; h[2] = o; b = o;
            }
            int32_t bd = s[2];
            s[2] = b;
            ph += (uint32_t)f->p[0];
            int32_t y = m15(a, cosq(ph)) - m15(bd, sinq(ph));
            s[1] = softq(y);
            buf[i] = mixq(x, y, m);
        }
        s[0] = (int32_t)ph;
        break;
    }
    case FX_CRUSH: {
        /* s0 the hold, s1 the held value, s2 the level: steps scaled to the signal, quiet input never silenced */
        int32_t sh = f->p[0] - 1, kk = k->b >> 6, sc = k->a;
        for (uint32_t i = 0; i < n; i++) {
            int32_t x = sig(buf[i]), a = x < 0 ? -x : x;
            s[2] += ((a - s[2]) * (a > s[2] ? 655 : 13)) >> 15;
            if (--s[0] <= 0) { s[0] = f->p[1]; s[1] = x; }
            int32_t q = (((s[1] >> 1) * kk) >> 8) + 1;   /* x / sc in steps, x2 (rounded below) */
            buf[i] = mixq(x, sig(((q >> 1) * sc) >> sh), m);
        }
        break;
    }
    case FX_VOWEL: {
        /* two band-passes (Chamberlin), Q12: s0 s1 and s2 s3 */
        int32_t q = f->p[3] >> 3, f0 = k->f[0] >> 3, f1 = k->f[1] >> 3;
        for (uint32_t i = 0; i < n; i++) {
            int32_t x = sig(buf[i]), out = 0;
            s[0] = clampi(s[0] + ((f0 * s[1]) >> 12), -262143, 262143);
            int32_t hp = clampi(x - s[0] - ((q * s[1]) >> 12), -400000, 400000);
            s[1] = clampi(s[1] + ((f0 * hp) >> 12), -262143, 262143);
            out += (((s[1] * q) >> 12) * 9011) >> 12;
            s[2] = clampi(s[2] + ((f1 * s[3]) >> 12), -262143, 262143);
            hp = clampi(x - s[2] - ((q * s[3]) >> 12), -400000, 400000);
            s[3] = clampi(s[3] + ((f1 * hp) >> 12), -262143, 262143);
            out += (((s[3] * q) >> 12) * 6554) >> 12;
            buf[i] = mixq(x, sig(out), m);
        }
        break;
    }
    case FX_PHASER: {
        /* four first-order all-passes, s1..s4; s5 the feedback */
        int32_t a = k->a;
        for (uint32_t i = 0; i < n; i++) {
            int32_t x = sig(buf[i]);
            int32_t u = sig(x + m15(s[5], f->p[2]));
            for (uint32_t j = 1; j <= 4u; j++) {
                int32_t o = sig(-((a * u) >> 14) + s[j]);
                s[j] = clampi(u + ((a * o) >> 14), -131071, 131071);
                u = o;
            }
            s[5] = u;
            buf[i] = mixq(x, u, m);
        }
        break;
    }
    case FX_CHORUS: {
        int32_t half = m >> 1;
        for (uint32_t i = 0; i < n; i++) {
            int32_t x = sig(buf[i]);
            ring_push(chorus_buf, CHORUS_N - 1u, &chorus_w, x);
            int32_t w3 = 0;
            for (uint32_t j = 0; j < 3u; j++) w3 += ring_read(chorus_buf, CHORUS_N - 1u, chorus_w, k->f[j]);
            w3 = sig(((w3 >> 2) * 13763) >> 13);
            buf[i] = x - m15(x, half) + m15(w3, m);
        }
        break;
    }
    case FX_FLANGE: {
        int32_t fb = f->p[3], fba = fb < 0 ? -fb : fb, half = m >> 1, wg = m15(m, 32767 - m15(fba, 13107));
        for (uint32_t i = 0; i < n; i++) {
            int32_t x = sig(buf[i]);
            int32_t wv = sig(ring_read(flange_buf, FLANGE_N - 1u, flange_w, k->a));
            ring_push(flange_buf, FLANGE_N - 1u, &flange_w, x + m15(wv, fb));
            buf[i] = x - m15(x, half) + m15(wv, wg);
        }
        break;
    }
    case FX_SLICE: {
        if (measure) break;
        /* s0 the gate (smoothed), s1 where in the step, s2 the step */
        uint32_t bits = (uint32_t)f->p[1];
        for (uint32_t i = 0; i < n; i++) {
            int32_t x = sig(buf[i]);
            if (++s[1] >= k->a) { s[1] = 0; s[2] = (s[2] + 1) & 15; }
            int32_t target = (bits >> s[2] & 1u) && s[1] < k->b ? 32767 : f->p[2];
            s[0] += ((target - s[0]) * 262) >> 15;
            int32_t g = 32767 - m15(32767 - s[0], m);
            buf[i] = (m15(x, g) * f->p[3]) >> 12;
        }
        break;
    }
    case FX_TAPE: {
        int32_t tone = f->p[3], fbk = f->p[1], dry = 32767 - m15(m, 11469), wg = m15(m, 32767 - m15(fbk, 13107));
        for (uint32_t i = 0; i < n; i++) {
            int32_t x = sig(buf[i]);
            int32_t wet = sig(ring_read(tape_buf, TAPE_N - 1u, tape_w, k->a));
            s[2] += (((wet - s[2]) >> 1) * tone) >> 14;   /* (the repeats grow darker) */
            wet = s[2];
            ring_push(tape_buf, TAPE_N - 1u, &tape_w, softq(x + ((m15(wet, fbk) * 9011) >> 13)));
            buf[i] = m15(x, dry) + m15(wet, wg);
        }
        break;
    }
    case FX_REVERSE: {
        /* two readers walking backwards through the last chunk, half a chunk apart, each in a hann window:
         * s0 s1 where they are, s2 the last output (the feedback) */
        int32_t L = f->p[0], dry = 32767 - m15(m, 11469), wg = m15(m, 29491);
        for (uint32_t i = 0; i < n; i++) {
            int32_t x = sig(buf[i]);
            ring_push(rev_buf, REV_N - 1u, &rev_w, x + m15(s[2], f->p[1]));
            int32_t out = 0;
            for (uint32_t j = 0; j < 2u; j++) {
                if (++s[j] >= L) s[j] -= L;
                uint32_t ph = (uint32_t)s[j] * k->u;
                int32_t win = (int32_t)((ph < 0x80000000u ? ph : ~ph) >> 16);   /* a triangle, 0 .. 32767 */
                out += m15(rev_buf[(rev_w - (uint32_t)(2 * s[j] + 2)) & (REV_N - 1u)] * 2, win);
            }
            s[2] = sig(out);
            buf[i] = m15(x, dry) + m15(s[2], wg);
        }
        break;
    }
    default: {                                  /* FX_VERB: two all-passes, four lines (Householder); s0..s3 damping */
        int32_t dec = f->p[0], damp = f->p[1], dry = 32767 - m15(m, 13107);
        for (uint32_t i = 0; i < n; i++) {
            int32_t x = sig(buf[i]), u = x;
            for (uint32_t j = 0; j < 2u; j++) {
                int32_t dv = line_tap(4u + j), o = sig(dv - m15(u, 19661));
                line_put(4u + j, u + m15(o, 19661));
                u = o;
            }
            int32_t o[4];
            for (uint32_t j = 0; j < 4u; j++) o[j] = line_tap(j);
            int32_t sum = (o[0] + o[1] + o[2] + o[3]) >> 1;
            for (uint32_t j = 0; j < 4u; j++) {
                int32_t v = m15(sig(o[j] - sum), dec);
                s[j] = v + ((((s[j] - v) >> 1) * damp) >> 14);
                line_put(j, s[j] + (u >> 1));
            }
            verb_w++;
            int32_t wet = sig((((o[0] - o[1] + o[2] - o[3]) >> 2) * 18022) >> 13);
            buf[i] = m15(x, dry) + m15(wet, m);
        }
        break;
    }
    }
}

/* the order of the dice and the order of the chain: a roll. how: 0 all new, 1 the order kept (LOCK), 2 only the order */
enum { ROLL_ALL, ROLL_KEEP_ORDER, ROLL_ORDER_ONLY };
static int16_t chain_makeup(const roll_t *r);

static void roll_make(roll_t *out, const roll_t *prev, uint32_t how, uint32_t wild, uint32_t *s)
{
    if (how != ROLL_ORDER_ONLY) for (uint32_t i = 0; i < NFX; i++) fx_roll(&out->fx[i], i, wild, s);
    else for (uint32_t i = 0; i < NFX; i++) out->fx[i] = prev->fx[i];
    if (how == ROLL_KEEP_ORDER) for (uint32_t i = 0; i < NFX; i++) out->order[i] = prev->order[i];
    else {
        for (uint32_t i = 0; i < NFX; i++) out->order[i] = (uint8_t)i;
        for (uint32_t i = NFX - 1u; i > 0; i--) {
            uint32_t j = rnd_next(s) % (i + 1u);
            uint8_t t = out->order[i]; out->order[i] = out->order[j]; out->order[j] = t;
        }
    }
    out->makeup_q12 = chain_makeup(out);
}

static int roll_ok(const roll_t *r)             /* a roll read from flash, checked */
{
    uint32_t seen = 0;
    for (uint32_t i = 0; i < NFX; i++) { if (r->order[i] >= NFX) return 0; seen |= 1u << r->order[i]; }
    if (seen != (1u << NFX) - 1u || r->makeup_q12 < 400 || r->makeup_q12 > 17000) return 0;
    for (uint32_t i = 0; i < NFX; i++) if (r->fx[i].mix < 0 || r->fx[i].amount > 100) return 0;
    return r->fx[FX_CRUSH].p[0] >= 3 && r->fx[FX_CRUSH].p[0] <= 12 && r->fx[FX_CRUSH].p[1] >= 1 &&
           r->fx[FX_VOWEL].p[0] >= 0 && r->fx[FX_VOWEL].p[0] < 5 && r->fx[FX_VOWEL].p[1] >= 0 && r->fx[FX_VOWEL].p[1] < 5 &&
           r->fx[FX_VOWEL].p[3] > 0 && r->fx[FX_REVERSE].p[0] >= 1500 && r->fx[FX_REVERSE].p[0] <= 5800 &&
           r->fx[FX_SLICE].p[0] >= 1 && r->fx[FX_SLICE].p[0] <= 4 && r->fx[FX_SLICE].p[3] >= 4096 &&
           r->fx[FX_TAPE].p[0] > 0 && r->fx[FX_TAPE].p[0] <= 256 && r->fx[FX_SUB].p[0] >= 1 && r->fx[FX_SUB].p[0] <= 2;
}

/* ---- the volume match: a sine at two pitches through the tone-shaping effects (in the rolled order), with scratch
 * states. The time effects are built to stay near unity, and SLICE has its own makeup. Run by the main loop. */
static uint8_t fx_is_time(uint32_t id) { return id == FX_CHORUS || id == FX_FLANGE || id == FX_SLICE || id == FX_TAPE || id == FX_REVERSE || id == FX_VERB; }

static int16_t chain_makeup(const roll_t *r)
{
    static const uint16_t test_hz[2] = {110, 392};
    static fxst_t st[NFX];                      /* (the main loop's own: the ISR has its own) */
    uint64_t ratio_prod = 1;                    /* (ein / eout) of both, Q16 each */
    uint32_t ratios[2];
    for (uint32_t t = 0; t < 2u; t++) {
        for (uint32_t i = 0; i < NFX; i++) for (uint32_t j = 0; j < 36u; j++) st[i].s[j] = 0;
        uint32_t inc = test_hz[t] * INC_HZ2, ph = 0;
        uint64_t ein = 0, eout = 0;
        fxblk_t kb[NFX];
        for (uint32_t n = 0; n < 1536u; n += HB) {
            for (uint32_t i = 0; i < NFX; i++) fx_prep(&r->fx[i], &st[i], i, &kb[i], inc);
            int32_t x[HB], y[HB];
            for (uint32_t i = 0; i < HB; i++) { ph += inc; x[i] = y[i] = mul15(VOICE_AMP, sinq(ph)); }
            for (uint32_t i = 0; i < NFX; i++) {
                uint32_t id = r->order[i];
                if (!fx_is_time(id) && r->fx[id].mix) fx_run(&r->fx[id], &st[id], id, &kb[id], y, HB, 1);
            }
            if (n >= 512u) for (uint32_t i = 0; i < HB; i++) { ein += (uint64_t)((int64_t)x[i] * x[i]); eout += (uint64_t)((int64_t)y[i] * y[i]); }
        }
        while (ein > 0xFFFFFFFFull || eout > 0xFFFFFFFFull) { ein >>= 1; eout >>= 1; }
        uint32_t ei = (uint32_t)ein, eo = (uint32_t)eout;
        if (!eo) eo = 1;
        /* ein / eout as Q16, by halves so that nothing overflows (clamped: -18 .. +12 dB in power is 1/64 .. 16) */
        uint32_t q;
        if (ei / eo >= 16u) q = 16u << 16;
        else {
            uint32_t a = ei, b = eo;
            while (a > 0xFFFFu && b > 1u) { a >>= 1; b >>= 1; }
            q = (a << 16) / b;
            if (q < 1024u) q = 1024u;
        }
        ratios[t] = q;
#ifdef SFX_ROLL_LOG
        printf("  makeup test %u Hz: ein %u eout %u (shift) q %u\n", test_hz[t], ei, eo, q);
#endif
    }
    ratio_prod = (uint64_t)ratios[0] * ratios[1];   /* Q32 */
    /* makeup = (r0 r1)^(1/4): each r is 1/64 .. 16 (Q16), so the product is at most 256 (Q16: 2^24) */
    uint32_t p = (uint32_t)(ratio_prod >> 16);      /* Q16 */
    uint32_t s1 = isqrt32(p);                        /* its square root, Q8 (at most 16 x 256) */
    uint32_t s2 = isqrt32(s1 << 8) << 4;             /* again: the fourth root, Q8, made Q12 */
    return (int16_t)clampi((int32_t)s2, 516, 16306);   /* -18 .. +12 dB */
}

/* ================================================================================================ the voices */
enum { ST_OFF, ST_ATTACK, ST_DECAY, ST_SUSTAIN, ST_RELEASE };
typedef struct {
    int32_t pitch, target, gstep;               /* Q8 */
    uint32_t ph;
    int32_t env, env_prev;                      /* Q24 */
    int32_t vel;                                /* Q15 */
    uint8_t stage, note;
    uint32_t age;
} voice_t;
static voice_t vc[VOICES];

typedef struct { int32_t atk; uint32_t dfall, rfall; int32_t sus; } adsr_t;   /* derived: steps and factors a block */
static volatile adsr_t amp_adsr = {ENV_ONE / 8, 16000000u, 16000000u, ENV_ONE / 2};
static volatile adsr_t flt_adsr = {ENV_ONE / 8, 16000000u, 16000000u, 0};

static int32_t env_step(int32_t env, uint8_t *stage, const volatile adsr_t *a)
{
    switch (*stage) {
    case ST_ATTACK:
        env += a->atk;
        if (env >= ENV_ONE) { env = ENV_ONE; *stage = ST_DECAY; }
        break;
    case ST_DECAY:
        env = a->sus + (int32_t)(((int64_t)(env - a->sus) * a->dfall) >> 24);
        if (env - a->sus < 2000) { env = a->sus; *stage = ST_SUSTAIN; }
        break;
    case ST_SUSTAIN: env = a->sus; break;
    case ST_RELEASE:
        env = (int32_t)(((uint64_t)(uint32_t)env * a->rfall) >> 24);
        if (env < 400) { env = 0; *stage = ST_OFF; }
        break;
    default: env = 0; break;
    }
    return env;
}

/* ---- the notes: a queue from the main loop (one writer), and the ARP and the SEQ inside the ISR */
typedef struct { uint8_t on, note; int16_t pitch; int16_t vel; } nev_t;   /* pitch Q8 (the scale already in it) */
#define NQ 64u
static nev_t nq[NQ];
static volatile uint32_t nq_w, nq_r;
static void note_send(uint8_t on, uint8_t note, int32_t pitch, int32_t vel)   /* (the main loop) */
{
    if (nq_w - nq_r >= NQ) return;
    nev_t e = {on, note, (int16_t)pitch, (int16_t)vel};
    nq[nq_w % NQ] = e;
    nq_w++;
}

static volatile int32_t glide_blocks;
static volatile uint32_t voices_cap = VOICES;  /* VOICES: 1 (mono) .. 4 */
static volatile uint32_t voices_sounding;       /* (the screen) */
static uint8_t gate_count;                      /* voices held: the filter's envelope lets go at 0 */
static int32_t fenv;
static uint8_t fstage;
static volatile int32_t fenv_pub;               /* Q15 (the screen) */

static void voice_on(uint8_t note, int32_t pitch, int32_t vel)
{
    static uint32_t age;
    voice_t *v = 0;
    uint32_t cap = voices_cap < 1u ? 1u : voices_cap > VOICES ? VOICES : voices_cap;
    for (uint32_t i = 0; i < cap; i++) if (vc[i].stage != ST_OFF && vc[i].note == note && vc[i].stage != ST_RELEASE) v = &vc[i];
    if (!v) for (uint32_t i = 0; i < cap; i++) if (vc[i].stage == ST_OFF) { v = &vc[i]; break; }
    if (!v) { v = &vc[0]; for (uint32_t i = 1; i < cap; i++) if (vc[i].age < v->age) v = &vc[i]; }
    uint8_t was_free = v->stage == ST_OFF || !v->pitch;
    if (glide_blocks && !was_free) {
        v->target = pitch;
        int32_t d = pitch - v->pitch, g = d / glide_blocks;
        v->gstep = d ? (g ? g : (d > 0 ? 1 : -1)) : 0;
    } else {
        int32_t last = 0;                       /* (a free voice glides from the last note played, as a mono synth) */
        for (uint32_t i = 0; i < VOICES; i++) if (vc[i].age == age && age) last = vc[i].pitch;
        if (glide_blocks && last) { v->pitch = last; v->target = pitch; int32_t d = pitch - last, g = d / glide_blocks; v->gstep = d ? (g ? g : (d > 0 ? 1 : -1)) : 0; }
        else { v->pitch = v->target = pitch; v->gstep = 0; }
    }
    if (v->stage == ST_OFF || v->stage == ST_RELEASE) gate_count++;
    v->note = note;
    v->vel = vel;
    v->stage = ST_ATTACK;                       /* (from where it is: no click) */
    v->age = ++age;
    note_inc2 = pitch_inc(pitch) << 1;
    fstage = ST_ATTACK;                         /* the Wasp's envelope: every new note */
}

static void voice_off(uint8_t note)
{
    for (uint32_t i = 0; i < VOICES; i++)
        if (vc[i].note == note && vc[i].stage != ST_OFF && vc[i].stage != ST_RELEASE) {
            vc[i].stage = ST_RELEASE;
            if (gate_count) gate_count--;
        }
    if (!gate_count && fstage != ST_OFF) fstage = ST_RELEASE;
}

static void voices_all_off(void)
{
    for (uint32_t i = 0; i < VOICES; i++) if (vc[i].stage != ST_OFF) vc[i].stage = ST_RELEASE;
    gate_count = 0;
    if (fstage != ST_OFF) fstage = ST_RELEASE;
}

/* ---- the ARP (in the ISR: on the clock's ticks while it runs, else on its own grid at the tempo) */
enum { AP_UP, AP_DOWN, AP_UPDOWN, AP_RANDOM, AP_ORDER, ARP_PATTERNS };
static const char *const arp_pattern_names[ARP_PATTERNS] = {"UP", "DOWN", "UP DOWN", "RANDOM", "AS PLAYED"};
static const uint8_t arp_div[] = {24, 16, 12, 8, 6, 4, 3};      /* ticks of 24 a quarter */
static const char *const arp_rate_names[] = {"1/4", "1/4 T", "1/8", "1/8 T", "1/16", "1/16 T", "1/32"};
#define ARP_RATES (sizeof arp_div)
#define HELD_MAX 16u
static struct { uint8_t note[HELD_MAX]; int16_t pitch[HELD_MAX]; uint8_t n; } held_pub;   /* as played (main loop) */
static volatile uint32_t held_seq;
static volatile uint32_t arp_on, arp_pattern, arp_rate = 4, arp_octaves = 1, arp_gate_q8 = 128;
static volatile int32_t arp_vel = 26000;
static uint32_t arp_pos, arp_rnd = 0x2545F491u, arp_grid, arp_last_clk = ~0u, arp_gate_left;
static uint8_t arp_note_on, arp_sounding;
static volatile uint32_t arp_flash;             /* (the screen: counts the notes) */
static volatile int32_t arp_step_pub = -1;

static void arp_fire(void)
{
    uint8_t n = held_pub.n;
    if (arp_note_on) { voice_off(arp_sounding); arp_note_on = 0; }
    if (!n) return;
    uint8_t idx[HELD_MAX];                      /* the held notes, low to high (or as played) */
    for (uint8_t i = 0; i < n; i++) idx[i] = i;
    if (arp_pattern != AP_ORDER)
        for (uint8_t i = 1; i < n; i++) { uint8_t t = idx[i]; int8_t j = (int8_t)i - 1;
            while (j >= 0 && held_pub.pitch[idx[j]] > held_pub.pitch[t]) { idx[j + 1] = idx[j]; j--; } idx[j + 1] = t; }
    uint32_t oct = arp_octaves ? arp_octaves : 1u, len = n * oct, i;
    switch (arp_pattern) {
    case AP_DOWN: i = len - 1u - arp_pos % len; break;
    case AP_UPDOWN: { uint32_t per = len > 1u ? 2u * len - 2u : 1u, p = arp_pos % per; i = p < len ? p : per - p; break; }
    case AP_RANDOM: i = rnd_next(&arp_rnd) % len; break;
    default: i = arp_pos % len; break;
    }
    arp_pos++;
    uint8_t k = idx[i % n];
    int32_t pitch = held_pub.pitch[k] + (int32_t)(i / n) * 3072;
    arp_sounding = (uint8_t)clampi(held_pub.note[k] + (int32_t)(i / n) * 12, 0, 127);
    voice_on(arp_sounding, pitch, arp_vel);
    arp_note_on = 1;
    arp_flash++;
    arp_step_pub = (int32_t)i;
}

/* ---- the SEQ: 32 steps, a note each (0 = a rest), played while the transport runs */
#define SEQ_MAX 32u
static struct { uint8_t note[SEQ_MAX]; uint8_t n; } seq;   /* (the main loop writes; the ISR reads) */
static volatile uint32_t seq_rate = 4, seq_gate_q8 = 160;
static volatile int32_t seq_step_pub = -1;
static uint8_t seq_note_on, seq_sounding;
static uint32_t seq_gate_left, seq_last_step = ~0u;
static int32_t seq_pitch_of(uint8_t note);      /* (the scale: dinghy.c) */
static volatile uint32_t auto_roll_bars, auto_roll_req;   /* AUTO ROLL: a roll every N bars while it plays */

static uint32_t clk_seen_tick = ~0u;
static void seq_arp_block(uint32_t n)
{
    uint32_t bpm = fx_bpm ? fx_bpm : 120u;
    uint32_t step_frames = 110250u * arp_div[arp_rate % ARP_RATES] / bpm;   /* 44100 x 60 / 24 / bpm x ticks */
    uint8_t tick = 0;
    if (clk_run) {
        uint32_t t = clk_tick / arp_div[arp_rate % ARP_RATES];
        if (t != arp_last_clk) { arp_last_clk = t; tick = 1; arp_grid = 0; } else arp_grid += n;
    } else {
        arp_last_clk = ~0u;
        arp_grid += n;
        if (arp_grid >= step_frames) { arp_grid -= step_frames; if (arp_grid >= step_frames) arp_grid = 0; tick = 1; }
    }
    static uint8_t had_notes;
    uint8_t notes = held_pub.n != 0 && arp_on;
    if (notes && !had_notes) { arp_pos = 0; arp_fire(); arp_gate_left = step_frames * arp_gate_q8 >> 8; tick = 0; }
    if (!notes && had_notes && arp_note_on) { voice_off(arp_sounding); arp_note_on = 0; arp_step_pub = -1; }
    had_notes = notes;
    if (notes && tick) { arp_fire(); arp_gate_left = step_frames * arp_gate_q8 >> 8; }
    if (arp_note_on) { if (arp_gate_left > n) arp_gate_left -= n; else { voice_off(arp_sounding); arp_note_on = 0; } }

    /* the SEQ */
    if (clk_run && seq.n) {
        uint32_t per = arp_div[seq_rate % ARP_RATES], abs = clk_tick / per, s = abs % seq.n;
        if (abs != seq_last_step) {
            seq_last_step = abs;
            if (seq_note_on) { voice_off(seq_sounding); seq_note_on = 0; }
            seq_step_pub = (int32_t)s;
            if (seq.note[s]) {
                seq_sounding = seq.note[s];
                voice_on(seq_sounding, seq_pitch_of(seq_sounding), 28000);
                seq_note_on = 1;
                seq_gate_left = 110250u * per / bpm * seq_gate_q8 >> 8;
            }
        }
        if (seq_note_on) { if (seq_gate_left > n) seq_gate_left -= n; else { voice_off(seq_sounding); seq_note_on = 0; } }
        if (auto_roll_bars && clk_tick != clk_seen_tick && clk_tick % (96u * auto_roll_bars) == 0u && clk_tick) auto_roll_req++;
        clk_seen_tick = clk_tick;
    } else {
        if (seq_note_on) { voice_off(seq_sounding); seq_note_on = 0; }
        seq_step_pub = -1;
        seq_last_step = ~0u;
        clk_seen_tick = ~0u;
    }
}

/* ================================================================================================ the block */
/* the main loop's (derived from the settings) */
static volatile int32_t wasp_cut = 700, wasp_res_q15 = 8000, wasp_mode_q8 = 0, wasp_dirt_q15 = 8000;
static volatile int32_t wasp_env_amt = 0, wasp_keytrack_q8 = 0;   /* env: -1024 .. 1024 cutoff steps */
static volatile uint32_t lfo_inc, lfo_on_now;
static volatile int32_t lfo_depth_q15, lfo_target, lfo_shape;
static volatile int32_t chain_wet_q15 = 32767;
enum { LT_CUTOFF, LT_PITCH, LT_WET, LT_VOLUME, LT_RES, LFO_TARGETS };
static const char *const lfo_target_names[LFO_TARGETS] = {"CUTOFF", "PITCH", "CHAIN WET", "VOLUME", "RESONANCE"};
enum { LS_SINE, LS_TRIANGLE, LS_SQUARE, LS_RANDOM, LFO_SHAPES };
static const char *const lfo_shape_names[LFO_SHAPES] = {"SINE", "TRIANGLE", "SQUARE", "RANDOM"};

/* the roll: the main loop hands one over (roll_pub, roll_seq), the ISR takes it when its fade is down */
static roll_t roll_cur, roll_pub;
static volatile uint32_t roll_seq, roll_taken;
static fxst_t fx_st[NFX];
static int32_t xfade = 0;                       /* Q15: down to 0 to swap rolls, back up */
static volatile uint32_t lfo_ph_pub;
static volatile int32_t lfo_now_pub;            /* Q15 (the screen) */
static volatile int32_t level_pub, gain_pub;    /* (the screen: the output's level, the leveler's gain Q12) */
static volatile uint32_t wasp_cut_now;          /* the cutoff as it is now, 0..1024 (the screen) */
#define SCOPE_N 224u
static int16_t scope[SCOPE_N];
static volatile uint32_t scope_seq;

/* the end of the line: Wasp, DC, makeup, the leveler, the limiter */
static int32_t sv1, sv2, dc_a, dc_b, lev_ms, lev_gain = 4096, lim_env;   /* dc_a, dc_b: the DC blockers' averages, x 512 */
static int32_t settle;                          /* half-rate samples of quick leveling left after a roll */
#define LEVEL_TARGET 3600                       /* RMS (about -19 dB: PLUMB's and SWELL's loudness) */

static void chain_reset_state(void)
{
    for (uint32_t i = 0; i < NFX; i++) for (uint32_t j = 0; j < 36u; j++) fx_st[i].s[j] = 0;
    chain_clear();
    chorus_w = flange_w = tape_w = rev_w = 0;
    fx_st[FX_REVERSE].s[1] = roll_cur.fx[FX_REVERSE].p[0] / 2;
    settle = 22050 * 8 / 10;
    sv1 = sv2 = 0;
}

static uint32_t lfo_ph, lfo_rnd = 0x1234567u;
static int32_t lfo_hold, lfo_prev_ph;
static int32_t lfo_value(void)                  /* -32767 .. 32767 */
{
    switch (lfo_shape) {
    case LS_TRIANGLE: { int32_t t = (int32_t)(lfo_ph >> 16); return t < 32768 ? t * 2 - 32767 : (65535 - t) * 2 - 32767; }
    case LS_SQUARE: return lfo_ph < 0x80000000u ? 32767 : -32767;
    case LS_RANDOM:
        if ((int32_t)(lfo_ph >> 31) != lfo_prev_ph) { lfo_prev_ph = (int32_t)(lfo_ph >> 31); lfo_hold = (int32_t)rnd_next(&lfo_rnd) - 32768; }
        return lfo_hold;
    default: return sinq(lfo_ph);
    }
}

static void sinefx_block(int32_t *out, uint32_t frames)
{
    static int32_t hb[HB + 1u], last;
    /* ---- the notes from the main loop */
    while (nq_r != nq_w) {
        nev_t e = nq[nq_r % NQ];
        nq_r++;
        if (e.on == 2) voices_all_off();
        else if (e.on) voice_on(e.note, e.pitch, e.vel);
        else voice_off(e.note);
    }
    for (uint32_t b = 0; b < frames; b += SUB) {
        uint32_t n = frames - b < SUB ? frames - b : SUB, h = (n + 1u) >> 1;
        seq_arp_block(n);
        /* ---- a new roll: the fade down, the swap, the fade up */
        if (roll_seq != roll_taken) {
            xfade -= 32767 * (int32_t)n / 529;  /* (12 ms) */
            if (xfade <= 0) {
                xfade = 0;
                roll_cur = roll_pub;
                roll_taken = roll_seq;
                chain_reset_state();
            }
        } else if (xfade < 32767) { xfade += 32767 * (int32_t)n / 529; if (xfade > 32767) xfade = 32767; }

        /* ---- the LFO, the envelopes */
        lfo_ph += lfo_inc * n;
        int32_t lfo = lfo_on_now ? mul15(lfo_value(), lfo_depth_q15) : 0;
        lfo_ph_pub = lfo_ph;
        lfo_now_pub = lfo;
        fenv = env_step(fenv, &fstage, &flt_adsr);
        fenv_pub = fenv >> 9;
        int32_t vib = lfo_target == LT_PITCH ? (lfo * 3) >> 6 : 0;   /* (up to ~6 semitones, Q8) */

        /* ---- the voices, at the half rate */
        for (uint32_t i = 0; i < h; i++) hb[i] = 0;
        uint32_t sounding = 0;
        for (uint32_t k = 0; k < VOICES; k++) {
            voice_t *v = &vc[k];
            v->env_prev = v->env;
            v->env = env_step(v->env, &v->stage, &amp_adsr);
            if (!v->env && !v->env_prev) continue;
            sounding |= 1u << k;
            if (v->gstep) {
                v->pitch += v->gstep;
                if ((v->gstep > 0 && v->pitch >= v->target) || (v->gstep < 0 && v->pitch <= v->target)) { v->pitch = v->target; v->gstep = 0; }
            }
            uint32_t inc = pitch_inc(clampi(v->pitch + vib, 12 * 256, 120 * 256)) << 1;
            int32_t e0 = mul15(v->env_prev >> 9, v->vel), e1 = mul15(v->env >> 9, v->vel);
            int32_t de = (e1 - e0) / (int32_t)h, e = e0;
            for (uint32_t i = 0; i < h; i++) {
                v->ph += inc;
                hb[i] += mul15(sinq(v->ph), e);
                e += de;
            }
        }
        voices_sounding = sounding;

        /* ---- the Wasp's coefficients for this block */
        int32_t cut = wasp_cut + mul15(wasp_env_amt, fenv >> 9) + ((wasp_keytrack_q8 * ((int32_t)(note_inc2 >> 20) - 40)) >> 8);
        if (lfo_target == LT_CUTOFF) cut += lfo >> 6;
        cut = clampi(cut, 0, 1024);
        wasp_cut_now = (uint32_t)cut;
        int32_t res = wasp_res_q15 + (lfo_target == LT_RES ? lfo >> 1 : 0);
        res = clampi(res, 0, 32767);
        int64_t g = cut_g_q16[cut], kq = 131072 - (((int64_t)res * 128450) >> 15);
        uint32_t D = (uint32_t)(65536 + ((kq * g) >> 16) + ((g * g) >> 16));
        uint32_t inv = 0xFFFFFFFFu / D;         /* 1 / D, Q16 */
        int32_t dirt = wasp_dirt_q15, drive_q8 = 256 + (dirt * 1280 >> 15);
        int32_t undrive_q14 = (int32_t)((16384u * 256u / (uint32_t)drive_q8) * (uint32_t)(32768 + (dirt >> 1)) >> 15);
        int32_t undrive_bp_q14 = (int32_t)(16384u * 256u / (uint32_t)drive_q8);
        int32_t mode = clampi(wasp_mode_q8, 0, 768);
        int32_t wet = chain_wet_q15;
        if (lfo_target == LT_WET) wet = clampi(wet + lfo, 0, 32767);
        int32_t vol = lfo_target == LT_VOLUME ? 32767 - ((lfo < 0 ? -lfo : lfo) * 3 >> 2) : 32767;

        /* ---- the chain: each effect's block values, then sample by sample through all fourteen */
        fxblk_t kb[NFX];
        uint32_t ninc = note_inc2;
        for (uint32_t i = 0; i < NFX; i++) fx_prep(&roll_cur.fx[i], &fx_st[i], i, &kb[i], ninc);
        int32_t makeup = roll_cur.makeup_q12, dryb[HB];
        for (uint32_t i = 0; i < h; i++) dryb[i] = hb[i] = ((hb[i] >> 2) * VOICE_AMP) >> 13;   /* (four voices: no clip) */
        for (uint32_t j = 0; j < NFX; j++) {
            uint32_t id = roll_cur.order[j];
            if (roll_cur.fx[id].mix) fx_run(&roll_cur.fx[id], &fx_st[id], id, &kb[id], hb, h, 0);
        }
        for (uint32_t i = 0; i < h; i++) {
            int32_t dry = dryb[i], y = sig(hb[i]);
            y = clampi((y * makeup) >> 12, -131072, 131071);   /* (65535 x 16306: fits) */
            /* DC out (the folder's bias, the crusher), ~10 Hz */
            dc_a += y - (dc_a >> 9);            /* (the average kept 9 bits finer: no offset of its own, ~7 Hz) */
            y -= dc_a >> 9;
            y = mixq(dry, sig(y), wet);
            y = m15(sig(y), xfade);
            /* the Wasp: a state-variable filter (TPT) with the CMOS dirt inside */
            int32_t xin = (softq((y * drive_q8) >> 8) * undrive_q14) >> 14;   /* (65535 x 1536; 32767 x 24576: fit) */
            int32_t hpo = (int32_t)(((int64_t)(xin - (int32_t)(((kq + g) * sv1) >> 16) - sv2) * inv) >> 16);
            int32_t bp = (int32_t)((g * hpo) >> 16) + sv1;
            int32_t bpn = (softq((clampi(bp, -262143, 262143) * drive_q8) >> 8) * undrive_bp_q14) >> 14;
            bp += (int32_t)(((int64_t)dirt * (bpn - bp)) >> 15);
            int32_t lp = (int32_t)((g * bp) >> 16) + sv2;
            sv1 = clampi((int32_t)((g * hpo) >> 16) + bp, -1048576, 1048575);
            sv2 = clampi((int32_t)((g * bp) >> 16) + lp, -1048576, 1048575);
            int32_t bpo = (int32_t)((bp * kq) >> 16), notch = lp + hpo, o;
            if (mode < 256) o = lp + (((bpo - lp) * mode) >> 8);
            else if (mode < 512) o = bpo + (((hpo - bpo) * (mode - 256)) >> 8);
            else o = hpo + (((notch - hpo) * (mode - 512)) >> 8);
            y = sig(o);
            dc_b += y - (dc_b >> 9);            /* (and again after the Wasp: its dirt may lean) */
            y = m15(sig(y - (dc_b >> 9)), vol);
            /* the leveler: quick for the first 0.8 s of sound after a roll, then slow (no pumping) */
            int32_t y4 = clampi(y, -131071, 131071) >> 4, sq = y4 * y4;   /* (power / 256) */
            if (settle > 0) lev_ms += (clampi(sq, 0, 0x3FFFFFFF) - lev_ms) >> 9;
            else lev_ms += (clampi(sq, 0, 0x3FFFFFFF) - lev_ms) >> 11;
            /* the limiter: a peak follower, quick up, slow down; then a soft ceiling at about -6 dB */
            y = (y * lev_gain) >> 12;
            int32_t a = y < 0 ? -y : y;
            if (a > lim_env) lim_env += (a - lim_env) >> 1; else lim_env -= lim_env >> 12;
            if (lim_env > 12000) y = mul15(y, (int32_t)(393216000u / (uint32_t)lim_env));
            y = mul15(softq(y * 2), 16000);
            hb[i] = y;
        }
        /* the leveler's gain, once a block: towards LEVEL_TARGET, only while something sounds */
        {
            uint32_t rms = isqrt32((uint32_t)lev_ms) << 4;
            if (rms > 400u) {
                int32_t target = clampi((int32_t)((uint32_t)LEVEL_TARGET * 4096u / rms), 1434, 11469);   /* 0.35 .. 2.8 */
                if (settle > 0) { lev_gain += (target - lev_gain) >> 4; settle -= (int32_t)h; }
                else lev_gain += (target - lev_gain) >> 9;
            }
            level_pub = (int32_t)rms;
            gain_pub = lev_gain;
        }
        /* ---- back up to 44.1 kHz (each sample, and the one halfway to it), both sides */
        for (uint32_t i = 0; i < n; i++) {
            uint32_t j = i >> 1;
            int32_t v = (i & 1u) ? hb[j] : ((j ? hb[j - 1u] : last) + hb[j]) >> 1;
            out[2u * (b + i)] += v;
            out[2u * (b + i) + 1u] += v;
        }
        last = hb[h - 1u];
    }
    /* the scope (HOME): what comes out, from an upward zero crossing */
    static uint32_t scope_hold;
    if (++scope_hold >= 6u) {
        for (uint32_t i = 1; i + SCOPE_N <= frames; i++)
            if (out[2u * (i - 1u)] < 0 && out[2u * i] >= 0) {
                for (uint32_t j = 0; j < SCOPE_N; j++) scope[j] = (int16_t)clampi(out[2u * (i + j)], -32767, 32767);
                scope_seq++;
                scope_hold = 0;
                break;
            }
    }
}
