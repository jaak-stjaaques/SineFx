# SINEFX

<p align="center">
  <img src="docs/screenshots/boot.png" width="320" alt="SINEFX boot screen: a sine that folds, then crushes into steps that echo away, a die on its first crest">
  <img src="docs/screenshots/fx.png" width="320" alt="FX page: the signal path, SINE, the fourteen effects in their rolled order with a bar each, WASP">
</p>
<p align="center">
  <img src="docs/screenshots/home.png" width="320" alt="HOME page: a scope on the sound, the chain as a strip of colours, WILDNESS, HISTORY, CHAIN WET, GLIDE">
  <img src="docs/screenshots/edit.png" width="320" alt="EDIT page: the Wasp filter's curve, CUTOFF, RESONANCE, MODE, DIRT">
</p>

> [!WARNING]
> **Not tested on a real FM‑1 yet.** SINEFX has only been tested on a computer. Install it on your FM‑1 at your own
> risk, and keep the stock firmware or another firmware ready to flash back.

SINEFX is **one plain sine and fourteen effects in series** on the **M‑VAVE FM‑1**, with a **Wasp‑style filter** at
the end. You never edit an effect: **every press of FX rolls the whole chain again**, a new order and new settings for
all fourteen. The effects are the sound design.

- **Fourteen effects, chosen so a sine has somewhere to go**: FOLD, DRIVE, SUB, RING make harmonics; SHIFT, CRUSH,
  VOWEL make the odd ones; PHASER, CHORUS, FLANGE, SLICE move; TAPE, REVERSE, VERB make space. The order is rolled
  too: a reverb before the folder, a sub‑octave after the ring.
- **WILDNESS** sets how far the dice go. **HISTORY** brings back the last 8 rolls. **SEL** locks the order (rolls change
  only the settings); **SEL + FX** shuffles only the order.
- **Every roll about as loud as the last**: a silent test tone measures each new chain, a leveler settles it in its
  first moment, a limiter keeps the peaks. Measured over 40 rolls at three WILDNESS settings: a typical spread of
  0.4 to 1.5 dB, no clicks, no DC (`tests/sound_check.py`).
- **The Wasp**, after the whole chain: a 12 dB state‑variable filter in the manner of the Doepfer A‑124, LP > BP > HP >
  NOTCH in one morph, its dirt, its own envelope.
- **ARP**, a **32‑step SEQ** with **AUTO ROLL** (a new chain every few bars while it plays), **48 scales**, four voices
  (or one, gliding).
- **8 sounds and 8 USER slots**: SAVE keeps the sound and its whole roll. Every button has one job, one page each.
- **Dinghy inside**: MIDI clock sync, MIDI in and out, USB audio, FM‑1 Mirror, the backup page.

[Read the operator manual](docs/OPERATOR-MANUAL.md) · [Credits and licenses](LICENSING.md) · [Changelog](CHANGELOG.md)

**Version 0.0.1** builds as `sinefx_0.0.1.fwsc` (on the `build` branch; a tagged release: `sinefx-0.0.1.fwsc`). The
host tests and the sound check pass. The sound costs the FM‑1 about as much as SWELL's (measured on the computer).

## Build

SINEFX builds like [Dinghy](https://github.com/zvenson/dinghy), the platform it is written on: Python 3 with Pillow,
the JieLi toolchain (`tools/get_toolchain.sh`) and three files of the JieLi AC79 SDK, then `sh build.sh` (macOS:
through Docker). `sh tests/run_host.sh` runs SINEFX on your computer: the screens as PNG, the sound as WAV;
`python3 tests/sound_check.py` rolls the chain many times and checks the levels. Every push to `main` builds the
package on GitHub and leaves it on the `build` branch.

## Credits

SINEFX is written on [Dinghy](https://github.com/zvenson/dinghy) by zvenson (its platform, MIDI clock sync, MIDI, mirror
and backup kit), which carries the [Felucca](https://github.com/hugelton/Felucca) and
[SLOOP](https://github.com/isod89/sloop-fm1) platform work, as [SWELL](https://github.com/jaak-stjaaques/Swell) has it.
The scales and the look of the pages come from SWELL, [LOOPHEADS](https://github.com/jaak-stjaaques/LOOPHEADS-public),
[BUOY](https://github.com/jaak-stjaaques/BUOY) and [PLUMB](https://github.com/jaak-stjaaques/Plumb). The screen font is
[IBM Plex Mono](https://github.com/IBM/plex). The filter is modelled on the Doepfer A‑124 Wasp; the frequency shifter
uses Olli Niemitalo's all‑pass Hilbert pairs.

The firmware is distributed under [GPL-3.0-only](LICENSE). The [full credits](LICENSING.md) keep the upstream notices
and list the separately licensed assets.
