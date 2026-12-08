# SINEFX operator manual

SINEFX 0.0.1 for the M‑VAVE FM‑1. One plain sine, fourteen effects in series, a Wasp filter at the end.

## The idea in one minute

<p align="center"><img src="screenshots/boot.png" width="320" alt="The boot screen: a sine that folds, then crushes into steps that echo away, a die on its first crest"></p>

SINEFX is one plain sine wave and fourteen effects in series, then a filter. **You never edit an effect.** Press
**FX** and the whole chain is rolled again: a new order and new settings for all fourteen. The effects are the sound
design. The filter (the **Wasp**, after all of them), the envelopes and the LFO are yours.

```
4 sine voices ─► 14 effects, in the order rolled ─► WASP filter ─► level match ─► out
```

1. Play some keys. The sound you hear is **FIRST LIGHT**, a roll that comes with SINEFX.
2. Press **FX**. A new chain: listen. Press it again, and again.
3. Turn **SELECT** (the WILDNESS): to the left, rolls are gentle (more effects nearly dry); to the right, wild.
4. Lost a sound you liked? Turn **ALGORITHM** to the left: HISTORY goes back through the last 8 rolls.
5. Like it? **SAVE** keeps it (the whole chain too) in a USER slot. **PRESETS** browses the sounds.

## On every page

```
SINEFX                    [battery]     the page
FIRST LIGHT  #4          ▬▬▬|▬▬         the sound line: the sound, the roll (#4; -2 going back in HISTORY),
[ the picture ]                          the level coming out (the tick: where the leveler holds it)
1 WILDNESS             50%               the four knobs, KNOB 1..4
2 HISTORY              NOW
3 CHAIN WET           100%
4 GLIDE                OFF
FX: ROLL THE CHAIN                       what a button does here, or what just happened
```

The keys **glow** where the notes of the scale are, and the keys you hold are **lit**. **FX** flashes on every roll;
**SEL** is lit while the order is locked.

## The panel

| Control | What it does |
| --- | --- |
| **Keys** | A **note**, snapped to the scale. Up to 4 at once (EDIT 2: VOICES) |
| **SELECT** (encoder) | **WILDNESS**, on every page: to the left, gentle rolls; to the right, wild ones |
| **ALGORITHM** (encoder) | **HISTORY**: to the left, older rolls (the last 8); to the right, back to the newest |
| **PRESETS** (encoder) | The **sounds**: 8 factory, then USER 1..8 |
| **OCT+ / OCT−** | The keys an **octave** up / down (−2 .. +2) |
| **FX** | **A new roll** on every press, and the FX page: the signal path |
| **SEL** | **LOCK**: the order of the chain stays; FX rolls only the settings. Again: free |
| **SEL held + FX** | Only the **order** is shuffled; every setting stays |
| **PLAY/STOP** | Starts and stops the **SEQ** (a MIDI clock's transport follows) |
| **REC** | Records the **SEQ** (see SEQ) |
| **HOME, EDIT, ENV, LFO, ARP, SEQ, GLO** | Their page. Pressed again on their own page: **EDIT**, **ENV** and **GLO** show their second page, **LFO** and **ARP** turn on or off |
| **SEQ** held on the SEQ page | Clears the SEQ |
| **SAVE** | The sound into a USER slot: the Wasp, envelopes, LFO, ARP, and the roll. Also saves the settings |
| **MASTER** | The volume |

## HOME: the sound, live

<p align="center"><img src="screenshots/home.png" width="320" alt="HOME: a scope on the sound, the chain as a strip of colours; WILDNESS, HISTORY, CHAIN WET and GLIDE"></p>

The picture is a scope on what comes out, and the chain as a strip of fourteen colours, in its order.

| Knob | | |
| --- | --- | --- |
| 1 | **WILDNESS** | As SELECT: how far the next roll goes |
| 2 | **HISTORY** | As ALGORITHM: back through the last rolls |
| 3 | **CHAIN WET** | How much of the chain, against the plain sine |
| 4 | **GLIDE** | From note to note |

## FX: the roll

<p align="center"><img src="screenshots/fx.png" width="320" alt="FX: the signal path, SINE, the fourteen effects in their rolled order with a bar each, WASP"></p>

**Every press of FX is a new roll.** The picture is the signal path: SINE, the fourteen in their order (1 to 14, two
columns, each with its strength as a bar), WASP.

| Knob | | |
| --- | --- | --- |
| 1 | **WILDNESS** | How far the dice go |
| 2 | **HISTORY** | Back through the last rolls |
| 3 | **WET** | How much of the chain |
| 4 | **ORDER** | FREE or LOCKED (as SEL) |

### The fourteen effects

The colours on the screen tell what each one does.

| Colour | Effects | What they do to a sine |
| --- | --- | --- |
| Teal: **tone** | FOLD, DRIVE, SUB, RING | make harmonics: a wavefolder, an overdrive, a sub-octave (one or two down), a ring modulator tuned to the note |
| Violet: **odd** | SHIFT, CRUSH, VOWEL | the inharmonic: a frequency shifter (slow beating, dissonance, metal), a bitcrusher and rate reducer, a formant filter that moves between two vowels |
| Blue: **movement** | PHASER, CHORUS, FLANGE, SLICE | motion: a 4-stage phaser, a 3-voice chorus, a flanger (feedback either way), a rhythmic gate on the tempo |
| Grey: **space** | TAPE, REVERSE, VERB | time: a tape echo with wow and flutter (on the tempo), a reverse echo, a small plate |

Each roll gives every effect a strength (the bar on the FX page) and its own settings. Some land almost dry (grey on
the FX page): that is what keeps rolls different from each other. At high WILDNESS fewer are dry, and the dice go
further (heavier folds, fewer bits, bigger shifts).

Because the order is rolled too, the same effects make very different sounds: a reverb *before* the folder folds the
whole reverb tail; a sub-octave *after* the ring modulator follows the ring's new pitch.

### The level

Every roll comes out about as loud as the one before, at about the loudness of SWELL and PLUMB:

1. each effect keeps about the same level in and out;
2. when you press FX, a silent test tone is played through the new chain and sets a makeup gain;
3. in the first 0.8 s of sound after a roll, a leveler settles the rest, then becomes slow (no pumping);
4. a limiter and a soft ceiling keep the peaks under about −6 dB of the FM-1's full scale.

The new chain fades in over 12 ms; the old one's echoes are cleared.

## EDIT: the Wasp

<p align="center"><img src="screenshots/edit.png" width="320" alt="EDIT: the Wasp filter's curve; CUTOFF, RESONANCE, MODE and DIRT"> <img src="screenshots/edit2.png" width="320" alt="EDIT 2: ENV AMOUNT, KEY TRACK and VOICES"></p>

The Wasp is the filter after all fourteen effects. The picture is its curve as it is now, its envelope and LFO in it.

| Knob | EDIT | EDIT 2 (EDIT pressed again) |
| --- | --- | --- |
| 1 | **CUTOFF**, 20 Hz to 9.5 kHz | **ENV AMOUNT**, −100 .. +100 % |
| 2 | **RESONANCE** | **KEY TRACK** |
| 3 | **MODE**: LP, then morphing to BP, HP and NOTCH (LP>BP 40% is between the two) | **VOICES** (1: mono, glides from note to note) |
| 4 | **DIRT**: the overdrive inside the filter, as the A‑124's CMOS inverters | |

## ENV

<p align="center"><img src="screenshots/env.png" width="320" alt="ENV VOICES: the voices' envelope"> <img src="screenshots/env2.png" width="320" alt="ENV WASP: the Wasp's envelope, again on every new note"></p>

| Knob | ENV: the voices | ENV 2: the Wasp's (ENV pressed again) |
| --- | --- | --- |
| 1 | **ATTACK** | **ATTACK** |
| 2 | **DECAY** | **DECAY** |
| 3 | **SUSTAIN** | **SUSTAIN** |
| 4 | **RELEASE** | **RELEASE** |

The Wasp's envelope starts again on every new note and lets go when no key is held.

## LFO

<p align="center"><img src="screenshots/lfo.png" width="320" alt="LFO: the wave; TARGET, RATE, DEPTH and SHAPE"></p>

| Knob | | |
| --- | --- | --- |
| 1 | **TARGET** | CUTOFF, PITCH, CHAIN WET, VOLUME, RESONANCE |
| 2 | **RATE** | |
| 3 | **DEPTH** | Turning it up switches the LFO on |
| 4 | **SHAPE** | SINE, TRIANGLE, SQUARE, RANDOM |

**LFO pressed again** turns it on or off.

## ARP

<p align="center"><img src="screenshots/arp.png" width="320" alt="ARP ON: the pattern going up; PATTERN, RATE, RANGE and GATE"></p>

Hold keys: the arp plays them on the tempo (or the MIDI clock's). **ARP pressed again**: on / off.

| Knob | | |
| --- | --- | --- |
| 1 | **PATTERN** | UP, DOWN, UP DOWN, RANDOM, AS PLAYED |
| 2 | **RATE** | |
| 3 | **RANGE** | 1 to 3 octaves |
| 4 | **GATE** | |

## SEQ

<p align="center"><img src="screenshots/seq.png" width="320" alt="SEQ: the recorded steps; RATE, GATE, LENGTH and AUTO ROLL"></p>

32 steps, a note each.

- **REC** while stopped: each key is the next step; **SEL** is a rest; REC again: done.
- **REC** while playing: the keys you play replace the step that sounds.
- **PLAY** plays it. **Hold SEQ** clears it.

| Knob | | |
| --- | --- | --- |
| 1 | **RATE** | 1/8, 1/16, 1/32 |
| 2 | **GATE** | |
| 3 | **LENGTH** | Shorter trims; longer brings steps back |
| 4 | **AUTO ROLL** | A new roll every 1, 2, 4 or 8 bars while it plays (LOCK still holds the order) |

## GLO

<p align="center"><img src="screenshots/glo.png" width="320" alt="GLO: the key and scale on a keyboard; KEY, SCALE, TEMPO and OCTAVE"> <img src="screenshots/glo2.png" width="320" alt="GLO 2: MIDI CH and SYNC"></p>

| Knob | GLO | GLO 2 (GLO pressed again) |
| --- | --- | --- |
| 1 | **KEY** | **MIDI CH** (OMNI or 1–16) |
| 2 | **SCALE**: 48, from CHROMATIC to the ragas; the keys snap to it, the key LEDs glow its notes | **SYNC**: AUTO follows a MIDI clock; INTERNAL ignores it |
| 3 | **TEMPO** | |
| 4 | **OCTAVE** | |

## The sounds

| | |
| --- | --- |
| FIRST LIGHT | gentle: a slow LFO on the cutoff |
| RUST BELL | metallic, a touch of vibrato |
| TAPE GHOST | dark, gliding, the LFO on CHAIN WET |
| BROKEN RADIO | wild, bright, a random LFO; ARP on |
| GLASS WASP | resonant, the LFO on the resonance |
| UNDERTOW | mono, gliding, dirty |
| STATIC CHOIR | slow attack, tremolo |
| PAPER MOON | bright; ARP UP DOWN over 2 octaves |

Each factory sound is a roll from a fixed seed: it is the same every time. USER 1–8 start as copies of them.

## MIDI

Notes in (with velocity) and out, on the channel of GLO 2. CC 74 is the CUTOFF, CC 71 the RESONANCE, CC 7 the volume,
CC 64 the sustain pedal, program change the sounds. A MIDI clock leads the tempo and the transport (SYNC AUTO).

## Good to know

- The chain and the Wasp run at 22.05 kHz (like SWELL's strings), so the folds and the crusher have a little grit of
  their own up high.
- The four voices share one chain and one filter. Chords through FOLD, DRIVE or RING make rich intermodulation:
  try VOICES 1 for a clean mono line.
- The Wasp's envelope is shared by all voices (paraphonic): it starts on every new note.
