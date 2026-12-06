# SineFx

<img src="assets/sinefx_logo.png" width="200" alt="SineFx logo">

A firmware for the M-Vave FM-1. A plain sine wave goes through **14 audio effects in series**, then a **Wasp-style 12 dB filter**.
You never edit the effects. Press **FX** and the whole chain is rolled again: a new order and new settings for every effect.
The effects are the sound design.

```
4 sine voices ─► 14 effects (order + settings rolled) ─► WASP filter ─► level matcher ─► out
```

## The effects

| Role | Effects |
|---|---|
| Make harmonics | FOLD (wavefolder), DRIVE, SUB (flip-flop sub-octave), RING (ring mod tuned to the note) |
| Odd / inharmonic | SHIFT (Bode-style frequency shifter), CRUSH (bits + rate), VOWEL (formant filter) |
| Movement | PHASER, CHORUS, FLANGE, SLICE (tempo-synced gate) |
| Time / space | TAPE (delay with wow & flutter), REVERSE (reverse delay), VERB (small plate) |

All 14 are always in the chain. A roll may leave some of them almost dry, so each roll sounds clearly different.

## Pages

| Button | What it does |
|---|---|
| **HOME** | The signal path: SINE → the 14 effects in the current order → WASP, each with a bar showing how strongly it is set. Read only. |
| **FX** | Press: roll a new chain. Knobs: **WILDNESS** (GENTLE … WILD, how extreme rolls can be) and **HISTORY** (go back through the last 8 rolls). |
| **SEL** | **LOCK**: keep the current order, rolls only change the settings. **SEL + FX**: keep the settings, shuffle only the order. |
| **EDIT** | Wasp filter: CUTOFF, RES, MODE (LP → BP → HP → NOTCH morph), DIRT, ENV amount. Sine: OCTAVE, GLIDE. |
| **ENV** | Amp envelope and filter envelope. |
| **LFO** | Targets: cutoff, pitch, or CHAIN WET (the whole chain at once). |
| **ARP / SEQ / Scale** | As in the other Dinghy firmwares. |

## Even volume between rolls

1. Each effect keeps about the same level in and out (tested one by one).
2. On each roll a silent test tone (two pitches) runs through the tone-shaping effects and sets a makeup gain.
3. A DC blocker, then a leveler that is quick for the first 0.8 s of sound after a roll and slow afterwards, then a soft limiter (never above about −1 dBFS).

Measured over 200 rolls of the same phrase (`tools/render_test stats 200 <wildness>`):

| Wildness | Without matching (range) | With matching (range / typical spread) |
|---|---|---|
| 0.2 | 24.6 dB | 4.1 dB / 0.5 dB |
| 0.5 | 24.0 dB | 4.6 dB / 0.5 dB |
| 1.0 | 29.5 dB | 8.7 dB / 1.2 dB* |

\* The few quieter WILD rolls are heavily sliced rhythms: they measure lower on average because of the gaps between hits.

## Status

- [x] Sound engine: `dsp/sinefx_dsp.c` (portable C, no malloc, ~86 KB RAM incl. 8-roll history; long delays at half rate, int16 buffers)
- [x] Desktop test: `tools/render_test.c`
- [x] Logo: `assets/sinefx_logo.svg`
- [ ] Port onto the Dinghy platform (GUI, buttons, ARP/SEQ/scales, CI build of `sinefx_0.0.1.fwsc`)

## Desktop test

```
gcc -O2 -o render_test tools/render_test.c dsp/sinefx_dsp.c -lm
./render_test stats 200 0.5          # loudness spread over 200 rolls
./render_test each                   # each effect alone vs dry
./render_test demo demo.wav 12 0.6   # 12 rolls, 4 s each
```
