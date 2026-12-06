/*
 * SineFx — sound engine
 *
 * Signal path:
 *   4 sine voices -> 14 effects in series (order + settings rolled by FX)
 *   -> Wasp-style 12 dB multimode filter -> makeup gain -> leveler -> limiter
 *
 * Plain portable C (float). No dynamic memory. All big buffers are int16
 * and the long delays run at half sample rate to save RAM.
 */
#ifndef SINEFX_DSP_H
#define SINEFX_DSP_H

#include <stdint.h>

#ifndef SFX_SR
#define SFX_SR 44100.0f
#endif

#define SFX_VOICES   4
#define SFX_NUM_FX   14
#define SFX_FX_PARAMS 6
#define SFX_HISTORY  8

/* Effect ids (also the display names, see sfx_fx_name) */
enum {
    FX_FOLD = 0,  /* wavefolder                       */
    FX_DRIVE,     /* tanh overdrive                   */
    FX_SUB,       /* flip-flop sub-octave             */
    FX_RING,      /* ring mod tuned to the note       */
    FX_SHIFT,     /* Bode-style frequency shifter     */
    FX_CRUSH,     /* bitcrusher + rate reducer        */
    FX_VOWEL,     /* formant filter                   */
    FX_PHASER,
    FX_CHORUS,
    FX_FLANGER,
    FX_SLICER,    /* tempo-synced rhythmic gate       */
    FX_TAPE,      /* tape delay with wow & flutter    */
    FX_REVERSE,   /* reverse delay                    */
    FX_REVERB     /* small plate                      */
};

typedef struct {
    uint8_t type;
    float   amount;              /* 0..1, how strongly it was rolled (for the GUI bar) */
    float   mix;                 /* 0..1 dry/wet                                    */
    float   p[SFX_FX_PARAMS];    /* rolled settings, meaning depends on type         */
    float   s[8];                /* small running state (filters, phases)            */
} SfxFx;

/* One roll = everything needed to bring a sound back (used by HISTORY) */
typedef struct {
    uint8_t order[SFX_NUM_FX];
    SfxFx   fx[SFX_NUM_FX];      /* indexed by effect id, not by position          */
    float   makeup;              /* gain set by the test-tone measurement          */
} SfxRoll;

typedef struct {
    float a, d, s, r;            /* seconds / level */
} SfxAdsr;

/* User-facing settings (EDIT / ENV / LFO / FX pages) */
typedef struct {
    /* EDIT: Wasp filter + sine */
    float cutoff;     /* 0..1 (20 Hz .. 18 kHz, exponential) */
    float res;        /* 0..1                                */
    float mode;       /* 0..3 morph LP -> BP -> HP -> NOTCH  */
    float dirt;       /* 0..1 Wasp overdrive character       */
    float env_amt;    /* -1..1 filter envelope amount        */
    int   octave;     /* -2..2                               */
    float glide;      /* seconds                             */
    /* ENV */
    SfxAdsr amp_env;
    SfxAdsr flt_env;
    /* LFO */
    float lfo_rate;   /* Hz                                  */
    float lfo_depth;  /* 0..1                                */
    int   lfo_target; /* 0 cutoff, 1 pitch, 2 chain wet      */
    float chain_wet;  /* 0..1 global wet of the whole chain  */
    /* FX */
    float wildness;   /* 0..1 GENTLE .. WILD                 */
    float bpm;        /* for slicer / tape sync              */
} SfxSettings;

typedef struct SfxEngine SfxEngine;

/* lifecycle */
void        sfx_init(SfxEngine *e, uint32_t seed);
SfxEngine  *sfx_engine_static(void);          /* one static instance, no malloc */
SfxSettings*sfx_settings(SfxEngine *e);

/* playing */
void sfx_note_on(SfxEngine *e, int midi_note, float velocity);
void sfx_note_off(SfxEngine *e, int midi_note);
void sfx_all_off(SfxEngine *e);

/* FX button */
#define SFX_ROLL_ALL         0   /* new order + new settings           */
#define SFX_ROLL_KEEP_ORDER  1   /* SEL = LOCK: only new settings      */
#define SFX_ROLL_ORDER_ONLY  2   /* SEL+FX: only shuffle the order     */
void sfx_roll(SfxEngine *e, int how);

/* HISTORY: 0 = current, 1 = previous roll, ... up to SFX_HISTORY-1 */
int  sfx_history_count(const SfxEngine *e);
void sfx_history_recall(SfxEngine *e, int steps_back);

/* GUI read-only access to the chain */
const uint8_t *sfx_order(const SfxEngine *e);
const SfxFx   *sfx_fx(const SfxEngine *e, int fx_id);
const char    *sfx_fx_name(int fx_id);
float          sfx_makeup_db(const SfxEngine *e);

/* audio: mono float out, n samples */
void sfx_render(SfxEngine *e, float *out, int n);

#endif
