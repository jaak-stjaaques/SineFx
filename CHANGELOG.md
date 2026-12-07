# Changelog

## 0.0.1

The first SINEFX, on Dinghy (taken from SWELL 0.1.6's platform).

- A plain sine, four voices, into **fourteen effects in series**: FOLD, DRIVE, SUB, RING, SHIFT, CRUSH, VOWEL, PHASER,
  CHORUS, FLANGE, SLICE, TAPE, REVERSE, VERB. **FX rolls them**: a new order and new settings for all fourteen, on
  every press. No effect is ever edited by hand. SEL locks the order (rolls change only the settings); SEL held + FX
  shuffles only the order.
- **WILDNESS** (SELECT, or knob 1 on HOME and FX) sets how far the dice go; **HISTORY** (ALGORITHM, or knob 2) goes back
  through the last 8 rolls.
- **The Wasp** after the whole chain: a 12 dB state-variable filter in the manner of the Doepfer A-124, LP > BP > HP >
  NOTCH in one morph, with its CMOS dirt; its own envelope, key tracking, MIDI CC 74 and 71.
- **Every roll about as loud as the last**: a silent test tone measures each new chain (makeup), a leveler settles it in
  its first 0.8 s of sound, a limiter keeps the peaks under about -6 dB. `tests/sound_check.py`: 40 rolls at three
  WILDNESS settings, typical spread 0.4 to 1.5 dB, no clicks at the swaps, no DC.
- The chain and the Wasp run at 22.05 kHz, 32-bit integer maths on the hot path: about as heavy for the FM-1 as SWELL.
- ARP (UP, DOWN, UP DOWN, RANDOM, AS PLAYED; 1 to 3 octaves), a 32-step SEQ recorded from the keys, **AUTO ROLL**
  (a new roll every 1, 2, 4 or 8 bars while the SEQ plays), 48 scales, MIDI in and out, clock sync, FM-1 Mirror,
  backup.
- 8 factory sounds (each a roll from a fixed seed) and 8 USER slots: SAVE keeps the sound and its whole roll.
