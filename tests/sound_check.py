#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""SINEFX's sound check: many rolls of the chain, the same phrase through each, on the computer.

  python3 tests/sound_check.py            the rolls at three WILDNESS settings, and the worst cases
  python3 tests/sound_check.py --quick    fewer rolls

Each scenario drives the FM-1's panel (keys, buttons, encoders) through the host build and listens to what comes out:
  LEVEL  each roll's loudness (RMS while it plays, the leveler settled), in dB under the FM-1's full scale
  RANGE  the quietest and the loudest roll apart, and the typical spread (sd): the rolls should be about as loud
  PEAK   the highest sample (the FM-1's ceiling is 32767; SINEFX's soft ceiling sits at about 16000)
  CLICK  the sharpest jump against the loudness around it, at the swaps between rolls too (over ~12 is suspect)
  DC     the largest offset of a roll
A scenario FAILS when PEAK > 20000, a CLICK is suspect, or the typical spread is over 2 dB. The WAVs: build/host/check/."""
import array
import math
import subprocess
import sys
import wave
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "build/host/check"
BIN = OUT / "dinghy"
FS = 44100

# FM-1 panel numbers (platform.c)
OCT_DN, OCT_UP, FX, SEL, ENV, LFO, EDIT, GLO, HOME, SAVE, ARP, SEQ, PLAY, REC = range(14)
E_SEL, E_ALG, K1, K2, K3, K4, E_PRE = range(7)

ROLL_MS = 3200
PHRASE = [(0, 1 << 7), (250, 0), (300, 1 << 11), (550, 0), (600, 1 << 14), (850, 0), (900, 1 << 9), (1150, 0),
          (1200, 1 << 7 | 1 << 11 | 1 << 14), (2700, 0)]   # four notes, then a chord held


def build():
    OUT.mkdir(parents=True, exist_ok=True)
    subprocess.run(["cc", "-O2", "-Wall", "-Wno-unused-function", "-DDINGHY_HOST", '-DAPP_VER="check"',
                    "-Ifirmware/hal", "-Ifirmware/src", "-Ifirmware/gen", "-o", str(BIN), "firmware/src/dinghy.c"],
                   cwd=ROOT, check=True)


def run(name, lines, end):
    script = OUT / f"{name}.txt"
    script.write_text("\n".join(lines + [f"{end} end"]) + "\n")
    subprocess.run([str(BIN), str(OUT / name), str(script)], cwd=ROOT, check=True, stdout=subprocess.DEVNULL)
    with wave.open(str(OUT / f"{name}.wav")) as w:
        a = array.array("h", w.readframes(w.getnframes()))
    return a[0::2]


def rolls_scenario(name, wild, n, extra=()):
    lines, t = [], 400
    lines.append("100 enc 0 -20")                   # WILDNESS 0, then up
    if wild:
        lines.append(f"150 enc 0 {wild // 5}")
    lines += list(extra)
    starts = []
    for r in range(n):
        lines.append(f"{t} btn {FX}")
        starts.append(t)
        for dt, mask in PHRASE:
            lines.append(f"{t + 200 + dt} keys {mask:#x}")
        t += ROLL_MS
    x = run(name, lines, t + 200)
    levels, dcs = [], []
    for st in starts:
        a = (st + 900) * FS // 1000             # (the swap, the quick leveling: done)
        b = (st + 3000) * FS // 1000
        seg = x[a:b]
        ms = sum(v * v for v in seg) / max(1, len(seg))
        levels.append(10 * math.log10(ms / 32767 ** 2 + 1e-12))
        dcs.append(abs(sum(seg) / max(1, len(seg))))
    return x, levels, dcs


def click_score(x):
    """the sharpest sample-to-sample jump against the RMS of the 10 ms around it"""
    worst = 0.0
    step = 441
    for i in range(step, len(x) - step, 64):
        d = abs(x[i] - x[i - 1])
        if d < 1500:
            continue
        seg = x[i - step:i + step]
        rms = math.sqrt(sum(v * v for v in seg) / len(seg)) + 300
        worst = max(worst, d / rms)
    return worst


def report(name, x, levels, dcs):
    lv = sorted(levels)
    mean = sum(lv) / len(lv)
    sd = math.sqrt(sum((v - mean) ** 2 for v in lv) / len(lv))
    peak = max(abs(v) for v in x)
    click = click_score(x)
    fail = peak > 20000 or click > 12 or sd > 2.0
    print(f"{name:22s} LEVEL {mean:6.1f} dB  RANGE {lv[-1] - lv[0]:4.1f} dB (sd {sd:3.1f})  quietest {lv[0]:6.1f}  "
          f"PEAK {peak:5d}  CLICK {click:4.1f}  DC {max(dcs):5.0f}  {'FAIL' if fail else 'ok'}")
    return fail


def main():
    quick = "--quick" in sys.argv
    n = 12 if quick else 40
    build()
    fail = False
    for wild in (20, 50, 100):
        x, lv, dc = rolls_scenario(f"rolls_wild{wild}", wild, n)
        fail |= report(f"{n} rolls, WILDNESS {wild}", x, lv, dc)
    # the worst cases: the Wasp wide open and resonant, all its dirt; and four voices, an octave up
    wasp = [f"{120 + i} {line}" for i, line in enumerate(
        [f"btn {EDIT}", f"enc {K1} 60", f"enc {K2} 60", f"enc {K4} 60"])]
    x, lv, dc = rolls_scenario("wasp_wide_open", 100, n // 2, wasp)
    fail |= report("Wasp open, RES, DIRT", x, lv, dc)
    up = [f"130 btn {OCT_UP}", f"131 btn {OCT_UP}"]
    x, lv, dc = rolls_scenario("two_octaves_up", 100, n // 2, up)
    fail |= report("two octaves up", x, lv, dc)
    print("SOUND CHECK FAILED" if fail else "sound check: ok")
    sys.exit(1 if fail else 0)


if __name__ == "__main__":
    main()
