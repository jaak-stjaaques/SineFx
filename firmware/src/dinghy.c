/* SPDX-License-Identifier: GPL-3.0-only */
/* SINEFX: an FM-1 firmware on Dinghy. A plain sine, fourteen effects in series, a Wasp filter at the end.
 *
 * You never edit an effect. Press FX and the whole chain is rolled again: a new order and new settings for all
 * fourteen. The effects are the sound design; the sine only gives them something to work on. The filter (after all of
 * them) and the envelopes are yours.
 *
 *   HOME  the sound, live (a scope); WILDNESS, HISTORY, CHAIN WET, GLIDE
 *   FX    PRESS: A NEW ROLL. The signal path, SINE -> the fourteen, in their order -> WASP. WILDNESS, HISTORY,
 *         CHAIN WET, LOCK.  SEL held + FX: only the order shuffled. SEL: LOCK (the order kept, new settings)
 *   EDIT  the Wasp: CUTOFF, RESONANCE, MODE (LP > BP > HP > NOTCH), DIRT. EDIT again: ENV AMOUNT, KEY TRACK, VOICES
 *   ENV   the voices' envelope (ADSR). ENV again: the Wasp's envelope
 *   LFO   TARGET, RATE, DEPTH, SHAPE. LFO again: on / off
 *   ARP   PATTERN, RATE, OCTAVES, GATE. ARP again: on / off
 *   SEQ   32 steps. REC, then keys (SEL: a rest); PLAY plays. RATE, GATE, LENGTH, AUTO ROLL (a roll every N bars)
 *   GLO   KEY, SCALE, TEMPO (GLO again: MIDI CH, SYNC)
 *   OCT- OCT+  the octave.  SAVE: the sound (the roll too) into a USER slot.  PRESETS: the sounds
 *   SELECT: WILDNESS.  ALGORITHM: back and forth through the last 8 rolls (HISTORY)
 *
 * The files: sinefx.h (the voices, the fourteen effects, the Wasp, the level; the audio interrupt), scale.h (48
 * scales), this file (the keys, the rolls, the ARP and SEQ settings, the sounds, the pages). platform.c and the
 * kit_*.h are Dinghy's. */
#include <stdint.h>
#define APP_NAME "SINEFX"
static void app_idle(void);
static void clock_rt(uint32_t st);
#define LCD_IDLE app_idle                       /* while the screen's DMA runs: MIDI in */
#define MIDI_RT_HOOK(st) clock_rt(st)           /* clock and transport as they arrive: kit_clock.h */
#define LCD_MIRROR 1                            /* FM-1 Mirror: kit_mirror.h */
#define CV_MAX (240u * 150u)
#define BACKUP_TAG0 'S'
#define BACKUP_TAG1 'X'
#include "platform.c"
#if BOARD_SMK37
#include "smk_wheel.h"
#endif

#include "kit_clock.h"
#include "sinefx.h"
#include "scale.h"

static void live_note(uint32_t on, uint32_t note, uint32_t vel);
static void live_panic(void);
static void midi_program(uint32_t p);
static void midi_cc(uint32_t n, uint32_t v);
#define MIDI_NOTE(on, note, vel) live_note(on, note, vel)
#define MIDI_PANIC() live_panic()
#define MIDI_PROGRAM(p) midi_program(p)
#define MIDI_CC(n, v) midi_cc(n, v)
#include "kit_midi.h"

static void app_audio(int32_t *out, uint32_t frames)
{
    clock_audio(frames);
    sinefx_block(out, frames);
    int32_t vol = midi_vol_q15();
    for (uint32_t i = 0; i < 2u * frames; i++) out[i] = (out[i] * (vol >> 2)) >> 13;
}

#include "kit_mirror.h"
#define BACKUP_STOP() (live_panic(), clock_stop())
#include "kit_backup.h"

/* ---------------------------------------------------------------------------------------------- settings
 * The key, the scale, the tempo, WILDNESS and LOCK are how you play, not the sound: SAVE keeps them with the MIDI
 * settings, and another sound leaves them alone. */
#define LONG_MS 700u
#define SET_VER 1u
static struct { uint8_t ver, ch, sync_int, tempo, key, scale, wild, lock; int8_t octave; } set = {SET_VER, 0, 0, 100, 0, 1, 50, 0, 0};

static char *put_num(char *p, int32_t v, int sign)
{
    char tmp[12];
    uint32_t n = 0, u = (uint32_t)(v < 0 ? -v : v);
    if (v < 0) *p++ = '-';
    else if (sign && v > 0) *p++ = '+';
    do { tmp[n++] = (char)('0' + u % 10u); u /= 10u; } while (u);
    while (n) *p++ = tmp[--n];
    *p = 0;
    return p;
}

static char *put_str(char *p, const char *s)
{
    while (*s) *p++ = *s++;
    *p = 0;
    return p;
}

static const char *const pc_names[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};

static void scale_apply(void)
{
    scale_select(set.scale);
    scale_now.transpose = (int8_t)set.key;
}

/* a played note -> the pitch that sounds: the nearest note of the scale (CHROMATIC: itself), with its cents */
static int32_t snap_pitch(int32_t note) { return scale_step_pitch(scale_note_step(note)); }
static int32_t seq_pitch_of(uint8_t note) { return snap_pitch(note); }
static int32_t lowest_note(void) { return 53 + 12 * set.octave; }   /* F3 (the lowest key), by OCT- / OCT+ */

/* ------------------------------------------------------------------------------------------------- the sound
 * What SAVE keeps: the Wasp, the envelopes, the LFO, the ARP, and the roll itself (the whole chain as it is). */
typedef struct {
    uint8_t cutoff, res, mode, dirt;            /* EDIT: 0..100, MODE 0..30 (LP 0, BP 10, HP 20, NOTCH 30) */
    int8_t env_amt;                             /* EDIT 2: -100..100 */
    uint8_t keytrack, voices, glide;            /* EDIT 2; HOME */
    uint8_t a, d, s, r;                         /* ENV: the voices */
    uint8_t fa, fd, fs, fr;                     /* ENV 2: the Wasp */
    uint8_t lfo_target, lfo_rate, lfo_depth, lfo_shape;
    uint8_t lfo_on, wet, arp_pattern, arp_rate;
    uint8_t arp_octaves, arp_gate, arp_on, pad;
    roll_t roll;
} patch_t;
static patch_t pat;

#define FACTORY 8u
#define USERS 8u
static const char *const factory_names[FACTORY] = {
    "FIRST LIGHT", "RUST BELL", "TAPE GHOST", "BROKEN RADIO", "GLASS WASP", "UNDERTOW", "STATIC CHOIR", "PAPER MOON"
};
/* a factory sound: its settings, and the seed and WILDNESS its roll comes from (the same roll every time) */
typedef struct {
    uint8_t cutoff, res, mode, dirt; int8_t env_amt; uint8_t keytrack, voices, glide;
    uint8_t a, d, s, r, fa, fd, fs, fr;
    uint8_t lfo_target, lfo_rate, lfo_depth, lfo_shape, lfo_on, wet, arp_pattern, arp_rate;
    uint8_t arp_octaves, arp_gate, arp_on, wild;
    uint32_t seed;
} factory_t;
static const factory_t factory[FACTORY] = {
    /* cut res mode dirt env kt  v glide | a  d   s   r  | fa fd fs fr | lfo: tgt rate dep shp on | wet arp: pat rate oct gate on | wild seed */
    {70, 25, 0, 20, 20, 30, 4, 0,   2, 40, 70, 45,  2, 35, 0, 40,  LT_CUTOFF, 30, 20, LS_SINE, 1,  100, AP_UP, 4, 1, 50, 0,  30, 11},
    {64, 40, 3, 30, 35, 50, 4, 0,   1, 55, 30, 60,  1, 30, 10, 50, LT_PITCH, 55, 6, LS_SINE, 1,    100, AP_UP, 4, 1, 50, 0,  55, 23},
    {58, 20, 0, 15, 10, 20, 4, 25,  8, 50, 80, 70,  6, 50, 30, 60, LT_WET, 15, 35, LS_TRIANGLE, 1, 100, AP_UP, 4, 1, 50, 0,  45, 37},
    {75, 50, 12, 60, 30, 40, 4, 0,  1, 30, 50, 35,  1, 25, 0, 30,  LT_CUTOFF, 62, 30, LS_RANDOM, 1, 100, AP_RANDOM, 5, 2, 40, 1, 80, 41},
    {68, 70, 6, 35, 45, 60, 4, 0,   2, 45, 40, 50,  2, 40, 20, 45, LT_RES, 40, 25, LS_SINE, 1,     100, AP_UP, 4, 1, 50, 0,  40, 59},
    {52, 30, 0, 45, 25, 20, 1, 35,  4, 60, 85, 55,  4, 55, 40, 55, LT_CUTOFF, 25, 25, LS_TRIANGLE, 1, 100, AP_UP, 4, 1, 50, 0, 60, 67},
    {66, 35, 15, 25, 15, 30, 4, 0,  14, 60, 90, 75, 10, 60, 50, 70, LT_VOLUME, 35, 15, LS_SINE, 1, 90, AP_UP, 4, 1, 50, 0,   50, 83},
    {72, 45, 25, 30, 20, 40, 4, 0,  1, 45, 20, 55,  1, 40, 10, 50, LT_CUTOFF, 50, 0, LS_SINE, 0,    100, AP_UPDOWN, 4, 2, 60, 1, 65, 97},
};

static struct { uint32_t magic; patch_t user[USERS]; } store;
#define PRESET_MAGIC 0x31584653u                /* "SFX1" */
#define PRESET_BLOB 0u
static uint8_t preset, last_user = FACTORY;

static void preset_name(uint8_t p, char *b)
{
    if (p < FACTORY) { put_str(b, factory_names[p]); return; }
    put_str(b, "USER ");
    b[5] = (char)('1' + p - FACTORY);
    b[6] = 0;
}

static int patch_ok(const patch_t *s)           /* a sound read from flash, checked value by value */
{
    return s->cutoff <= 100 && s->res <= 100 && s->mode <= 30 && s->dirt <= 100 && s->env_amt >= -100 && s->env_amt <= 100 &&
           s->keytrack <= 100 && s->voices >= 1 && s->voices <= VOICES && s->glide <= 100 && s->a <= 100 && s->d <= 100 &&
           s->s <= 100 && s->r <= 100 && s->fa <= 100 && s->fd <= 100 && s->fs <= 100 && s->fr <= 100 &&
           s->lfo_target < LFO_TARGETS && s->lfo_rate <= 100 && s->lfo_depth <= 100 && s->lfo_shape < LFO_SHAPES &&
           s->lfo_on <= 1 && s->wet <= 100 && s->arp_pattern < ARP_PATTERNS && s->arp_rate < ARP_RATES &&
           s->arp_octaves >= 1 && s->arp_octaves <= 3 && s->arp_gate >= 5 && s->arp_gate <= 100 && s->arp_on <= 1 &&
           roll_ok(&s->roll);
}

static void factory_patch(uint8_t i, patch_t *p)
{
    const factory_t *f = &factory[i % FACTORY];
    p->cutoff = f->cutoff; p->res = f->res; p->mode = f->mode; p->dirt = f->dirt; p->env_amt = f->env_amt;
    p->keytrack = f->keytrack; p->voices = f->voices; p->glide = f->glide;
    p->a = f->a; p->d = f->d; p->s = f->s; p->r = f->r; p->fa = f->fa; p->fd = f->fd; p->fs = f->fs; p->fr = f->fr;
    p->lfo_target = f->lfo_target; p->lfo_rate = f->lfo_rate; p->lfo_depth = f->lfo_depth; p->lfo_shape = f->lfo_shape;
    p->lfo_on = f->lfo_on; p->wet = f->wet; p->arp_pattern = f->arp_pattern; p->arp_rate = f->arp_rate;
    p->arp_octaves = f->arp_octaves; p->arp_gate = f->arp_gate; p->arp_on = f->arp_on; p->pad = 0;
    uint32_t seed = f->seed * 2654435761u;
    roll_t none;
    for (uint32_t k = 0; k < NFX; k++) none.order[k] = (uint8_t)k;
    roll_make(&p->roll, &none, ROLL_ALL, f->wild, &seed);
}

/* ---------------------------------------------------------------------------------------- the rolls, HISTORY */
static roll_t hist[8];
static uint8_t hist_n, hist_head, hist_back;    /* hist_back: 0 = the newest */
static uint32_t roll_count;                     /* rolls since power-on (the title) */
static uint32_t dice = 0x9E3779B9u;
static uint8_t roll_waiting;                    /* a roll for the ISR that it has not taken yet */
static roll_t roll_next;

static void roll_publish(const roll_t *r)       /* to the ISR: it fades out, takes it, fades in */
{
    roll_next = *r;
    roll_waiting = 1;
}
static void roll_poll(void)
{
    if (roll_waiting && roll_taken == roll_seq) {
        roll_pub = roll_next;
        roll_seq++;
        roll_waiting = 0;
    }
}
static void hist_push(const roll_t *r)
{
    hist_head = (uint8_t)((hist_head + 1u) % 8u);
    hist[hist_head] = *r;
    if (hist_n < 8u) hist_n++;
    hist_back = 0;
}
static void hist_go(int32_t d)                  /* HISTORY: + toward the past */
{
    if (!hist_n) return;
    int32_t b = clampi((int32_t)hist_back + d, 0, (int32_t)hist_n - 1);
    if (b == hist_back) return;
    hist_back = (uint8_t)b;
    pat.roll = hist[(hist_head + 8u - hist_back) % 8u];
    roll_publish(&pat.roll);
}

static void do_roll(uint32_t how)
{
    dice ^= fm1_ms * 2654435761u;
    roll_t r;
    roll_make(&r, &pat.roll, how, set.wild, &dice);
    pat.roll = r;
    hist_push(&r);
    roll_publish(&r);
    roll_count++;
#ifdef SFX_ROLL_LOG                             /* (the sound check: what each roll is) */
    printf("ROLL %u makeup %d:", roll_count, r.makeup_q12);
    for (uint32_t j = 0; j < NFX; j++) { const fxset_t *f = &r.fx[r.order[j]]; printf(" %s/%d[%d,%d,%d,%d]", fx_names[r.order[j]], f->mix, (int)f->p[0], (int)f->p[1], (int)f->p[2], (int)f->p[3]); }
    printf("\n");
#endif
}

static void preset_load(uint8_t p)
{
    if (p >= FACTORY + USERS) p = 0;
    preset = p;
    patch_t next;
    if (p < FACTORY) factory_patch(p, &next);
    else { next = store.user[p - FACTORY]; if (!patch_ok(&next)) factory_patch(p % FACTORY, &next); }
    pat = next;
    if (p >= FACTORY) last_user = p;
    hist_push(&pat.roll);
    roll_publish(&pat.roll);
}

static void presets_init(void)
{
    if (blob_load(PRESET_BLOB, &store, sizeof store) < 0 || store.magic != PRESET_MAGIC) {
        store.magic = PRESET_MAGIC;
        for (uint32_t i = 0; i < USERS; i++) factory_patch((uint8_t)i, &store.user[i]);
    }
    for (uint32_t i = 0; i < USERS; i++) if (!patch_ok(&store.user[i])) factory_patch((uint8_t)i, &store.user[i]);
}

static void midi_program(uint32_t p) { preset_load((uint8_t)(p % (FACTORY + USERS))); }

/* ------------------------------------------------------------------------------------- the derived settings */
static uint32_t blocks_of(uint32_t ms) { uint32_t b = ms * 2756u / 1000u; return b ? b : 1u; }
static uint32_t glide_ms(void) { return pat.glide ? time_ms[20 + pat.glide * 60u / 100u] : 0u; }
static uint32_t lfo_mhz(void)                   /* 0.02 .. 10 Hz, in thousandths */
{
    uint32_t e = pat.lfo_rate * 9u * 768u / 100u, oct = e / 768u;
    return ((20u * (exp2_q30[e % 768u] >> 14)) >> 16) << oct;
}
static uint32_t bpm_now(void) { uint32_t b = (clock_bpm10() + 5u) / 10u; return b < 30u ? 30u : b > 300u ? 300u : b; }
static uint32_t cut_index(void) { return pat.cutoff * 1024u / 100u; }
static const uint8_t seq_div_ix[] = {2, 4, 6};  /* SEQ RATE: 1/8, 1/16, 1/32 (arp_div's) */
static const char *const seq_rate_names[] = {"1/8", "1/16", "1/32"};
static struct { uint8_t rate, gate, auto_roll, pad; } seqset = {1, 60, 0, 0};
static const uint8_t auto_roll_bars_of[] = {0, 1, 2, 4, 8};
#define AUTO_ROLLS (sizeof auto_roll_bars_of)

static void adsr_publish(volatile adsr_t *e, uint8_t a, uint8_t d, uint8_t s, uint8_t r)
{
    adsr_t x;
    x.atk = ENV_ONE / (int32_t)blocks_of(time_ms[a]);
    x.dfall = fall_q24[d > 99u ? 99u : d];
    x.rfall = fall_q24[r > 99u ? 99u : r];
    x.sus = (int32_t)(s * (uint32_t)(ENV_ONE / 100));
    e->atk = x.atk; e->dfall = x.dfall; e->rfall = x.rfall; e->sus = x.sus;
}

static void sound_publish(void)
{
    adsr_publish(&amp_adsr, pat.a, pat.d, pat.s, pat.r);
    adsr_publish(&flt_adsr, pat.fa, pat.fd, pat.fs, pat.fr);
    wasp_cut = (int32_t)cut_index();
    wasp_res_q15 = pat.res * 327;
    wasp_mode_q8 = pat.mode * 768 / 30;
    wasp_dirt_q15 = pat.dirt * 327;
    wasp_env_amt = pat.env_amt * 1024 / 100;
    wasp_keytrack_q8 = pat.keytrack * 245 / 100;   /* (100 %: the cutoff follows the note) */
    glide_blocks = (int32_t)(glide_ms() ? blocks_of(glide_ms()) : 0u);
    lfo_inc = lfo_mhz() * 97392u / 1000u;
    lfo_on_now = pat.lfo_on;
    lfo_depth_q15 = pat.lfo_depth * 327;
    lfo_target = pat.lfo_target;
    lfo_shape = pat.lfo_shape;
    chain_wet_q15 = pat.wet * 327;
    arp_on = pat.arp_on;
    arp_pattern = pat.arp_pattern;
    arp_rate = pat.arp_rate;
    arp_octaves = pat.arp_octaves;
    arp_gate_q8 = pat.arp_gate * 256u / 100u;
    seq_rate = seq_div_ix[seqset.rate % 3u];
    seq_gate_q8 = seqset.gate * 256u / 100u;
    auto_roll_bars = auto_roll_bars_of[seqset.auto_roll % AUTO_ROLLS];
    fx_bpm = bpm_now();
}

/* ---------------------------------------------------------------------------------------------- playing
 * The keys and MIDI go to the voices (ARP off) or into the held list the ARP plays from (ARP on). */
static uint8_t held_note[HELD_MAX], held_n;
static uint8_t rec_on;

static void held_publish(void)
{
    held_pub.n = 0;                             /* (the ISR may see it half done: a note short for a block) */
    for (uint8_t i = 0; i < held_n; i++) { held_pub.note[i] = held_note[i]; held_pub.pitch[i] = (int16_t)snap_pitch(held_note[i]); }
    held_pub.n = held_n;
    held_seq++;
}
static void held_add(uint8_t note)
{
    for (uint8_t i = 0; i < held_n; i++) if (held_note[i] == note) return;
    if (held_n < HELD_MAX) held_note[held_n++] = note;
    held_publish();
}
static void held_remove(uint8_t note)
{
    for (uint8_t i = 0; i < held_n; i++)
        if (held_note[i] == note) { for (uint8_t j = i; j + 1u < held_n; j++) held_note[j] = held_note[j + 1u]; held_n--; break; }
    held_publish();
}

static void seq_record(uint8_t note);
static void play(uint8_t on, uint8_t note, int32_t vel)   /* a key or MIDI, through the ARP when it is on */
{
    uint32_t ch = midi_out_ch();
    if (on) midi_send(0x90u | ch, note, (uint32_t)(vel >> 8) ? (uint32_t)(vel >> 8) : 1u);
    else midi_send(0x80u | ch, note, 0);
    if (pat.arp_on) { if (on) held_add(note); else held_remove(note); }
    else note_send(on, note, snap_pitch(note), vel);
    if (on && rec_on) seq_record(note);
}

static void all_off(void)
{
    held_n = 0;
    held_publish();
    note_send(2, 0, 0, 0);
}

/* ---------------------------------------------------------------------------------------------------- SEQ */
static uint8_t rec_fresh;
static void seq_record(uint8_t note)            /* (0: a rest) stopped: the next step; playing: the step now */
{
    if (clk_run && seq.n && seq_step_pub >= 0) { seq.note[seq_step_pub % seq.n] = note; return; }
    if (rec_fresh) { seq.n = 0; rec_fresh = 0; }
    if (seq.n < SEQ_MAX) { seq.note[seq.n] = note; seq.n++; }
}

/* ---------------------------------------------------------------------------------------------- MIDI in */
static uint8_t midi_held[128 / 8];
static void live_note(uint32_t on, uint32_t note, uint32_t vel)
{
    note &= 127u;
    if (on) midi_held[note / 8u] |= (uint8_t)(1u << (note % 8u));
    else midi_held[note / 8u] &= (uint8_t)~(1u << (note % 8u));
    int32_t v = (int32_t)(vel ? vel : 100u) * 258;
    if (pat.arp_on) { if (on) held_add((uint8_t)note); else held_remove((uint8_t)note); }
    else note_send((uint8_t)on, (uint8_t)note, snap_pitch((int32_t)note), v > 32767 ? 32767 : v);
    if (on && rec_on) seq_record((uint8_t)note);
}
static void live_panic(void)
{
    for (uint32_t i = 0; i < sizeof midi_held; i++) midi_held[i] = 0;
    all_off();
}
static void midi_cc(uint32_t n, uint32_t v)
{
    if (n == 74u) pat.cutoff = (uint8_t)(v * 100u / 127u);     /* the usual brightness and resonance CCs: the Wasp */
    if (n == 71u) pat.res = (uint8_t)(v * 100u / 127u);
}

/* -------------------------------------------------------------------------------------------- the screen
 * As LOOPHEADS, BUOY, PLUMB, CLEPSYDRA, SWELL: IBM Plex Mono, the title and the battery on top, the SOUND LINE
 * under it on every page (the sound, the roll, the level), a picture, the four knobs numbered underneath, a hint at
 * the bottom. Ink for the sine, teal for the dice and the chain, the wasp's yellow for the filter; the effects in
 * four colours by what they do (tone, odd, movement, space). */
#include "ui_font.h"
#include "sinefx_boot_logo.h"

#define C_BG RGB(17, 21, 29)
#define C_INK RGB(236, 230, 214)
#define C_INK_DIM RGB(120, 118, 112)
#define C_TEAL RGB(95, 212, 196)
#define C_TEAL_DIM RGB(36, 92, 86)
#define C_WASP RGB(244, 196, 48)
#define C_WASP_DIM RGB(110, 90, 30)
#define C_ODD RGB(186, 156, 250)
#define C_MOVE RGB(110, 172, 250)
#define C_SPACE RGB(176, 184, 200)
#define C_OFF RGB(136, 142, 158)
#define C_RULE RGB(40, 46, 64)
#define C_GRAPH RGB(28, 34, 46)
#define UI_LEFT 15u
#define UI_WIDTH 210u
#define UI_FOOTER_Y 218u
#define UI_BATTERY_WIDTH 27u
#define LINE_Y 46u
#define PIC_Y 66u
#define PIC_H 64u
#define ROW_Y 136u
#define ROW_H 19u
#define BOOT_LOGO_MS 1800u
#define BOX_X 8u
#define BOX_W 224u

static const uint16_t fam_colour[4] = {C_TEAL, C_ODD, C_MOVE, C_SPACE};
enum { P_HOME, P_FX, P_EDIT, P_ENV, P_LFO, P_ARP, P_SEQ, P_GLO };
static uint8_t edit_page2, env_page2, glo_page2;

static void ui_text(uint32_t x, uint32_t y, uint32_t width, const felucca_font_t *font, const char *text, uint16_t color, int align)
{
    draw_text_box_bg(x, y, width, font, text, color, align, C_BG);
}
static void ui_divider(uint32_t y, uint16_t color) { lcd_fill(UI_LEFT, y, UI_WIDTH, 1, color); }
static void ui_footer(const char *hint, uint16_t color) { ui_text(UI_LEFT, UI_FOOTER_Y, UI_WIDTH, &UI_SMALL, hint, color, 1); }

static void ui_row(uint32_t knob, const char *label, const char *value, uint16_t value_colour)
{
    char n[3] = {(char)('1' + knob), ' ', 0};
    cv_begin(UI_WIDTH, UI_BODY.h, C_BG);
    if (*label) {
        int32_t x = cv_text(0, 0, &UI_BODY, n, C_OFF, C_BG);
        cv_text(x, 0, &UI_BODY, label, C_INK, C_BG);
        cv_text((int32_t)UI_WIDTH - text_w(&UI_BODY, value), 0, &UI_BODY, value, value_colour, C_BG);
    }
    cv_blit(UI_LEFT, ROW_Y + knob * ROW_H);
}

#if !BOARD_SMK37
static uint8_t read_battery_level(uint32_t now)
{
    static uint32_t last_read;
    static int32_t average;
    static uint8_t level = UINT8_MAX;
    if (now - last_read >= 250u) {
        last_read = now;
        int32_t raw = fm1_adc_read(FM1_ADC_BATT);
        if (raw > 0) {
            average = average ? average + (raw * 16 - average) / 4 : raw * 16;
            level = average >= 591 * 16 ? 3 : average >= 561 * 16 ? 2 : average >= 531 * 16 ? 1 : 0;
        }
    }
    return level;
}

static void draw_battery(uint8_t level)
{
    uint16_t outline = level == UINT8_MAX ? C_RULE : C_OFF;
    cv_begin(UI_BATTERY_WIDTH, 12, C_BG);
    cv_rect(0, 0, 24, 12, outline);
    cv_rect(1, 1, 22, 10, C_BG);
    cv_rect(24, 4, 3, 4, outline);
    if (level != UINT8_MAX)
        for (uint32_t i = 0; i < level; i++) cv_rect(3 + i * 6, 3, 5, 6, C_TEAL);
    cv_blit(UI_LEFT + UI_WIDTH - UI_BATTERY_WIDTH, 17);
}
#endif

static void draw_boot_logo(void)
{
    lcd_fill(0, 0, 240, 240, C_BG);
    uint32_t run = 0, remaining = 0;
    uint16_t color = 0;
    for (uint32_t y = 0; y < BOOT_LOGO_HEIGHT; y += cv_h) {
        cv_begin(BOOT_LOGO_WIDTH, BOOT_LOGO_HEIGHT - y, C_BG);
        uint16_t *pixel = cv_px;
        uint32_t pixels = cv_w * cv_h;
        while (pixels) {
            if (!remaining) {
                remaining = boot_logo_runs[run++];
                color = swap16(boot_logo_runs[run++]);
            }
            uint32_t count = remaining < pixels ? remaining : pixels;
            remaining -= count;
            pixels -= count;
            while (count--) *pixel++ = color;
        }
        cv_blit(BOOT_LOGO_X, BOOT_LOGO_Y + y);
    }
    ui_text(UI_LEFT, 214, UI_WIDTH, &UI_SMALL, "v" APP_VER, C_OFF, 1);
}

static void fmt(char *b, int32_t v, const char *unit) { put_str(put_num(b, v, 0), unit); }
static void fmt_ms(char *b, uint32_t ms)
{
    if (ms < 1000u) { fmt(b, (int32_t)ms, " MS"); return; }
    char *p = put_num(b, (int32_t)(ms / 1000u), 0);
    if (ms < 10000u && ms % 1000u) { *p++ = '.'; *p++ = (char)('0' + ms % 1000u / 100u); }
    put_str(p, " S");
}
static void fmt_hz(char *b, uint32_t mhz)
{
    char *p;
    if (mhz < 1000u) { p = put_str(b, "0."); *p++ = (char)('0' + mhz / 100u); *p++ = (char)('0' + mhz / 10u % 10u); put_str(p, " HZ"); return; }
    p = put_num(b, (int32_t)(mhz / 1000u), 0);
    *p++ = '.'; *p++ = (char)('0' + mhz % 1000u / 100u);
    put_str(p, " HZ");
}
static void fmt_freq(char *b, uint32_t hz)
{
    if (hz < 1000u) { fmt(b, (int32_t)hz, " HZ"); return; }
    char *p = put_num(b, (int32_t)(hz / 1000u), 0);
    *p++ = '.'; *p++ = (char)('0' + hz % 1000u / 100u);
    put_str(p, " KHZ");
}

static void cv_disc(int32_t cx, int32_t cy, int32_t r, uint16_t c)
{
    for (int32_t dy = -r; dy <= r; dy++)
        for (int32_t dx = -r; dx <= r; dx++)
            if (dx * dx + dy * dy <= r * r + r / 2) cv_pset(cx + dx, cy + dy, c);
}

static const char *const mode_names[4] = {"LP", "BP", "HP", "NOTCH"};
static char *put_mode(char *b, uint8_t mode)    /* "LP", "LP > BP 40%", ... */
{
    uint32_t a = mode / 10u, f = mode % 10u;
    if (a >= 3u) return put_str(b, "NOTCH");
    if (!f) return put_str(b, mode_names[a]);
    char *p = put_str(b, mode_names[a]);
    p = put_str(p, ">");
    p = put_str(p, mode_names[a + 1u]);
    *p++ = ' ';
    return put_str(put_num(p, (int32_t)f * 10, 0), "%");
}

/* --- the SOUND LINE, on every page: the sound's name, the roll, the level coming out */
static void draw_sound_line(void)
{
    char b[32];
    cv_begin(UI_WIDTH, 16, C_BG);
    preset_name(preset, b);
    int32_t x = cv_text(0, 1, &UI_SMALL, b, C_INK, C_BG);
    if (roll_count || hist_back) {
        char r[16];
        char *p = put_str(r, hist_back ? "  -" : "  #");
        put_num(p, hist_back ? hist_back : (int32_t)roll_count, 0);
        cv_text(x, 1, &UI_SMALL, r, C_TEAL, C_BG);
    }
    /* the level: a bar; the leveler's gain as a tick */
    int32_t w = 44, x0 = (int32_t)UI_WIDTH - w, lv = clampi(level_pub * w / 12000, 0, w);
    cv_rect(x0, 6, w, 5, C_GRAPH);
    cv_rect(x0, 6, lv, 5, C_TEAL_DIM);
    cv_rect(x0 + clampi(LEVEL_TARGET * w / 12000, 0, w - 1), 3, 1, 11, C_OFF);
    cv_rect(x0 - 8, 0, 8, 16, C_BG);
    cv_blit(UI_LEFT, LINE_Y);
}

/* --- HOME: the sound, live: a scope on what comes out, and the chain as a strip of fourteen colours */
static void draw_home_pic(void)
{
    cv_begin(BOX_W, PIC_H, C_BG);
    int32_t mid = (PIC_H - 10) / 2, prev = mid, peak = 1;
    cv_rect(0, mid, BOX_W, 1, C_GRAPH);
    for (uint32_t i = 0; i < SCOPE_N; i++) { int32_t a = scope[i] < 0 ? -scope[i] : scope[i]; if (a > peak) peak = a; }
    if (peak < 3000) peak = 3000;
    for (uint32_t i = 0; i < BOX_W && i < SCOPE_N; i++) {
        int32_t y = mid - scope[i] * (mid - 2) / peak;
        if (i) cv_line((int32_t)i - 1, prev, (int32_t)i, y, C_INK);
        prev = y;
    }
    int32_t sw = (int32_t)BOX_W / (int32_t)NFX;
    for (uint32_t j = 0; j < NFX; j++) {
        uint32_t id = pat.roll.order[j];
        uint16_t c = fam_colour[fx_family[id]];
        int32_t a = pat.roll.fx[id].amount, h = 2 + a * 5 / 100;
        cv_rect((int32_t)j * sw + 1, PIC_H - h, sw - 2, h, a > 12 ? c : C_RULE);
    }
    cv_blit(BOX_X, PIC_Y);
}

static void draw_home_rows(void)
{
    char v[16];
    fmt(v, set.wild, "%");
    ui_row(0, "WILDNESS", set.wild ? v : "GENTLE", C_TEAL);
    if (hist_back) { char *p = put_str(v, "-"); put_num(p, hist_back, 0); }
    ui_row(1, "HISTORY", hist_back ? v : "NOW", C_TEAL);
    fmt(v, pat.wet, "%");
    ui_row(2, "CHAIN WET", v, C_TEAL);
    if (pat.glide) fmt_ms(v, glide_ms());
    ui_row(3, "GLIDE", pat.glide ? v : "OFF", C_INK);
}

/* --- FX: the signal path. SINE, the fourteen in their order (two columns), WASP; each a bar of how strong */
static void draw_fx_page(void)
{
    cv_begin(UI_WIDTH, 130, C_BG);
    cv_text(0, 0, &UI_SMALL, "SINE", C_INK, C_BG);
    cv_text(34, 0, &UI_SMALL, ">", C_OFF, C_BG);
    cv_text((int32_t)UI_WIDTH - 34, 0, &UI_SMALL, "WASP", C_WASP, C_BG);
    cv_text((int32_t)UI_WIDTH - 46, 0, &UI_SMALL, ">", C_OFF, C_BG);
    for (uint32_t j = 0; j < NFX; j++) {
        uint32_t id = pat.roll.order[j], col = j / 7u, row = j % 7u;
        int32_t x = (int32_t)col * 108, y = 17 + (int32_t)row * 16;
        const fxset_t *f = &pat.roll.fx[id];
        uint8_t on = f->amount > 12;
        uint16_t c = on ? fam_colour[fx_family[id]] : C_OFF;
        char b[4];
        put_num(b, (int32_t)j + 1, 0);
        cv_text(x, y, &UI_SMALL, b, C_OFF, C_BG);
        cv_text(x + 18, y, &UI_SMALL, fx_names[id], c, C_BG);
        int32_t bw = f->amount * 30 / 100;
        cv_rect(x + 72, y + 5, 30, 4, C_GRAPH);
        cv_rect(x + 72, y + 5, bw, 4, on ? c : C_RULE);
    }
    cv_rect(104, 20, 1, 108, C_RULE);
    cv_blit(UI_LEFT, LINE_Y);
}

static void draw_fx_rows(void)                  /* (FX: four values on two lines, small) */
{
    char v[24];
    cv_begin(UI_WIDTH, 32, C_BG);
    int32_t x;
    x = cv_text(0, 0, &UI_SMALL, "1 ", C_OFF, C_BG);
    x = cv_text(x, 0, &UI_SMALL, "WILD ", C_INK, C_BG);
    fmt(v, set.wild, "%");
    cv_text(x, 0, &UI_SMALL, v, C_TEAL, C_BG);
    x = cv_text(108, 0, &UI_SMALL, "2 ", C_OFF, C_BG);
    x = cv_text(x, 0, &UI_SMALL, "HISTORY ", C_INK, C_BG);
    if (hist_back) { char *p = put_str(v, "-"); put_num(p, hist_back, 0); } else put_str(v, "NOW");
    cv_text(x, 0, &UI_SMALL, v, C_TEAL, C_BG);
    x = cv_text(0, 17, &UI_SMALL, "3 ", C_OFF, C_BG);
    x = cv_text(x, 17, &UI_SMALL, "WET ", C_INK, C_BG);
    fmt(v, pat.wet, "%");
    cv_text(x, 17, &UI_SMALL, v, C_TEAL, C_BG);
    x = cv_text(108, 17, &UI_SMALL, "4 ", C_OFF, C_BG);
    x = cv_text(x, 17, &UI_SMALL, "ORDER ", C_INK, C_BG);
    cv_text(x, 17, &UI_SMALL, set.lock ? "LOCKED" : "FREE", set.lock ? C_WASP : C_TEAL, C_BG);
    cv_blit(UI_LEFT, 178);
}

/* --- EDIT: the Wasp's curve, as it is now (the cutoff with its envelope and LFO in it) */
static int32_t wasp_mag_q12(int32_t r_q12, int32_t k_q12, int32_t mode)   /* |H| at f / fc = r, Q12 */
{
    int32_t r2 = (int32_t)(((int64_t)r_q12 * r_q12) >> 12), one = 4096;
    int32_t re = one - r2, im = (int32_t)(((int64_t)k_q12 * r_q12) >> 12);
    uint32_t d2 = (uint32_t)((((int64_t)re * re) + ((int64_t)im * im)) >> 8);   /* Q16 */
    int32_t d = (int32_t)isqrt32(d2) << 4;      /* Q12 */
    if (d < 40) d = 40;
    /* (the screen only, in the main loop: 32-bit divisions, the values kept small enough) */
    int32_t lp = (one << 12) / d, bp = clampi(im, 0, 1 << 18) * 4096 / d;
    int32_t hp = clampi(r2, 0, 1 << 18) * 4096 / d, no = clampi(re < 0 ? -re : re, 0, 1 << 18) * 4096 / d;
    if (mode < 256) return lp + (((bp - lp) * mode) >> 8);
    if (mode < 512) return bp + (((hp - bp) * (mode - 256)) >> 8);
    return hp + (((no - hp) * (mode - 512)) >> 8);
}

static void draw_edit_pic(void)
{
    cv_begin(UI_WIDTH, PIC_H, C_BG);
    int32_t base = PIC_H - 4, top = 4, W = (int32_t)UI_WIDTH, prev = base;
    cv_rect(0, base, W, 1, C_RULE);
    int32_t cut = (int32_t)wasp_cut_now, k = 8192 - pat.res * 8028 / 100, mode = pat.mode * 768 / 30;   /* k Q12 */
    int32_t cx = cut * W / 1024;
    for (int32_t x = 0; x < W; x++) {
        int32_t i = x * 1024 / W;              /* the axis: the cutoff's own scale, 20 Hz .. 9.5 kHz */
        int32_t semis_q8 = (i - cut) * 80 / 3;     /* (1024 steps: 106.7 semitones, Q8) */
        int32_t oct = semis_q8 >= 0 ? semis_q8 / 3072 : -((-semis_q8 + 3071) / 3072), rem = semis_q8 - oct * 3072;
        int64_t r = (int64_t)(exp2_q30[rem >> 2] >> 18);   /* Q12 */
        r = oct >= 0 ? r << (oct > 8 ? 8 : oct) : r >> (-oct > 12 ? 12 : -oct);
        int32_t m = wasp_mag_q12((int32_t)clampi((int32_t)r, 1, 1 << 20), k, mode);
        /* height: the magnitude on a root scale (a resonance peak stays in view) */
        int32_t hgt = (int32_t)isqrt32((uint32_t)clampi(m, 0, 4 * 4096) << 12) * (base - top) / 2 / 4096;
        int32_t y = clampi(base - hgt, top, base);
        cv_rect(x, y, 1, base - y, C_GRAPH);
        if (x) cv_line(x - 1, prev, x, y, C_WASP);
        prev = y;
    }
    cv_rect(clampi(cx, 0, W - 1), top, 1, base - top, C_WASP_DIM);
    char b[24];
    put_mode(b, pat.mode);
    cv_text(0, 0, &UI_SMALL, b, C_WASP, C_BG);
    cv_blit(UI_LEFT, PIC_Y);
}

static void draw_edit_rows(void)
{
    char v[24];
    if (edit_page2) {
        fmt(v, pat.env_amt, "%");
        if (pat.env_amt > 0) put_str(put_num(v, pat.env_amt, 1), "%");
        ui_row(0, "ENV AMOUNT", v, C_WASP);
        fmt(v, pat.keytrack, "%");
        ui_row(1, "KEY TRACK", v, C_WASP);
        fmt(v, pat.voices, pat.voices == 1u ? " (MONO)" : "");
        ui_row(2, "VOICES", v, C_INK);
        ui_row(3, "", "", C_INK);
        return;
    }
    fmt_freq(v, cut_hz[cut_index()]);
    ui_row(0, "CUTOFF", v, C_WASP);
    fmt(v, pat.res, "%");
    ui_row(1, "RESONANCE", v, C_WASP);
    put_mode(v, pat.mode);
    ui_row(2, "MODE", v, C_WASP);
    fmt(v, pat.dirt, "%");
    ui_row(3, "DIRT", pat.dirt ? v : "CLEAN", C_WASP);
}

/* --- ENV: the shape (the voices', or the Wasp's on ENV 2) */
static void draw_env_pic(void)
{
    cv_begin(UI_WIDTH, PIC_H, C_BG);
    uint8_t a = env_page2 ? pat.fa : pat.a, d = env_page2 ? pat.fd : pat.d, s = env_page2 ? pat.fs : pat.s, r = env_page2 ? pat.fr : pat.r;
    uint16_t c = env_page2 ? C_WASP : C_INK;
    int32_t base = PIC_H - 4, top = 16, W = (int32_t)UI_WIDTH, H = base - top;
    cv_rect(0, base, W, 1, C_RULE);
    int32_t xa = 2 + a * 50 / 100, xd = xa + 6 + d * 50 / 100, xs = W - 8 - (6 + r * 50 / 100), sy = base - H * s / 100;
    int32_t prev = base;
    for (int32_t x = 0; x < W - 6; x++) {
        int32_t y;
        if (x <= xa) y = base - H * x / (xa ? xa : 1);
        else if (x <= xd) y = top + (sy - top) * (x - xa) / (xd - xa ? xd - xa : 1);
        else if (x <= xs) y = sy;
        else y = sy + (base - sy) * (x - xs) / (W - 6 - xs ? W - 6 - xs : 1);
        cv_rect(x, y, 1, base - y, C_GRAPH);
        if (x) cv_line(x - 1, prev, x, y, c);
        prev = y;
    }
    if (env_page2) { int32_t yp = base - H * fenv_pub / 32767; cv_rect(W - 5, yp, 4, base - yp, C_WASP); }
    cv_text(0, 0, &UI_SMALL, env_page2 ? "THE WASP: EVERY NEW NOTE" : "EACH VOICE", c, C_BG);
    cv_blit(UI_LEFT, PIC_Y);
}

static void draw_env_rows(void)
{
    char v[16];
    uint8_t a = env_page2 ? pat.fa : pat.a, d = env_page2 ? pat.fd : pat.d, s = env_page2 ? pat.fs : pat.s, r = env_page2 ? pat.fr : pat.r;
    uint16_t c = env_page2 ? C_WASP : C_INK;
    fmt_ms(v, time_ms[a]);
    ui_row(0, "ATTACK", v, c);
    fmt_ms(v, time_ms[d]);
    ui_row(1, "DECAY", v, c);
    fmt(v, s, "%");
    ui_row(2, "SUSTAIN", v, c);
    fmt_ms(v, time_ms[r]);
    ui_row(3, "RELEASE", v, c);
}

/* --- LFO: its shape, the dot where it is */
static int32_t lfo_shape_at(uint32_t ph, uint8_t shape)
{
    switch (shape) {
    case LS_TRIANGLE: { int32_t t = (int32_t)(ph >> 16); return t < 32768 ? t * 2 - 32767 : (65535 - t) * 2 - 32767; }
    case LS_SQUARE: return ph < 0x80000000u ? 32767 : -32767;
    case LS_RANDOM: { uint32_t s = (ph >> 29) * 2654435761u; return (int32_t)(s >> 16) - 32768; }
    default: return sinq(ph);
    }
}
static void draw_lfo_pic(void)
{
    cv_begin(UI_WIDTH, PIC_H, C_BG);
    int32_t mid = PIC_H / 2, depth = pat.lfo_on ? pat.lfo_depth : 0, prev = mid, amp = depth ? 4 + depth * 24 / 100 : 14;
    uint16_t c = depth ? C_INK : C_INK_DIM;
    for (uint32_t x = 0; x < UI_WIDTH; x++) {
        int32_t y = mid - lfo_shape_at(x * (0xFFFFFFFFu / UI_WIDTH), pat.lfo_shape) * amp / 32768;
        if (x) cv_line((int32_t)x - 1, prev, (int32_t)x, y, c);
        prev = y;
    }
    uint32_t ph = lfo_ph_pub;
    int32_t x = (int32_t)((ph >> 16) * UI_WIDTH >> 16);
    cv_disc(x, mid - lfo_shape_at(ph, pat.lfo_shape) * amp / 32768, 3, pat.lfo_target == LT_CUTOFF || pat.lfo_target == LT_RES ? C_WASP : C_TEAL);
    cv_blit(UI_LEFT, PIC_Y);
}

static void draw_lfo_rows(void)
{
    char v[16];
    ui_row(0, "TARGET", lfo_target_names[pat.lfo_target % LFO_TARGETS], C_INK);
    fmt_hz(v, lfo_mhz());
    ui_row(1, "RATE", v, C_INK);
    fmt(v, pat.lfo_depth, "%");
    ui_row(2, "DEPTH", v, C_INK);
    ui_row(3, "SHAPE", lfo_shape_names[pat.lfo_shape % LFO_SHAPES], C_INK);
}

/* --- ARP: the held notes as a row of steps, the one sounding lit */
static void draw_arp_pic(void)
{
    cv_begin(UI_WIDTH, PIC_H, C_BG);
    uint32_t n = held_n, len = n * pat.arp_octaves;
    if (!pat.arp_on) cv_text(0, 20, &UI_SMALL, "ARP: START (THEN HOLD KEYS)", C_TEAL, C_BG);
    else if (!n) cv_text(0, 20, &UI_SMALL, "HOLD SOME KEYS", C_OFF, C_BG);
    else {
        if (len > 24u) len = 24u;
        int32_t cw = (int32_t)UI_WIDTH / (int32_t)(len ? len : 1u);
        if (cw > 24) cw = 24;
        int32_t lo = 999, hi = -999;
        for (uint32_t i = 0; i < n; i++) { if (held_note[i] < lo) lo = held_note[i]; if (held_note[i] > hi) hi = held_note[i]; }
        hi += 12 * (pat.arp_octaves - 1);
        uint8_t srt[HELD_MAX];
        for (uint32_t i = 0; i < n; i++) srt[i] = held_note[i];
        if (pat.arp_pattern != AP_ORDER)
            for (uint32_t i = 1; i < n; i++) { uint8_t t = srt[i]; int32_t j = (int32_t)i - 1; while (j >= 0 && srt[j] > t) { srt[j + 1] = srt[j]; j--; } srt[j + 1] = t; }
        for (uint32_t i = 0; i < len; i++) {
            int32_t note = srt[i % n] + 12 * (int32_t)(i / n);
            int32_t y = PIC_H - 8 - (note - lo) * (PIC_H - 16) / (hi - lo ? hi - lo : 1);
            uint8_t cur = arp_step_pub == (int32_t)i;
            cv_rect((int32_t)i * cw + 1, y, cw - 2, 5, cur ? C_INK : C_TEAL_DIM);
        }
    }
    cv_blit(UI_LEFT, PIC_Y);
}

static void draw_arp_rows(void)
{
    char v[16];
    ui_row(0, "PATTERN", arp_pattern_names[pat.arp_pattern % ARP_PATTERNS], C_TEAL);
    ui_row(1, "RATE", arp_rate_names[pat.arp_rate % ARP_RATES], C_TEAL);
    fmt(v, pat.arp_octaves, pat.arp_octaves == 1u ? " OCTAVE" : " OCTAVES");
    ui_row(2, "RANGE", v, C_TEAL);
    fmt(v, pat.arp_gate, "%");
    ui_row(3, "GATE", v, C_TEAL);
}

/* --- SEQ: 32 steps, a note's height each */
static void draw_seq_pic(void)
{
    cv_begin(UI_WIDTH, PIC_H, C_BG);
    if (!seq.n) {
        cv_text(0, 8, &UI_SMALL, rec_on ? "PLAY NOTES, ONE BY ONE" : "EMPTY. REC, THEN PLAY NOTES", rec_on ? C_TEAL : C_OFF, C_BG);
        cv_text(0, 26, &UI_SMALL, "SEL: A REST    HOLD SEQ: CLEAR", C_OFF, C_BG);
    } else {
        int32_t lo = 127, hi = 0;
        for (uint32_t i = 0; i < seq.n; i++) if (seq.note[i]) { if (seq.note[i] < lo) lo = seq.note[i]; if (seq.note[i] > hi) hi = seq.note[i]; }
        uint32_t shown = (seq.n + 7u) & ~7u;        /* (the length, to a whole bar of 8: wider steps when short) */
        int32_t cw = (int32_t)UI_WIDTH / (int32_t)shown;
        for (uint32_t i = 0; i < shown; i++) {
            int32_t x = (int32_t)i * cw;
            uint8_t cur = seq_step_pub == (int32_t)i;
            if (i >= seq.n) { cv_rect(x + 1, PIC_H - 3, cw - 2, 1, C_RULE); continue; }
            if (!seq.note[i]) { cv_rect(x + 1, PIC_H - 3, cw - 2, 2, cur ? C_INK : C_OFF); continue; }
            int32_t y = PIC_H - 10 - (seq.note[i] - lo) * (PIC_H - 18) / (hi - lo ? hi - lo : 1);
            cv_rect(x + 1, y, cw - 2, 6, cur ? C_INK : C_TEAL);
        }
    }
    cv_blit(UI_LEFT, PIC_Y);
}

static void draw_seq_rows(void)
{
    char v[16];
    ui_row(0, "RATE", seq_rate_names[seqset.rate % 3u], C_TEAL);
    fmt(v, seqset.gate, "%");
    ui_row(1, "GATE", v, C_TEAL);
    fmt(v, seq.n, seq.n == 1u ? " STEP" : " STEPS");
    ui_row(2, "LENGTH", v, C_TEAL);
    uint8_t ar = auto_roll_bars_of[seqset.auto_roll % AUTO_ROLLS];
    fmt(v, ar, ar == 1u ? " BAR" : " BARS");
    ui_row(3, "AUTO ROLL", ar ? v : "OFF", C_TEAL);
}

/* --- GLO: the key, its scale on a keyboard */
static void draw_glo_pic(void)
{
    cv_begin(UI_WIDTH, PIC_H, C_BG);
    int32_t x = cv_text(0, 0, &UI_LARGE, pc_names[set.key % 12u], C_TEAL, C_BG);
    cv_text(x + 8, 4, &UI_SMALL, scales[scale_now.scale].name, C_INK, C_BG);
    static const uint8_t white[7] = {0, 2, 4, 5, 7, 9, 11}, black[5] = {1, 3, 6, 8, 10};
    static const uint8_t black_at[5] = {1, 2, 4, 5, 6};
    int32_t ww = 14, y = 26, kh = 34;
    for (uint32_t o = 0; o < 2u; o++)
        for (uint32_t i = 0; i < 7u; i++) {
            int32_t kx = (int32_t)(o * 7u + i) * (ww + 1);
            uint8_t in = scale_contains(white[i]), root = white[i] == set.key % 12u;
            cv_rect(kx, y, ww, kh, root ? C_TEAL : in ? C_INK : C_INK_DIM);
        }
    for (uint32_t o = 0; o < 2u; o++)
        for (uint32_t i = 0; i < 5u; i++) {
            int32_t kx = (int32_t)(o * 7u + black_at[i]) * (ww + 1) - 5;
            uint8_t in = scale_contains(black[i]), root = black[i] == set.key % 12u;
            cv_rect(kx, y, 9, 20, C_BG);
            cv_rect(kx + 1, y, 7, 19, root ? C_TEAL : in ? C_ODD : C_GRAPH);
        }
    cv_blit(UI_LEFT, PIC_Y);
}

static void draw_glo_rows(void)
{
    char v[16];
    if (glo_page2) {
        if (set.ch) fmt(v, set.ch, "");
        ui_row(0, "MIDI CH", set.ch ? v : "OMNI", C_INK);
        ui_row(1, "SYNC", set.sync_int ? "INTERNAL" : "AUTO", C_INK);
        ui_row(2, "", "", C_INK);
        ui_row(3, "", "", C_INK);
        return;
    }
    ui_row(0, "KEY", pc_names[set.key % 12u], C_TEAL);
    ui_row(1, "SCALE", scales[scale_now.scale].name, C_INK);
    fmt(v, (int32_t)bpm_now(), clk_ext() ? " MIDI" : " BPM");
    ui_row(2, "TEMPO", v, C_INK);
    put_num(v, set.octave, 1);
    ui_row(3, "OCTAVE", set.octave ? v : "0", C_INK);
}

/* ------------------------------------------------------------------------------------- knobs and keys */
static int32_t step_clamp(int32_t v, int32_t d, int32_t lo, int32_t hi)
{
    v += d;
    return v < lo ? lo : v > hi ? hi : v;
}
static uint8_t pct(uint8_t v, int32_t d) { return (uint8_t)step_clamp(v, d * 2, 0, 100); }
static uint8_t pct1(uint8_t v, int32_t d) { return (uint8_t)step_clamp(v, d, 0, 100); }
static uint8_t knob(uint8_t v, int32_t d, int32_t hi) { return (uint8_t)step_clamp(v, d, 0, hi); }

static void set_wild(int32_t d) { set.wild = (uint8_t)step_clamp(set.wild, d * 5, 0, 100); }

static void edit_page(uint8_t page, const int32_t s[4])
{
    switch (page) {
    case P_HOME:
        set_wild(s[0]);
        if (s[1]) hist_go(s[1] > 0 ? 1 : -1);
        pat.wet = pct(pat.wet, s[2]);
        pat.glide = pct(pat.glide, s[3]);
        break;
    case P_FX:
        set_wild(s[0]);
        if (s[1]) hist_go(s[1] > 0 ? 1 : -1);
        pat.wet = pct(pat.wet, s[2]);
        if (s[3]) set.lock = s[3] > 0;
        break;
    case P_EDIT:
        if (edit_page2) {
            pat.env_amt = (int8_t)step_clamp(pat.env_amt, s[0] * 2, -100, 100);
            pat.keytrack = pct(pat.keytrack, s[1]);
            pat.voices = (uint8_t)step_clamp(pat.voices, s[2], 1, VOICES);
        } else {
            pat.cutoff = pct1(pat.cutoff, s[0]);
            pat.res = pct(pat.res, s[1]);
            pat.mode = knob(pat.mode, s[2], 30);
            pat.dirt = pct(pat.dirt, s[3]);
        }
        break;
    case P_ENV:
        if (env_page2) { pat.fa = pct(pat.fa, s[0]); pat.fd = pct(pat.fd, s[1]); pat.fs = pct(pat.fs, s[2]); pat.fr = pct(pat.fr, s[3]); }
        else { pat.a = pct(pat.a, s[0]); pat.d = pct(pat.d, s[1]); pat.s = pct(pat.s, s[2]); pat.r = pct(pat.r, s[3]); }
        break;
    case P_LFO:
        pat.lfo_target = knob(pat.lfo_target, s[0], LFO_TARGETS - 1);
        pat.lfo_rate = pct(pat.lfo_rate, s[1]);
        pat.lfo_depth = pct(pat.lfo_depth, s[2]);
        pat.lfo_shape = knob(pat.lfo_shape, s[3], LFO_SHAPES - 1);
        if (s[2] > 0) pat.lfo_on = 1;
        break;
    case P_ARP:
        pat.arp_pattern = knob(pat.arp_pattern, s[0], ARP_PATTERNS - 1);
        pat.arp_rate = knob(pat.arp_rate, s[1], ARP_RATES - 1);
        pat.arp_octaves = (uint8_t)step_clamp(pat.arp_octaves, s[2], 1, 3);
        pat.arp_gate = (uint8_t)step_clamp(pat.arp_gate, s[3] * 5, 5, 100);
        break;
    case P_SEQ:
        seqset.rate = knob(seqset.rate, s[0], 2);
        seqset.gate = (uint8_t)step_clamp(seqset.gate, s[1] * 5, 5, 100);
        if (s[2] && seq.n) seq.n = (uint8_t)step_clamp(seq.n, s[2], 1, SEQ_MAX);   /* (longer: the steps come back, or rests) */
        seqset.auto_roll = knob(seqset.auto_roll, s[3], AUTO_ROLLS - 1);
        break;
    default:
        if (glo_page2) {
            if (s[0]) { set.ch = (uint8_t)step_clamp(set.ch, s[0], 0, 16); midi_ch = set.ch; }
            if (s[1]) { set.sync_int = s[1] > 0; clock_set_sync(set.sync_int); }
        } else {
            if (s[0]) { set.key = (uint8_t)((set.key + 120 + s[0]) % 12); scale_apply(); held_publish(); }
            if (s[1]) { set.scale = (uint8_t)((set.scale + SCALE_COUNT * 4 + (uint32_t)s[1]) % SCALE_COUNT); scale_apply(); held_publish(); }
            if (s[2]) { set.tempo = (uint8_t)step_clamp(set.tempo, s[2], 40, 240); clk_tempo = set.tempo; }
            if (s[3]) set.octave = (int8_t)step_clamp(set.octave, s[3], -2, 2);
        }
        break;
    }
}

static uint8_t button_page(uint32_t button)
{
    switch (button) {
    case BTN_HOME: return P_HOME;
    case BTN_FX: return P_FX;
    case BTN_EDIT: return P_EDIT;
    case BTN_ENV: return P_ENV;
    case BTN_LFO: return P_LFO;
    case BTN_ARP: return P_ARP;
    case BTN_SEQ: return P_SEQ;
    case BTN_GLO: return P_GLO;
    default: return 0xFF;
    }
}

static const char *page_title(uint8_t page, char *b)
{
    switch (page) {
    case P_HOME: return "SINEFX";
    case P_FX: {
        char *p = put_str(b, hist_back ? "ROLL -" : "ROLL #");
        put_num(p, hist_back ? hist_back : (int32_t)roll_count, 0);
        return b;
    }
    case P_EDIT: return edit_page2 ? "WASP  2" : "WASP";
    case P_ENV: return env_page2 ? "ENV  WASP" : "ENV  VOICES";
    case P_LFO: return pat.lfo_on ? "LFO  ON" : "LFO  OFF";
    case P_ARP: return pat.arp_on ? "ARP  ON" : "ARP  OFF";
    case P_SEQ: return rec_on ? "SEQ  REC" : clk_run ? "SEQ  >" : "SEQ";
    default: return glo_page2 ? "GLO  2" : "GLO";
    }
}

static uint16_t title_colour(uint8_t page)
{
    switch (page) {
    case P_FX: return C_TEAL;
    case P_EDIT: return C_WASP;
    case P_SEQ: return rec_on ? C_WASP : C_INK;
    default: return C_INK;
    }
}

static const char *message;
static uint32_t message_at;
static void say(const char *text) { message = text; message_at = fm1_ms; }

static void draw_footer(uint8_t page)
{
    switch (page) {
    case P_HOME: ui_footer("FX: ROLL THE CHAIN", C_OFF); break;
    case P_FX: ui_footer(set.lock ? "FX: NEW SETTINGS (LOCKED)" : "FX: ROLL   SEL+FX: ORDER", C_OFF); break;
    case P_EDIT: ui_footer(edit_page2 ? "EDIT: CUTOFF RES MODE DIRT" : "EDIT: ENV, KEY TRACK, VOICES", C_OFF); break;
    case P_ENV: ui_footer(env_page2 ? "ENV: THE VOICES" : "ENV: THE WASP'S ENVELOPE", C_OFF); break;
    case P_LFO: ui_footer("LFO: ON / OFF", C_OFF); break;
    case P_ARP: ui_footer(pat.arp_on ? "ARP: OFF" : "ARP: ON", C_OFF); break;
    case P_SEQ: ui_footer(rec_on ? "REC: DONE   SEL: A REST" : seq.n ? "PLAY: PLAY IT   REC: AGAIN" : "REC: RECORD NOTES", rec_on ? C_WASP : C_OFF); break;
    default: ui_footer(glo_page2 ? "GLO: KEY SCALE TEMPO" : "GLO: MIDI, SYNC", C_OFF); break;
    }
}

#define MIX(v) (h = (h ^ (uint32_t)(v)) * 16777619u)
static uint32_t roll_hash(void)
{
    uint32_t h = 2166136261u;
    for (uint32_t j = 0; j < NFX; j++) { MIX(pat.roll.order[j]); MIX(pat.roll.fx[j].amount); }
    return h;
}
static uint32_t page_state(uint8_t page, uint32_t now)
{
    uint32_t h = 2166136261u;
    (void)now;
    switch (page) {
    case P_HOME: MIX(scope_seq / 2u); MIX(roll_hash()); break;
    case P_FX: MIX(roll_hash()); break;
    case P_EDIT: MIX(wasp_cut_now >> 3); MIX(pat.res); MIX(pat.mode); break;
    case P_ENV: MIX(env_page2); MIX(env_page2 ? fenv_pub >> 10 : 0); break;
    case P_LFO: MIX(pat.lfo_on); MIX(pat.lfo_shape); MIX(pat.lfo_depth); MIX(pat.lfo_target); MIX(lfo_ph_pub >> 25); break;
    case P_ARP: MIX(pat.arp_on); MIX(held_seq); MIX(arp_step_pub); MIX(pat.arp_pattern); MIX(pat.arp_octaves); break;
    case P_SEQ: MIX(seq.n); MIX(seq_step_pub); MIX(rec_on); for (uint32_t i = 0; i < seq.n; i++) MIX(seq.note[i]); break;
    default: MIX(set.key); MIX(set.scale); break;
    }
    return h;
}

static uint32_t row_state(uint8_t page)
{
    uint32_t h = 2166136261u;
    MIX(edit_page2); MIX(env_page2); MIX(glo_page2);
    switch (page) {
    case P_HOME: case P_FX: MIX(set.wild); MIX(hist_back); MIX(pat.wet); MIX(pat.glide); MIX(set.lock); break;
    case P_EDIT: MIX(pat.cutoff); MIX(pat.res); MIX(pat.mode); MIX(pat.dirt); MIX(pat.env_amt); MIX(pat.keytrack); MIX(pat.voices); break;
    case P_ENV: MIX(pat.a); MIX(pat.d); MIX(pat.s); MIX(pat.r); MIX(pat.fa); MIX(pat.fd); MIX(pat.fs); MIX(pat.fr); break;
    case P_LFO: MIX(pat.lfo_target); MIX(pat.lfo_rate); MIX(pat.lfo_depth); MIX(pat.lfo_shape); break;
    case P_ARP: MIX(pat.arp_pattern); MIX(pat.arp_rate); MIX(pat.arp_octaves); MIX(pat.arp_gate); break;
    case P_SEQ: MIX(seqset.rate); MIX(seqset.gate); MIX(seq.n); MIX(seqset.auto_roll); break;
    default: MIX(set.key); MIX(set.scale); MIX(set.tempo); MIX(set.octave); MIX(set.ch); MIX(set.sync_int); MIX(bpm_now()); MIX(clk_ext()); break;
    }
    return h;
}
#undef MIX

static void draw_page(uint8_t page, uint8_t whole)
{
    switch (page) {
    case P_HOME: draw_home_pic(); if (whole) draw_home_rows(); break;
    case P_FX: draw_fx_page(); draw_fx_rows(); break;
    case P_EDIT: draw_edit_pic(); if (whole) draw_edit_rows(); break;
    case P_ENV: draw_env_pic(); if (whole) draw_env_rows(); break;
    case P_LFO: draw_lfo_pic(); if (whole) draw_lfo_rows(); break;
    case P_ARP: draw_arp_pic(); if (whole) draw_arp_rows(); break;
    case P_SEQ: draw_seq_pic(); if (whole) draw_seq_rows(); break;
    default: draw_glo_pic(); if (whole) draw_glo_rows(); break;
    }
}

static uint32_t idle_ok;
static void app_idle(void) { if (idle_ok) midi_poll(1); }

/* ----------------------------------------------------------------------------------------------- the loop */
static void app_main(void)
{
    uint32_t held_since[14] = {0};
    uint16_t long_done = 0, was_on_page = 0;
    uint8_t page = P_HOME, drawn_page = 0xFF, sel_used = 0;
    uint32_t prev_keys = 0, drawn_state = 0, drawn_rows = 0, drawn_footer = ~0u, title_state = ~0u, drawn_line = ~0u;
    uint32_t auto_seen = 0;
    static char msg[40];
#if !BOARD_SMK37
    uint8_t battery_drawn = UINT8_MAX;
#endif

    if (settings_load(&set, sizeof set) || set.ver != SET_VER) {
        set.ver = SET_VER; set.ch = 0; set.sync_int = 0; set.tempo = 100; set.key = 0; set.scale = 1; set.wild = 50; set.lock = 0; set.octave = 0;
    }
    if (set.ch > 16u) set.ch = 0;
    if (set.tempo < 40u || set.tempo > 240u) set.tempo = 100;
    if (set.key > 11u) set.key = 0;
    if (set.scale >= SCALE_COUNT) set.scale = 1;
    if (set.wild > 100u) set.wild = 50;
    if (set.octave < -2 || set.octave > 2) set.octave = 0;
    set.sync_int &= 1u;
    set.lock &= 1u;
    midi_ch = set.ch;
    clk_tempo = set.tempo;
    clock_set_sync(set.sync_int);
    scale_apply();
    presets_init();
    preset_load(0);
    sound_publish();

    draw_boot_logo();
    uint32_t boot_started = fm1_ms;
    for (;;) {
        if (mirror_poll()) drawn_page = 0xFF;
        if (backup_poll()) { platform_poll(); continue; }
        platform_poll();
        clock_poll();
        roll_poll();
        uint32_t now = fm1_ms, rel;
        uint32_t b = fm1_input_edges(&rel);
        uint32_t held_b = fm1_in.buttons;

        /* ---- buttons: pages on press (FX: a roll on every press); holds; taps on release */
        for (uint32_t i = 0; i < 14; i++) {
            uint32_t bit = 1u << i;
            if (b & bit) {
                held_since[i] = now;
                long_done &= (uint16_t)~bit;
                uint8_t to = button_page(i);
                if (to != 0xFF) {
                    if (page == to) was_on_page |= (uint16_t)bit; else was_on_page &= (uint16_t)~bit;
                    page = to;
                }
                if (i == BTN_FX) {
                    if (held_b >> BTN_SEL & 1u) { do_roll(ROLL_ORDER_ONLY); sel_used = 1; say("THE ORDER, SHUFFLED"); }
                    else if (set.lock) { do_roll(ROLL_KEEP_ORDER); say("NEW SETTINGS, SAME ORDER"); }
                    else do_roll(ROLL_ALL);
                }
                if (i == BTN_SEL) sel_used = 0;
                if (i == BTN_OCT_DOWN || i == BTN_OCT_UP) {
                    set.octave = (int8_t)step_clamp(set.octave, i == BTN_OCT_UP ? 1 : -1, -2, 2);
                    char *p = put_str(msg, "OCTAVE ");
                    if (set.octave) put_num(p, set.octave, 1); else put_str(p, "0");
                    say(msg);
                }
            }
            if ((held_b & bit) && !(long_done & bit) && now - held_since[i] >= LONG_MS && !(b & bit)) {
                if (i == BTN_SEQ && page == P_SEQ) {
                    long_done |= (uint16_t)bit;
                    seq.n = 0;
                    say("SEQ CLEARED");
                }
            }
            if ((rel & bit) && !(long_done & bit)) {
                if (i == BTN_EDIT && (was_on_page & bit)) edit_page2 = !edit_page2;
                if (i == BTN_ENV && (was_on_page & bit)) env_page2 = !env_page2;
                if (i == BTN_GLO && (was_on_page & bit)) glo_page2 = !glo_page2;
                if (i == BTN_LFO && (was_on_page & bit)) { pat.lfo_on = !pat.lfo_on; say(pat.lfo_on ? "LFO ON" : "LFO OFF"); }
                if (i == BTN_ARP && (was_on_page & bit)) {
                    all_off();
                    pat.arp_on = !pat.arp_on;
                    say(pat.arp_on ? "ARP ON" : "ARP OFF");
                }
                if (i == BTN_PLAY) {
                    clock_toggle();
                    if (!seq.n && !clk_run) say("NO SEQ: REC IT ON SEQ");
                }
                if (i == BTN_REC) {
                    rec_on = !rec_on;
                    rec_fresh = rec_on && !clk_run;
                    if (rec_on) page = P_SEQ;
                    say(rec_on ? (clk_run ? "REC: PLAY OVER IT" : "REC: PLAY THE NOTES") : "RECORDED");
                }
                if (i == BTN_SEL && !sel_used) {
                    if (rec_on) { seq_record(0); say("A REST"); }
                    else { set.lock = !set.lock; say(set.lock ? "ORDER LOCKED: FX ROLLS SETTINGS" : "ORDER FREE"); }
                }
            }
        }
        if (b & (1u << BTN_SAVE)) {             /* SAVE: the sound (and its roll) into a USER slot, and the settings */
            uint8_t slot = preset >= FACTORY ? preset : last_user;
            store.user[slot - FACTORY] = pat;
            store.magic = PRESET_MAGIC;
            note_send(2, 0, 0, 0);
            int ok = blob_save(PRESET_BLOB, &store, sizeof store) >= 0;
            settings_save(&set, sizeof set);
            preset = last_user = slot;
            char *p = put_str(msg, ok ? "SAVED TO " : "COULD NOT SAVE ");
            preset_name(slot, p);
            say(msg);
        }

        /* ---- encoders: SELECT the WILDNESS; ALGORITHM the HISTORY; PRESETS a sound */
        int32_t e = fm1_enc_take(ENC_SELECT);
        if (e) {
            set_wild(e);
            char *p = put_str(msg, "WILDNESS ");
            put_str(put_num(p, set.wild, 0), "%");
            say(msg);
        }
        e = fm1_enc_take(ENC_ALGORITHM);
        if (e) {
            hist_go(e > 0 ? 1 : -1);
            if (hist_back) { char *p = put_str(msg, "HISTORY: "); put_str(put_num(p, hist_back, 0), " BACK"); }
            else put_str(msg, "HISTORY: THE NEWEST ROLL");
            say(msg);
        }
        e = fm1_enc_take(ENC_PRESETS);
        if (e) {
            all_off();
            preset_load((uint8_t)step_clamp(preset, e, 0, FACTORY + USERS - 1));
            preset_name(preset, msg);
            say(msg);
        }
        int32_t steps[4];
        for (uint32_t k = 0; k < 4; k++) steps[k] = fm1_enc_take(ENC_KNOB1 + k);
        if (steps[0] || steps[1] || steps[2] || steps[3]) edit_page(page, steps);

        /* ---- AUTO ROLL (the SEQ's): the ISR asks, the roll is made here */
        if (auto_roll_req != auto_seen) { auto_seen = auto_roll_req; do_roll(set.lock ? ROLL_KEEP_ORDER : ROLL_ALL); }

        /* ---- the keys: a note each, the scale in it */
        uint32_t keys = fm1_in.notes, down = keys & ~prev_keys, up = prev_keys & ~keys;
        prev_keys = keys;
        for (uint32_t k = 0; k < 27u; k++) {
            int32_t note = lowest_note() + (int32_t)k;
            if (up >> k & 1u) play(0, (uint8_t)note, 0);
            if (down >> k & 1u) play(1, (uint8_t)note, 30000);
        }

        midi_poll(0);
        sound_publish();
        voices_cap = pat.voices;
        if (message && now - message_at > 1500u) message = 0;

        /* ---- LEDs: the keys held lit; the scale's notes glow */
        for (uint32_t k = 0; k < 27u; k++) {
            int32_t n = lowest_note() + (int32_t)k, pc = (n + 1200) % 12;
            fm1_led_key(KEY_LED(k), keys >> k & 1u);
            fm1_led_key_glow(KEY_LED(k), scale_contains((uint8_t)pc));
        }
        static uint32_t beat_seen, beat_t, roll_t;
        static uint32_t roll_seen;
        if (clk_ui_beat != beat_seen) { beat_seen = clk_ui_beat; beat_t = now; }
        if (roll_count != roll_seen) { roll_seen = roll_count; roll_t = now; }
        fm1_led_key(BTN_FX, page == P_FX || now - roll_t < 150u);
        fm1_led_key(BTN_SEL, set.lock);
        fm1_led_key(BTN_OCT_UP, set.octave > 0);
        fm1_led_key(BTN_OCT_DOWN, set.octave < 0);
        fm1_led_key(BTN_PLAY, clk_run && now - beat_t > 90u);
        fm1_led_key(BTN_REC, rec_on && (now / 300u) % 2u == 0);
        fm1_led_key(BTN_HOME, page == P_HOME);
        fm1_led_key(BTN_SEQ, page == P_SEQ);
        fm1_led_key_glow(BTN_SEQ, seq.n != 0);
        fm1_led_key(BTN_EDIT, page == P_EDIT);
        fm1_led_key(BTN_ENV, page == P_ENV);
        fm1_led_key(BTN_LFO, page == P_LFO);
        fm1_led_key_glow(BTN_LFO, pat.lfo_on && pat.lfo_depth);
        fm1_led_key(BTN_ARP, page == P_ARP);
        fm1_led_key_glow(BTN_ARP, pat.arp_on);
        fm1_led_key(BTN_GLO, page == P_GLO);
        fm1_led_key(BTN_SAVE, message && message == msg && now - message_at < 1500u && preset >= FACTORY);

        /* ---- the screen */
        if (drawn_page == 0xFF && now - boot_started < BOOT_LOGO_MS && !b && !keys) continue;
        idle_ok = 1;
        uint8_t whole = page != drawn_page;
        if (whole) {
            lcd_fill(0, 0, 240, 240, C_BG);
            ui_divider(40, C_RULE);
            ui_divider(211, C_RULE);
            drawn_page = page;
            drawn_footer = drawn_line = title_state = ~0u;
#if !BOARD_SMK37
            battery_drawn = UINT8_MAX - 1u;
#endif
        }
        char tb[32];
        const char *title = page_title(page, tb);
        uint32_t ts = 2166136261u;
        for (const char *c = title; *c; c++) ts = (ts ^ (uint8_t)*c) * 16777619u;
        ts ^= (uint32_t)page << 24 ^ (uint32_t)title_colour(page) * 31u;
        if (ts != title_state) {
            lcd_fill(UI_LEFT, 10, UI_WIDTH - UI_BATTERY_WIDTH - 4u, 26, C_BG);
            ui_text(UI_LEFT, 13, UI_WIDTH - UI_BATTERY_WIDTH - 8u, &UI_LARGE, title, title_colour(page), 0);
            title_state = ts;
        }
        if (page != P_FX) {                     /* (FX: the chain takes the sound line's place) */
            uint32_t ls = (uint32_t)(level_pub >> 8) ^ (uint32_t)preset << 12 ^ roll_count << 17 ^ (uint32_t)hist_back << 26 ^ (uint32_t)page << 29;
            if (ls != drawn_line) { draw_sound_line(); drawn_line = ls; }
        }
        uint32_t ps = page_state(page, now), rs = row_state(page);
        if (whole || ps != drawn_state || rs != drawn_rows) {
            draw_page(page, whole || rs != drawn_rows);
            drawn_state = ps;
            drawn_rows = rs;
        }
        uint32_t fs = (uint32_t)(uintptr_t)message ^ message_at * 31u ^ (uint32_t)page << 3 ^ (uint32_t)pat.arp_on << 9 ^
                      (uint32_t)rec_on << 10 ^ (uint32_t)edit_page2 << 11 ^ (uint32_t)glo_page2 << 12 ^ (uint32_t)env_page2 << 13 ^
                      (uint32_t)set.lock << 14 ^ (uint32_t)(seq.n != 0) << 16;
        if (fs != drawn_footer) {
            if (message) ui_footer(message, C_INK); else draw_footer(page);
            drawn_footer = fs;
        }
#if !BOARD_SMK37
        uint8_t battery_level = read_battery_level(now);
        if (battery_drawn != battery_level) { draw_battery(battery_level); battery_drawn = battery_level; }
#endif
        idle_ok = 0;
    }
}
