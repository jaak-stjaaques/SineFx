/*
 * SineFx — sound engine. See sinefx_dsp.h for the signal path.
 */
#include "sinefx_dsp.h"
#include <math.h>
#include <string.h>

#define PI_F      3.14159265f
#define TWO_PI_F  6.28318531f
#define CTRL_N    16                     /* control-rate block (envelopes, LFO, filter coef) */
#define VOICE_AMP 0.30f                  /* level of one voice at full velocity              */

/* ---- big buffers (int16, scale 1/16384 => +-2.0 headroom) ---------------- */
#define CHORUS_LEN   2048                /* full rate, ~46 ms                 */
#define FLANGER_LEN  512                 /* full rate, ~11 ms                 */
#define TAPE_LEN     16384               /* half rate, ~0.74 s                */
#define REV_LEN      12288               /* half rate, ~0.56 s                */
#define VERB_L0 1117
#define VERB_L1 1381
#define VERB_L2 1607
#define VERB_L3 1867
#define VERB_AP0 225
#define VERB_AP1 341

typedef struct { int16_t *buf; int len; int w; } Line;

typedef struct {
    int     note;
    float   freq, target, phase;
    float   vel;
    float   env;  int stage;   /* 0 off, 1 att, 2 dec, 3 sus, 4 rel */
    uint32_t age;
} Voice;

struct SfxEngine {
    SfxSettings set;
    Voice    v[SFX_VOICES];
    uint32_t age;
    float    last_hz;          /* pitch of the latest note (ring mod, shifter) */

    SfxRoll  cur;              /* chain being played                 */
    SfxRoll  pending;          /* chain waiting for the crossfade     */
    volatile int pending_flag;
    float    xfade;            /* 0..1 gain used while swapping       */

    SfxRoll  hist[SFX_HISTORY];
    int      hist_n, hist_head;

    uint32_t rng;

    /* filter + envelopes + lfo */
    float    fenv; int fstage; int notes_down;
    float    lfo_ph;
    float    svf_s1, svf_s2, svf_g, svf_k;
    float    ctrl_wet, ctrl_pitch;
    int      ctrl_cnt;

    /* output stage */
    float    lev_rms, lev_gain, lim_env, makeup_lin;
    int      settle;
    float    dc_x, dc_y;       /* DC blocker after the chain */           /* samples of quick leveling left after a roll */

    /* effect memory */
    int16_t  chorus_buf[CHORUS_LEN];
    int16_t  flanger_buf[FLANGER_LEN];
    int16_t  tape_buf[TAPE_LEN];
    int16_t  rev_buf[REV_LEN];
    int16_t  verb_buf[VERB_L0 + VERB_L1 + VERB_L2 + VERB_L3 + VERB_AP0 + VERB_AP1];
    Line     chorus, flanger, tape, rev, verb[4], ap[2];
    float    tape_half_acc, rev_half_acc;  /* averaging for half-rate writes */
    int      half_phase;
    float    tape_fb, rev_fb;              /* last outputs fed back          */
    float    rev_pos[2];  float rev_start[2];
    float    slicer_t;                     /* position in samples            */
};

static SfxEngine g_engine;
float sfx_hilb_state[2][4][4];   /* frequency shifter all-pass memory */
int   sfx_test_no_level;
SfxRoll *sfx_test_cur(SfxEngine *e);         /* desktop test only: 1 = skip makeup + leveler */
SfxEngine *sfx_engine_static(void) { return &g_engine; }
SfxSettings *sfx_settings(SfxEngine *e) { return &e->set; }

static const char *k_names[SFX_NUM_FX] = {
    "FOLD", "DRIVE", "SUB", "RING", "SHIFT", "CRUSH", "VOWEL",
    "PHASER", "CHORUS", "FLANGE", "SLICE", "TAPE", "REVERSE", "VERB"
};
const char *sfx_fx_name(int id) { return (id >= 0 && id < SFX_NUM_FX) ? k_names[id] : "?"; }

/* ---------------------------------------------------------------- helpers */
static inline float clampf(float x, float lo, float hi) { return x < lo ? lo : (x > hi ? hi : x); }

/* tanh-like soft clip, exact enough and cheap */
static inline float soft(float x) {
    x = clampf(x, -3.f, 3.f);
    return x * (27.f + x * x) / (27.f + 9.f * x * x);
}

/* sine from a 1024 table */
#define SIN_N 1024
static float s_sin[SIN_N + 1];
static int   s_sin_ready;
static void sin_init(void) {
    if (s_sin_ready) return;
    for (int i = 0; i <= SIN_N; i++) s_sin[i] = sinf(TWO_PI_F * i / SIN_N);
    s_sin_ready = 1;
}
/* phase in cycles (any value) */
static inline float fsin(float ph) {
    ph -= floorf(ph);
    float x = ph * SIN_N; int i = (int)x; float f = x - i;
    return s_sin[i] + f * (s_sin[i + 1] - s_sin[i]);
}

static uint32_t rnd_u(SfxEngine *e) {           /* xorshift32 */
    uint32_t x = e->rng; x ^= x << 13; x ^= x >> 17; x ^= x << 5; e->rng = x; return x;
}
static float rnd(SfxEngine *e) { return (rnd_u(e) >> 8) * (1.0f / 16777216.0f); }

static inline int16_t to16(float x) { x = clampf(x, -1.99f, 1.99f); return (int16_t)(x * 16384.f); }
static inline float   from16(int16_t s) { return s * (1.f / 16384.f); }

static void line_init(Line *l, int16_t *buf, int len) { l->buf = buf; l->len = len; l->w = 0; memset(buf, 0, sizeof(int16_t) * len); }
static inline void line_push(Line *l, float x) { l->buf[l->w] = to16(x); if (++l->w >= l->len) l->w = 0; }
/* read d samples back (fractional, d >= 1) */
static inline float line_read(const Line *l, float d) {
    float pos = (float)l->w - d;
    while (pos < 0) pos += l->len;
    int i = (int)pos; float f = pos - i; int j = i + 1; if (j >= l->len) j = 0;
    if (i >= l->len) i -= l->len;
    return from16(l->buf[i]) + f * (from16(l->buf[j]) - from16(l->buf[i]));
}
static inline float line_tap(const Line *l, int d) { int i = l->w - d; if (i < 0) i += l->len; return from16(l->buf[i]); }

/* -------------------------------------------------------------- the roll */
/* Ring-mod ratios (to the played note): octaves, fifths, bells, near-unison beats */
static const float k_ring_ratio[] = { 0.5f, 1.0f, 1.5f, 2.0f, 3.0f, 0.25f, 1.007f, 2.01f, 2.76f, 3.53f, 5.4f, 0.71f };
/* Formants (F1, F2) for A E I O U */
static const float k_vowel[5][2] = { {800, 1150}, {400, 1700}, {300, 2200}, {450, 800}, {330, 650} };
/* Tape times in beats */
static const float k_tape_beats[] = { 0.25f, 0.375f, 0.5f, 0.75f, 1.0f / 3.0f, 0.666f };

static void roll_params(SfxEngine *e, SfxFx *f, int id) {
    float w = clampf(e->set.wildness, 0.f, 1.f);
    float r;
    memset(f, 0, sizeof(*f));
    f->type = (uint8_t)id;

    /* how strong: some effects land almost dry so every roll sounds different */
    float p_quiet = 0.40f - 0.25f * w;
    float amt;
    if (rnd(e) < p_quiet) amt = 0.12f * rnd(e);
    else { r = rnd(e); amt = 0.15f + 0.85f * powf(r, 1.6f - 1.1f * w); }
    f->amount = amt;

    switch (id) {
    case FX_FOLD:
        f->p[0] = 1.f + amt * (2.f + 5.f * w);           /* gain */
        f->p[1] = (rnd(e) - 0.5f) * 0.8f * amt;           /* bias -> even harmonics */
        f->mix  = amt < 0.12f ? amt : 0.5f + 0.5f * amt;
        break;
    case FX_DRIVE:
        f->p[0] = 1.f + amt * amt * 18.f;
        f->mix  = 0.3f + 0.7f * amt;
        break;
    case FX_SUB:
        f->p[0] = rnd(e) < 0.7f ? 1.f : 2.f;               /* 1 = -1 oct, 2 = -2 oct */
        f->p[1] = 0.01f + 0.2f * rnd(e);                   /* roundness */
        f->mix  = amt * 0.9f;
        break;
    case FX_RING: {
        int n = sizeof(k_ring_ratio) / sizeof(k_ring_ratio[0]);
        int i = (int)(rnd(e) * (w > 0.5f ? n : 8)); if (i >= n) i = n - 1;
        f->p[0] = k_ring_ratio[i];
        f->mix  = amt * 0.85f;
        break; }
    case FX_SHIFT: {
        float sign = rnd(e) < 0.5f ? -1.f : 1.f;
        r = rnd(e);
        if (r < 0.55f)      f->p[0] = sign * (0.3f + 6.f * rnd(e));          /* slow beating */
        else if (r < 0.85f) f->p[0] = sign * (10.f + 60.f * rnd(e));         /* dissonant    */
        else                f->p[0] = sign * (80.f + 400.f * rnd(e) * w);    /* metallic     */
        f->p[1] = rnd(e) * 0.55f * amt;                                      /* feedback     */
        f->mix  = 0.25f + 0.6f * amt;
        break; }
    case FX_CRUSH:
        f->p[0] = 12.f - amt * (4.f + 5.f * w);           /* bits  */
        f->p[1] = 1.f + floorf(amt * amt * (6.f + 18.f * w)); /* hold */
        f->mix  = 0.4f + 0.6f * amt;
        break;
    case FX_VOWEL:
        f->p[0] = (float)(int)(rnd(e) * 5) ;
        f->p[1] = (float)(int)(rnd(e) * 5);
        f->p[2] = 0.05f + 1.5f * rnd(e) * rnd(e);          /* morph rate Hz */
        f->p[3] = 3.f + 9.f * rnd(e);                      /* Q */
        if (f->p[0] > 4) f->p[0] = 4;
        if (f->p[1] > 4) f->p[1] = 4;
        f->mix  = amt;
        break;
    case FX_PHASER:
        f->p[0] = 0.05f + 2.5f * rnd(e) * rnd(e);
        f->p[1] = 0.3f + 0.7f * rnd(e);                    /* depth */
        f->p[2] = 0.75f * amt * rnd(e);                    /* feedback */
        f->p[3] = 250.f + 1800.f * rnd(e);                 /* center Hz */
        f->mix  = 0.5f * amt + 0.1f * (amt > 0.12f);
        break;
    case FX_CHORUS:
        f->p[0] = 0.1f + 1.4f * rnd(e);
        f->p[1] = 1.f + 6.f * amt;                         /* depth ms */
        f->mix  = 0.55f * amt;
        break;
    case FX_FLANGER:
        f->p[0] = 0.04f + 0.8f * rnd(e) * rnd(e);
        f->p[1] = 0.3f + 2.5f * rnd(e);                    /* base ms */
        f->p[2] = 0.3f + 4.f * rnd(e);                     /* sweep ms */
        f->p[3] = (rnd(e) - 0.5f) * 1.7f * amt;            /* feedback +- */
        f->mix  = 0.5f * amt;
        break;
    case FX_SLICER: {
        static const float divs[] = { 0.5f, 1.f, 1.f, 2.f };   /* 32nd, 16th, 16th, 8th */
        f->p[0] = divs[rnd_u(e) & 3];
        uint32_t bits = rnd_u(e) | rnd_u(e);                 /* dense pattern */
        if (rnd(e) < 0.5f) bits |= 0x1111u;                  /* keep the downbeats */
        f->p[1] = (float)(bits & 0xFFFFu);
        f->p[2] = 0.0f + 0.4f * rnd(e);                      /* how low the gate falls */
        f->mix  = amt < 0.12f ? 0.f : amt * (0.4f + 0.6f * w);
        {   /* energy left after gating -> makeup in p[3] */
            int on = 0; for (int k = 0; k < 16; k++) on += (bits >> k) & 1u;
            float duty = on / 16.f * 0.7f;
            float fl = 1.f - f->mix * (1.f - f->p[2]);       /* gain when closed */
            float pw = duty + (1.f - duty) * fl * fl;
            f->p[3] = clampf(1.f / sqrtf(pw), 1.f, 2.5f);
        }
        break; }
    case FX_TAPE: {
        int n = sizeof(k_tape_beats) / sizeof(k_tape_beats[0]);
        int i = (int)(rnd(e) * n); if (i >= n) i = n - 1;
        f->p[0] = k_tape_beats[i];                         /* beats */
        f->p[1] = 0.15f + 0.6f * rnd(e) * (0.5f + 0.5f * amt); /* feedback */
        f->p[2] = 0.2f + 4.f * rnd(e) * w;                  /* wow depth (half-rate samples) */
        f->p[3] = 0.4f + 0.6f * rnd(e);                     /* tone (lp coef) */
        f->mix  = 0.55f * amt;
        break; }
    case FX_REVERSE:
        f->p[0] = 1500.f + 4300.f * rnd(e);                 /* chunk, half-rate samples (70-260 ms) */
        f->p[1] = 0.45f * rnd(e);                           /* feedback */
        f->mix  = 0.65f * amt;
        break;
    case FX_REVERB:
        f->p[0] = 0.55f + 0.38f * rnd(e);                   /* decay */
        f->p[1] = 0.15f + 0.6f * rnd(e);                    /* damping */
        f->mix  = 0.55f * amt;
        break;
    }
}

/* ------------------------------------------------------- per-effect DSP */
/* in: x, returns y. 'measure' = 1 while running the silent test tone. */
static float fx_tick(SfxEngine *e, SfxFx *f, float x, int measure) {
    float *s = f->s, m = f->mix, y;
    switch (f->type) {
    case FX_FOLD:
        y = 0.5f * fsin(0.25f * (f->p[0] * x * 2.f + f->p[1]));  /* sin(pi/2*..) */
        return x + m * (y - x);
    case FX_DRIVE:
        y = soft(f->p[0] * x * 2.f) * 0.5f;
        return x + m * (y - x);
    case FX_SUB: {
        /* s0 last input, s1 flip-flop 1, s2 flip-flop 2, s3 smoothed square, s4 envelope */
        if (x > 0.f && s[0] <= 0.f) { s[1] = -s[1] + (s[1] == 0.f); if (s[1] > 0.f) s[2] = -s[2] + (s[2] == 0.f); }
        s[0] = x;
        float sq = (f->p[0] > 1.5f ? (s[2] > 0 ? 1.f : -1.f) : (s[1] > 0 ? 1.f : -1.f));
        s[3] += f->p[1] * (sq - s[3]);
        float a = fabsf(x); s[4] += (a > s[4] ? 0.01f : 0.0005f) * (a - s[4]);
        return x + m * s[3] * s[4] * 1.4f;
    }
    case FX_RING: {
        float hz = e->last_hz * f->p[0];
        s[0] += hz / SFX_SR; if (s[0] >= 1.f) s[0] -= 1.f;
        y = x * fsin(s[0]) * 1.41f;
        return x + m * (y - x);
    }
    case FX_SHIFT: {
        /* Hilbert pair (Niemitalo), states s[0..7] are not enough -> use a static
           layout: we keep 2 paths x 4 stages x (x1,x2,y1,y2) in a side table */
        static const float ca[4] = { 0.6923878f, 0.9360654f, 0.9882295f, 0.9987488f };
        static const float cb[4] = { 0.4021921f, 0.8561711f, 0.9722910f, 0.9952885f };
        float in = x + f->p[1] * s[1];
        float a = in, b = in;
        for (int k = 0; k < 4; k++) {
            float *h = sfx_hilb_state[0][k];
            float o = ca[k] * (a + h[3]) - h[1];
            h[1] = h[0]; h[0] = a; h[3] = h[2]; h[2] = o; a = o;
            h = sfx_hilb_state[1][k];
            o = cb[k] * (b + h[3]) - h[1];
            h[1] = h[0]; h[0] = b; h[3] = h[2]; h[2] = o; b = o;
        }
        float bd = s[2]; s[2] = b;                 /* one-sample delay on path B */
        s[0] += f->p[0] / SFX_SR; s[0] -= floorf(s[0]);
        y = a * fsin(s[0] + 0.25f) - bd * fsin(s[0]);
        s[1] = soft(y);
        return x + m * (y - x);
    }
    case FX_CRUSH: {
        /* s0 hold counter, s1 held value, s2 level follower.
           Steps are scaled to the signal level, so quiet input is crushed, never silenced. */
        float a = fabsf(x); s[2] += (a > s[2] ? 0.01f : 0.0002f) * (a - s[2]);
        if (--s[0] <= 0.f) { s[0] = f->p[1]; s[1] = x; }
        float sc = 1.5f * s[2] + 1e-4f;
        float q = (float)(1 << ((int)f->p[0] - 1));
        y = floorf(s[1] / sc * q + 0.5f) / q * sc;
        return x + m * (y - x);
    }
    case FX_VOWEL: {
        /* two SVF band-passes; s0..s3 states, s4 morph phase */
        s[4] += f->p[2] / SFX_SR; if (s[4] >= 1.f) s[4] -= 1.f;
        float t = 0.5f - 0.5f * fsin(s[4] + 0.25f);
        int va = (int)f->p[0], vb = (int)f->p[1];
        float out = 0.f;
        for (int k = 0; k < 2; k++) {
            float fc = k_vowel[va][k] + t * (k_vowel[vb][k] - k_vowel[va][k]);
            float g = 2.f * fsin(0.5f * fc / SFX_SR);      /* Chamberlin: 2 sin(pi fc/fs) */
            float q = 1.f / f->p[3];
            float lp = s[k * 2], bp = s[k * 2 + 1];
            lp += g * bp; float hp = x - lp - q * bp; bp += g * hp;
            s[k * 2] = lp; s[k * 2 + 1] = bp;
            out += bp * q * (k == 0 ? 2.2f : 1.6f);
        }
        return x + m * (out - x);
    }
    case FX_PHASER: {
        /* s0 lfo, s1..s4 allpass states, s5 feedback */
        s[0] += f->p[0] / SFX_SR; if (s[0] >= 1.f) s[0] -= 1.f;
        float fc = f->p[3] * (1.f + 0.9f * f->p[1] * fsin(s[0]));
        float wv = PI_F * fc / SFX_SR;
        float a = (1.f - wv) / (1.f + wv);
        float u = x + f->p[2] * s[5];
        for (int k = 1; k <= 4; k++) { float o = -a * u + s[k]; s[k] = u + a * o; u = o; }
        s[5] = u;
        return x + m * (u - x);
    }
    case FX_CHORUS: {
        line_push(&e->chorus, x);
        s[0] += f->p[0] / SFX_SR; if (s[0] >= 1.f) s[0] -= 1.f;
        float base = 0.012f * SFX_SR, dep = f->p[1] * 0.001f * SFX_SR;
        float w3 = 0.f;
        for (int k = 0; k < 3; k++) w3 += line_read(&e->chorus, base + dep * (0.5f + 0.5f * fsin(s[0] + k * 0.333f)));
        w3 *= 0.42f;
        return x * (1.f - 0.5f * m) + m * w3;
    }
    case FX_FLANGER: {
        s[0] += f->p[0] / SFX_SR; if (s[0] >= 1.f) s[0] -= 1.f;
        float d = (f->p[1] + f->p[2] * (0.5f + 0.5f * fsin(s[0]))) * 0.001f * SFX_SR;
        if (d < 1.f) d = 1.f;
        if (d > FLANGER_LEN - 2) d = FLANGER_LEN - 2;
        float wv = line_read(&e->flanger, d);
        line_push(&e->flanger, x + f->p[3] * wv);
        return x * (1.f - 0.5f * m) + m * wv * (1.f - 0.4f * fabsf(f->p[3]));
    }
    case FX_SLICER: {
        if (measure) return x;
        float step = 60.f / e->set.bpm / 4.f * f->p[0] * SFX_SR;
        e->slicer_t += 1.f;
        float pos = e->slicer_t / step;
        int i = ((int)pos) & 15;
        float frac = pos - floorf(pos);
        uint32_t bits = (uint32_t)f->p[1];
        float target = ((bits >> i) & 1u) ? (frac < 0.7f ? 1.f : f->p[2]) : f->p[2];
        s[0] += 0.004f * (target - s[0]);                  /* ~5 ms smoothing, no clicks */
        float g = 1.f - m * (1.f - s[0]);
        /* keep the average level: the gate removes energy */
        return x * g * f->p[3];
    }
    case FX_TAPE: {
        /* half-rate delay line with wow (slow) + flutter (fast) */
        float dly = f->p[0] * 60.f / e->set.bpm * (SFX_SR * 0.5f);
        if (dly > TAPE_LEN - 64) dly = TAPE_LEN - 64;
        s[0] += 0.6f / SFX_SR;  if (s[0] >= 1.f) s[0] -= 1.f;    /* wow  */
        s[1] += 7.3f / SFX_SR;  if (s[1] >= 1.f) s[1] -= 1.f;    /* flutter */
        float d = dly + f->p[2] * 8.f * fsin(s[0]) + 0.6f * f->p[2] * fsin(s[1]) + 2.f;
        float half = 0.5f * (float)e->half_phase;                /* 0 or 0.5 */
        float wet = line_read(&e->tape, d + half);
        s[2] += f->p[3] * (wet - s[2]);                          /* darker repeats */
        wet = s[2];
        float fb = soft(x + f->p[1] * wet * 1.1f);
        e->tape_half_acc += fb * 0.5f;
        if (e->half_phase) { line_push(&e->tape, e->tape_half_acc); e->tape_half_acc = 0.f; }
        return x * (1.f - 0.35f * m) + m * wet * (1.f - 0.4f * f->p[1]);
    }
    case FX_REVERSE: {
        /* two backwards readers, offset by half a chunk, hann windows */
        float L = f->p[0];
        float in = x + f->p[1] * e->rev_fb;
        e->rev_half_acc += in * 0.5f;
        if (e->half_phase) { line_push(&e->rev, e->rev_half_acc); e->rev_half_acc = 0.f; }
        float out = 0.f;
        for (int k = 0; k < 2; k++) {
            e->rev_pos[k] += 0.5f;
            if (e->rev_pos[k] >= L) e->rev_pos[k] -= L;
            float ph = e->rev_pos[k] / L;
            float win = 0.5f - 0.5f * fsin(ph + 0.25f);         /* hann */
            /* reading back 2*pos: the reader walks backwards through the last chunk */
            float d = 2.f * e->rev_pos[k] + 2.f;
            if (d > REV_LEN - 4) d = REV_LEN - 4;
            out += win * line_read(&e->rev, d);
        }
        e->rev_fb = out;
        return x * (1.f - 0.35f * m) + m * out * 0.9f;
    }
    case FX_REVERB: {
        /* 4-line FDN (Householder), 2 input allpasses */
        float u = x;
        for (int k = 0; k < 2; k++) {
            Line *a = &e->ap[k];
            float dv = line_tap(a, a->len - 1);
            float o = -0.6f * u + dv;
            line_push(a, u + 0.6f * o);
            u = o;
        }
        float o[4], sum = 0.f;
        for (int k = 0; k < 4; k++) { o[k] = line_tap(&e->verb[k], e->verb[k].len - 1); sum += o[k]; }
        sum *= 0.5f;
        for (int k = 0; k < 4; k++) {
            float v = (o[k] - sum) * f->p[0];
            s[k] = v + f->p[1] * (s[k] - v);                    /* one-pole damping */
            line_push(&e->verb[k], s[k] + u * 0.5f);
        }
        float wet = (o[0] - o[1] + o[2] - o[3]) * 0.55f;
        return x * (1.f - 0.4f * m) + m * wet;
    }
    }
    return x;
}

/* --------------------------------------------- volume match (test tone) */
static int is_time_fx(int t) {
    return t == FX_CHORUS || t == FX_FLANGER || t == FX_TAPE || t == FX_REVERSE || t == FX_REVERB || t == FX_SLICER;
}

static float measure_makeup(SfxEngine *e, const SfxRoll *r) {
    /* Run a sine at two pitches through the tone-shaping effects (in the rolled order)
       using a scratch copy of their state. Time effects are built to stay near unity
       and are skipped. Returns linear makeup gain. */
    static const float pitches[2] = { 110.f, 392.f };
    float hz_save = e->last_hz;
    float hs[2][4][4]; memcpy(hs, sfx_hilb_state, sizeof hs);
    float db_sum = 0.f;
    for (int pi = 0; pi < 2; pi++) {
        SfxFx tmp[SFX_NUM_FX]; memcpy(tmp, r->fx, sizeof tmp);
        for (int i = 0; i < SFX_NUM_FX; i++) memset(tmp[i].s, 0, sizeof tmp[i].s);
        memset(sfx_hilb_state, 0, sizeof sfx_hilb_state);
        e->last_hz = pitches[pi];
        float ph = 0.f, ein = 0.f, eout = 0.f;
        for (int n = 0; n < 3072; n++) {
            ph += pitches[pi] / SFX_SR;
            float x = VOICE_AMP * fsin(ph), y = x;
            for (int k = 0; k < SFX_NUM_FX; k++) {
                SfxFx *f = &tmp[r->order[k]];
                if (!is_time_fx(f->type)) y = fx_tick(e, f, y, 1);
            }
            if (n >= 1024) { ein += x * x; eout += y * y; }
        }
        db_sum += 10.f * log10f((ein + 1e-9f) / (eout + 1e-9f));
    }
    memcpy(sfx_hilb_state, hs, sizeof hs);
    e->last_hz = hz_save;
    float db = clampf(db_sum * 0.5f, -18.f, 12.f);
    return powf(10.f, db / 20.f);
}

/* ----------------------------------------------------------------- rolls */
static void apply_roll(SfxEngine *e, const SfxRoll *r) {
    e->cur = *r;
    for (int i = 0; i < SFX_NUM_FX; i++) memset(e->cur.fx[i].s, 0, sizeof e->cur.fx[i].s);
    memset(sfx_hilb_state, 0, sizeof sfx_hilb_state);
    /* clear the echoes of the old sound so the new one starts clean */
    line_init(&e->chorus, e->chorus_buf, CHORUS_LEN);
    line_init(&e->flanger, e->flanger_buf, FLANGER_LEN);
    line_init(&e->tape, e->tape_buf, TAPE_LEN);
    line_init(&e->rev, e->rev_buf, REV_LEN);
    int16_t *p = e->verb_buf;
    static const int L[4] = { VERB_L0, VERB_L1, VERB_L2, VERB_L3 };
    for (int k = 0; k < 4; k++) { line_init(&e->verb[k], p, L[k]); p += L[k]; }
    line_init(&e->ap[0], p, VERB_AP0); p += VERB_AP0;
    line_init(&e->ap[1], p, VERB_AP1);
    e->tape_half_acc = e->rev_half_acc = e->tape_fb = e->rev_fb = 0.f;
    e->rev_pos[0] = 0.f; e->rev_pos[1] = e->cur.fx[FX_REVERSE].p[0] * 0.5f;
    e->makeup_lin = r->makeup;
    e->settle = (int)(0.8f * SFX_SR);
}

static void hist_push(SfxEngine *e, const SfxRoll *r) {
    e->hist_head = (e->hist_head + 1) % SFX_HISTORY;
    e->hist[e->hist_head] = *r;
    if (e->hist_n < SFX_HISTORY) e->hist_n++;
}

static void make_roll(SfxEngine *e, SfxRoll *out, const SfxRoll *prev, int how) {
    if (how != SFX_ROLL_ORDER_ONLY) {
        for (int i = 0; i < SFX_NUM_FX; i++) roll_params(e, &out->fx[i], i);
    } else memcpy(out->fx, prev->fx, sizeof out->fx);

    if (how == SFX_ROLL_KEEP_ORDER) memcpy(out->order, prev->order, sizeof out->order);
    else {
        for (int i = 0; i < SFX_NUM_FX; i++) out->order[i] = (uint8_t)i;
        for (int i = SFX_NUM_FX - 1; i > 0; i--) {
            int j = (int)(rnd_u(e) % (uint32_t)(i + 1));
            uint8_t t = out->order[i]; out->order[i] = out->order[j]; out->order[j] = t;
        }
    }
    out->makeup = measure_makeup(e, out);
}

void sfx_roll(SfxEngine *e, int how) {
    SfxRoll r;
    make_roll(e, &r, &e->cur, how);
    hist_push(e, &r);
    e->pending = r;
    e->pending_flag = 1;
}

int sfx_history_count(const SfxEngine *e) { return e->hist_n; }
void sfx_history_recall(SfxEngine *e, int back) {
    if (back < 0 || back >= e->hist_n) return;
    int i = (e->hist_head - back + SFX_HISTORY) % SFX_HISTORY;
    e->pending = e->hist[i];
    e->pending_flag = 1;
}

SfxRoll *sfx_test_cur(SfxEngine *e) { return &e->cur; }
const uint8_t *sfx_order(const SfxEngine *e) { return e->cur.order; }
const SfxFx   *sfx_fx(const SfxEngine *e, int id) { return &e->cur.fx[id]; }
float sfx_makeup_db(const SfxEngine *e) { return 20.f * log10f(e->cur.makeup); }

/* ------------------------------------------------------------- init */
void sfx_init(SfxEngine *e, uint32_t seed) {
    sin_init();
    memset(e, 0, sizeof *e);
    e->rng = seed ? seed : 0x5EED1234u;
    SfxSettings *s = &e->set;
    s->cutoff = 0.72f; s->res = 0.25f; s->mode = 0.f; s->dirt = 0.25f; s->env_amt = 0.25f;
    s->octave = 0; s->glide = 0.f;
    s->amp_env = (SfxAdsr){ 0.005f, 0.4f, 0.7f, 0.5f };
    s->flt_env = (SfxAdsr){ 0.005f, 0.35f, 0.0f, 0.4f };
    s->lfo_rate = 0.5f; s->lfo_depth = 0.f; s->lfo_target = 0;
    s->chain_wet = 1.f; s->wildness = 0.5f; s->bpm = 120.f;
    e->last_hz = 220.f;
    e->lev_gain = 1.f; e->lev_rms = 0.f; e->xfade = 1.f;
    SfxRoll r; memset(&r, 0, sizeof r);
    for (int i = 0; i < SFX_NUM_FX; i++) r.order[i] = (uint8_t)i;
    make_roll(e, &r, &r, SFX_ROLL_ALL);
    hist_push(e, &r);
    apply_roll(e, &r);
}

/* ------------------------------------------------------------- voices */
static float mtof(float n) { return 440.f * powf(2.f, (n - 69.f) / 12.f); }

void sfx_note_on(SfxEngine *e, int note, float vel) {
    int best = -1; uint32_t oldest = 0xFFFFFFFFu;
    for (int i = 0; i < SFX_VOICES; i++) if (e->v[i].stage == 0) { best = i; break; }
    if (best < 0) for (int i = 0; i < SFX_VOICES; i++) if (e->v[i].age < oldest) { oldest = e->v[i].age; best = i; }
    Voice *v = &e->v[best];
    float hz = mtof((float)(note + 12 * e->set.octave));
    v->note = note; v->target = hz; v->vel = vel;
    if (e->set.glide <= 0.f || v->freq <= 0.f) v->freq = hz;
    v->stage = 1; v->age = ++e->age;
    e->last_hz = hz;
    e->fstage = 1; e->notes_down++;
}

void sfx_note_off(SfxEngine *e, int note) {
    for (int i = 0; i < SFX_VOICES; i++)
        if (e->v[i].note == note && e->v[i].stage && e->v[i].stage < 4) e->v[i].stage = 4;
    if (e->notes_down > 0) e->notes_down--;
    if (e->notes_down == 0 && e->fstage && e->fstage < 4) e->fstage = 4;
}

void sfx_all_off(SfxEngine *e) {
    for (int i = 0; i < SFX_VOICES; i++) if (e->v[i].stage) e->v[i].stage = 4;
    e->notes_down = 0; if (e->fstage) e->fstage = 4;
}

/* exponential-ish ADSR step for one control block */
static float env_step(float env, int *stage, const SfxAdsr *a, float dt) {
    switch (*stage) {
    case 1: env += dt / (a->a > 0.001f ? a->a : 0.001f); if (env >= 1.f) { env = 1.f; *stage = 2; } break;
    case 2: env += (a->s - env) * (1.f - expf(-dt * 4.f / (a->d > 0.005f ? a->d : 0.005f)));
            if (fabsf(env - a->s) < 0.001f) { env = a->s; *stage = 3; } break;
    case 3: env = a->s; break;
    case 4: env -= env * (1.f - expf(-dt * 5.f / (a->r > 0.005f ? a->r : 0.005f)));
            if (env < 0.0005f) { env = 0.f; *stage = 0; } break;
    }
    return env;
}

/* ------------------------------------------------------------- render */
void sfx_render(SfxEngine *e, float *out, int n) {
    SfxSettings *st = &e->set;
    const float dt = CTRL_N / SFX_SR;
    for (int i = 0; i < n; i++) {
        /* ---- control rate ---- */
        if (e->ctrl_cnt-- <= 0) {
            e->ctrl_cnt = CTRL_N - 1;
            /* crossfade for a new roll */
            if (e->pending_flag) {
                e->xfade -= dt / 0.012f;
                if (e->xfade <= 0.f) { e->xfade = 0.f; apply_roll(e, &e->pending); e->pending_flag = 0; }
            } else if (e->xfade < 1.f) { e->xfade += dt / 0.012f; if (e->xfade > 1.f) e->xfade = 1.f; }

            for (int k = 0; k < SFX_VOICES; k++) {
                Voice *v = &e->v[k];
                v->env = env_step(v->env, &v->stage, &st->amp_env, dt);
                if (st->glide > 0.f) v->freq += (v->target - v->freq) * (1.f - expf(-dt / st->glide));
                else v->freq = v->target;
            }
            e->fenv = env_step(e->fenv, &e->fstage, &st->flt_env, dt);

            e->lfo_ph += st->lfo_rate * dt; e->lfo_ph -= floorf(e->lfo_ph);
            float lfo = fsin(e->lfo_ph) * st->lfo_depth;
            float cut = st->cutoff + st->env_amt * e->fenv + (st->lfo_target == 0 ? 0.5f * lfo : 0.f);
            cut = clampf(cut, 0.f, 1.f);
            float fc = 20.f * powf(900.f, cut);
            if (fc > SFX_SR * 0.45f) fc = SFX_SR * 0.45f;
            e->svf_g = tanf(PI_F * fc / SFX_SR);
            e->svf_k = 2.f - 1.96f * clampf(st->res, 0.f, 1.f);
            e->ctrl_pitch = (st->lfo_target == 1) ? powf(2.f, lfo * 0.5f) : 1.f;  /* up to +-6 semis */
            e->ctrl_wet = clampf(st->chain_wet + (st->lfo_target == 2 ? 0.5f * lfo : 0.f), 0.f, 1.f);
        }

        /* ---- voices ---- */
        float dry = 0.f;
        for (int k = 0; k < SFX_VOICES; k++) {
            Voice *v = &e->v[k];
            if (!v->stage) continue;
            v->phase += v->freq * e->ctrl_pitch / SFX_SR; if (v->phase >= 1.f) v->phase -= 1.f;
            dry += fsin(v->phase) * v->env * v->vel;
        }
        dry *= VOICE_AMP;

        /* ---- effect chain (series, rolled order) ---- */
        e->half_phase ^= 1;
        float y = dry;
        for (int k = 0; k < SFX_NUM_FX; k++) y = fx_tick(e, &e->cur.fx[e->cur.order[k]], y, 0);
        if (!sfx_test_no_level) y *= e->makeup_lin;
        /* remove DC left by the folder bias / crusher (about 10 Hz high-pass) */
        { float hp = y - e->dc_x + 0.9986f * e->dc_y; e->dc_x = y; e->dc_y = hp; y = hp; }
        y = dry + e->ctrl_wet * (y - dry);
        y *= e->xfade;

        /* ---- Wasp filter: 12 dB state-variable with CMOS-style dirt ---- */
        {
            float g = e->svf_g, k = e->svf_k;
            float drive = 1.f + 5.f * st->dirt;
            float xin = soft(y * drive) / drive * (1.f + 0.5f * st->dirt);
            float hp = (xin - (k + g) * e->svf_s1 - e->svf_s2) / (1.f + k * g + g * g);
            float bp = g * hp + e->svf_s1;
            /* the Wasp's character: the band-pass path is driven into soft clipping */
            float bpn = soft(bp * drive) / drive;
            bp = bp + st->dirt * (bpn - bp);
            float lp = g * bp + e->svf_s2;
            e->svf_s1 = g * hp + bp;
            e->svf_s2 = g * bp + lp;
            float bpo = bp * k;                       /* level-matched band-pass */
            float notch = lp + hp;
            float m = clampf(st->mode, 0.f, 3.f), o;
            if (m < 1.f)      o = lp + m * (bpo - lp);
            else if (m < 2.f) o = bpo + (m - 1.f) * (hp - bpo);
            else              o = hp + (m - 2.f) * (notch - hp);
            y = o;
        }

        /* ---- leveler: slow, only when something is playing ---- */
        {
            /* quick for the first 0.8 s of sound after a roll, then slow (no pumping) */
            int quick = e->settle > 0;
            e->lev_rms += (quick ? 0.0006f : 0.0002f) * (y * y - e->lev_rms);
            float rms = sqrtf(e->lev_rms);
            float target = e->lev_gain;
            if (rms > 0.012f) { target = clampf(0.22f / rms, 0.35f, 2.8f); if (quick) e->settle--; }
            e->lev_gain += (quick ? 0.0004f : 0.00004f) * (target - e->lev_gain);
        }
        if (!sfx_test_no_level) y *= e->lev_gain;

        /* ---- limiter + soft clip, never louder than ~ -1 dBFS ---- */
        float a = fabsf(y);
        if (a > e->lim_env) e->lim_env += 0.3f * (a - e->lim_env);
        else e->lim_env += 0.0001f * (a - e->lim_env);
        if (e->lim_env > 0.7f) y *= 0.7f / e->lim_env;
        out[i] = soft(y * 1.1f) * 0.9f;
    }
}
