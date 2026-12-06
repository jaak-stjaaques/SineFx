/*
 * Desktop test for the SineFx sound engine (not part of the firmware).
 *
 *   render_test stats <rolls> <wildness>   loudness of many rolls, with and without level matching
 *   render_test demo  <file.wav> <rolls> <wildness>   audio demo, FX pressed every 4 s
 *
 * Every roll plays the same phrase: a short melody, then a 3-note chord.
 */
#include "../dsp/sinefx_dsp.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int sfx_test_no_level;
extern SfxRoll *sfx_test_cur(SfxEngine *e);

#define SR 44100
#define SEG (SR * 4)

/* phrase: 8 eighth notes at 120 bpm (2 s), then a held chord (1.6 s), 0.4 s rest */
static void phrase_events(SfxEngine *e, int t) {
    static const int mel[8] = { 48, 55, 60, 63, 62, 55, 58, 60 };
    int eighth = SR / 4;
    if (t < 8 * eighth) {
        int i = t / eighth, r = t % eighth;
        if (r == 0) sfx_note_on(e, mel[i], 0.9f);
        if (r == eighth * 3 / 4) sfx_note_off(e, mel[i]);
    } else if (t == 8 * eighth) {
        sfx_note_on(e, 51, 0.8f); sfx_note_on(e, 55, 0.8f); sfx_note_on(e, 58, 0.8f);
    } else if (t == 8 * eighth + (int)(1.6 * SR)) {
        sfx_note_off(e, 51); sfx_note_off(e, 55); sfx_note_off(e, 58);
    }
}

static void render_segment(SfxEngine *e, float *buf) {
    for (int t = 0; t < SEG; t++) { phrase_events(e, t); sfx_render(e, buf + t, 1); }
}

static double seg_db(const float *b, double *peak) {
    double s = 0; *peak = 0;
    for (int i = SR / 4; i < SEG; i++) { s += b[i] * b[i]; if (fabs(b[i]) > *peak) *peak = fabs(b[i]); }
    return 10.0 * log10(s / (SEG - SR / 4) + 1e-12);
}

static void write_wav(const char *path, const float *x, int n) {
    FILE *f = fopen(path, "wb");
    int data = n * 2, v;
    fwrite("RIFF", 1, 4, f); v = 36 + data; fwrite(&v, 4, 1, f);
    fwrite("WAVEfmt ", 1, 8, f); v = 16; fwrite(&v, 4, 1, f);
    short s16 = 1; fwrite(&s16, 2, 1, f); fwrite(&s16, 2, 1, f);
    v = SR; fwrite(&v, 4, 1, f); v = SR * 2; fwrite(&v, 4, 1, f);
    s16 = 2; fwrite(&s16, 2, 1, f); s16 = 16; fwrite(&s16, 2, 1, f);
    fwrite("data", 1, 4, f); fwrite(&data, 4, 1, f);
    for (int i = 0; i < n; i++) { float c = x[i] < -1 ? -1 : x[i] > 1 ? 1 : x[i]; short q = (short)(c * 32767); fwrite(&q, 2, 1, f); }
    fclose(f);
}

static void stats(int rolls, float wild, int nolevel, double *out_min, double *out_max, double *out_sd, double *out_pk) {
    sfx_test_no_level = nolevel;
    SfxEngine *e = sfx_engine_static();
    sfx_init(e, 12345);
    sfx_settings(e)->wildness = wild;
    float *b = malloc(sizeof(float) * SEG);
    double mn = 1e9, mx = -1e9, sum = 0, sum2 = 0, pk = 0;
    for (int r = 0; r < rolls; r++) {
        sfx_roll(e, SFX_ROLL_ALL);
        render_segment(e, b);
        double p, d = seg_db(b, &p);
        if (d < mn) mn = d;
        if (d > mx) mx = d;
        sum += d; sum2 += d * d; if (p > pk) pk = p;
        if (getenv("SFX_SHOW") && (d < -16.5 || d > -10.5) && !nolevel) {
            printf("  %.1f dB makeup %+.1f:", d, sfx_makeup_db(e));
            for (int k = 0; k < SFX_NUM_FX; k++) { int id = sfx_order(e)[k]; const SfxFx *f = sfx_fx(e, id);
                printf(" %s%.0f", sfx_fx_name(id), f->mix * 100); }
            printf("\n");
        }
    }
    double m = sum / rolls;
    *out_min = mn; *out_max = mx; *out_sd = sqrt(sum2 / rolls - m * m); *out_pk = pk;
    free(b);
}

int main(int argc, char **argv) {
    if (argc >= 4 && !strcmp(argv[1], "stats")) {
        int rolls = atoi(argv[2]); float w = (float)atof(argv[3]);
        double mn, mx, sd, pk;
        stats(rolls, w, 1, &mn, &mx, &sd, &pk);
        printf("WITHOUT level matching: min %.1f dB  max %.1f dB  range %.1f dB  spread(sd) %.1f dB  peak %.2f\n", mn, mx, mx - mn, sd, pk);
        stats(rolls, w, 0, &mn, &mx, &sd, &pk);
        printf("WITH    level matching: min %.1f dB  max %.1f dB  range %.1f dB  spread(sd) %.1f dB  peak %.2f\n", mn, mx, mx - mn, sd, pk);
        return 0;
    }
    if (argc >= 5 && !strcmp(argv[1], "demo")) {
        int rolls = atoi(argv[3]); float w = (float)atof(argv[4]);
        SfxEngine *e = sfx_engine_static();
        sfx_init(e, 777);
        sfx_settings(e)->wildness = w;
        float *all = malloc(sizeof(float) * SEG * rolls);
        for (int r = 0; r < rolls; r++) {
            sfx_roll(e, SFX_ROLL_ALL);
            render_segment(e, all + r * SEG);
            printf("roll %2d:", r + 1);
            for (int k = 0; k < SFX_NUM_FX; k++) {
                int id = sfx_order(e)[k];
                const SfxFx *f = sfx_fx(e, id);
                if (f->amount > 0.3f) printf(" %s", sfx_fx_name(id));
            }
            printf("   (makeup %+.1f dB)\n", sfx_makeup_db(e));
        }
        write_wav(argv[2], all, SEG * rolls);
        free(all);
        return 0;
    }
    if (argc >= 2 && !strcmp(argv[1], "each")) {
        /* each effect alone, at its strongest rolls, vs. the dry sine */
        sfx_test_no_level = 1;
        SfxEngine *e = sfx_engine_static();
        float *b = malloc(sizeof(float) * SEG);
        sfx_init(e, 99); { SfxRoll *c = sfx_test_cur(e); for (int i = 0; i < SFX_NUM_FX; i++) c->fx[i].mix = 0; c->makeup = 1; }
        render_segment(e, b); double pk, ref = seg_db(b, &pk);
        printf("dry: %.1f dB\n", ref);
        for (int id = 0; id < SFX_NUM_FX; id++) {
            double lo = 1e9, hi = -1e9, sum = 0; int n = 12;
            for (int r = 0; r < n; r++) {
                sfx_init(e, 1000 + r * 7 + id); sfx_settings(e)->wildness = 1.0f;
                SfxRoll *c = sfx_test_cur(e);
                for (int i = 0; i < SFX_NUM_FX; i++) if (i != id) c->fx[i].mix = 0;
                c->makeup = 1;
                render_segment(e, b); double d = seg_db(b, &pk) - ref;
                if (d < lo) lo = d;
                if (d > hi) hi = d;
                sum += d;
            }
            printf("%-8s avg %+5.1f  min %+5.1f  max %+5.1f dB\n", sfx_fx_name(id), sum / n, lo, hi);
        }
        return 0;
    }
    fprintf(stderr, "usage: render_test stats <rolls> <wildness> | demo <out.wav> <rolls> <wildness>\n");
    return 1;
}
