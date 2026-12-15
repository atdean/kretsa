"""Check a recording of the effects self-test (KRETSA_SELFTEST=8; 9 = on deck B).

    python tools/verify_fx.py rec.wav library/TRACKS

The deck plays T000 from 1:00. From 4 s on, every 8 s the next effect in SCRIPT (src/main.c,
fx_script) comes on, and goes off again 5 s later. For each, 0.4 s of the
recording from 3.5 s in is compared with the same music run through the model in
tools/dsp/fx.py: the whole sound, and only what the effect adds. Then, 2.4 s
after it went off, with the dry sound.

From 68 s to 79 s the effect stays on while its type or the echo's time changes
every second. A click there is a jump far sharper than anything in the music.
"""
import math
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parent / 'dsp'))
import eq  # noqa: E402
import fx  # noqa: E402
import verify_playback as v  # noqa: E402

SCRIPT = [('ECHO', (32, 0, 0)), ('REVERB', (64, 0, -20)), ('PHASER', (64, 0, 20)), ('FLANGE', (64, -16, 24)),
          ('CHORUS', (48, 0, 32)), ('FILTER', (10, 0, 16)), ('GATE', (64, 32, 0)), ('PAN', (64, -16, 64))]
RATE = v.REF_RATE
NEUTRAL = (0, 0, 0, 0)
WARM = int(2.9 * RATE)                     # the model runs this long before the part compared


def rms(x):
    return math.sqrt(sum(s * s for s in x) / len(x) + 1e-12)


def fit(x, y):
    """Best gain of y to match x."""
    return sum(a * b for a, b in zip(x, y)) / (sum(b * b for b in y) + 1e-12)


def main():
    rate, L, R = v.read_wav(sys.argv[1])
    lib = Path(sys.argv[2])
    db = (lib / 'TRACKS.DB').read_bytes()
    bpm, grid = struct.unpack_from('>Ii', db, 32 + 20)
    bpm /= 65536
    (a0, AL, AR), = v.decode_ref(str(lib / 'T000.ADP'), [(56, 132)])
    renv = v.envelope(L, R, rate)
    k = (60 * RATE - a0) * v.ENV // RATE
    env = v.envelope(AL, AR, RATE)[k:k + 300]
    _, e0 = max((v.corr(renv[j:j + 300], env), j) for j in range(1000, 2400))
    t0, ratio, bad = e0 / v.ENV, RATE / rate, 0
    print(f'{"effect":8} {"whole L":>8} {"R":>8} {"added L":>8} {"R":>8} {"level":>7} {"after":>8} {"level":>7}')
    n = int(0.4 * rate)

    def dry_at(at, wide, warm):
        """The dry sound around `at` seconds, aligned: (samples, first frame, position of the recording there)."""
        s = int((t0 + at) * rate)
        guess = 60 * RATE + at * RATE
        a = int(guess) - a0 - warm - wide
        a = max(0, a)
        d = [eq.model(ch[a:a + warm + RATE + 2 * wide], NEUTRAL) for ch in (AL, AR)]
        return s, guess, a, d

    # exact alignment from the dry sound before the first effect
    # (the envelope can be a few beats out: one beat looks like the next)
    s, guess, a, d = dry_at(2, 120000, 2000)
    beat = 60 * RATE / bpm
    match, pos0 = max(v.align_list(list(L[s:s + 8192]), d[0], a + a0, guess + q * beat / 4, ratio, 6000)
                      for q in range(-18, 19))
    t0 += ((60 + 2) * RATE - pos0) / RATE
    s0 = s
    print(f'playback starts at {t0:.2f} s (match {match:.4f})')
    unity = None
    for i, (name, knobs) in enumerate(SCRIPT):
        # ---- off again: dry
        s, _, a, d = dry_at(4 + 8 * i + 7.4, 8, 2000)
        p = pos0 + (s - s0) * ratio
        rec = [list(ch[s:s + n]) for ch in (L, R)]
        refs = [v.resample(x, a + a0, p, ratio, n) for x in d]
        after = min(v.corr(x, y) for x, y in zip(rec, refs))
        gain = (fit(rec[0], refs[0]) + fit(rec[1], refs[1])) / 2
        unity = unity or gain
        # ---- on
        s, _, a, d = dry_at(4 + 8 * i + 3.5, 8, WARM)
        low = [eq.model(ch[a:a + len(d[0])], NEUTRAL, low_only=True) for ch in (AL, AR)]
        period = fx.step_of(fx.FX[fx.INDEX[name]], knobs[1]) if fx.FX[fx.INDEX[name]]['steps'] else 0

        def phase(i_, late):
            return (a + a0 + i_ + late - grid) * bpm / 60 / RATE / period if period else 0

        echo = round(period * 60 * RATE / bpm) if name == 'ECHO' else 0
        p = pos0 + (s - s0) * ratio
        rec = [list(ch[s:s + n]) for ch in (L, R)]
        best = None
        lates = (0,) if name in ('ECHO', 'REVERB') else [ms * 44.1 for ms in (-20, -15, -10, -5, 0, 5, 10, 15, 20)]
        if name == 'GATE':                 # sharp edges: where the 172 Hz values fall matters, too
            lates = [ms * 44.1 for ms in (-6, -3, 0, 3, 6)]
        if name == 'FILTER':               # the low-pass it starts from is tuned along with it
            low = None
        for late, grid_at in [(x, g) for x in lates for g in (range(0, 256, 64) if name == 'GATE' else (0,))]:
            if name == 'ECHO' or name == 'REVERB':
                def control(_):
                    return (0.0, 0.0)
            else:
                table = [fx.controls(name, knobs, phase(j - grid_at, late)) for j in range(0, len(d[0]) + 512, 256)]

                def control(i_, table=table, grid_at=grid_at):
                    i_ += grid_at
                    j, f = i_ >> 8, (i_ & 255) / 256
                    return [x + (y - x) * f for x, y in zip(table[j], table[j + 1])]
            if name == 'FILTER':
                low_now = []
                for x in d:
                    lo = bd = 0.0
                    o = []
                    for j, e in enumerate(x):
                        fc = control(j)[0]
                        bd += fc * (e - lo) - fc * fx.FILTER_Q1 * bd
                        lo += fc * bd
                        o.append(lo)
                    low_now.append(o)
                low = low_now
            wet = fx.model(name, d[0], d[1], knobs, control, echo, low)
            g = fx.dry_gain(fx.FX[fx.INDEX[name]], knobs)      # some turn the deck down
            dry = [v.resample(x, a + a0, p, ratio, n) for x in d]
            got_wet = [[x - unity * g * y for x, y in zip(r, q)] for r, q in zip(rec, dry)]
            if name == 'FILTER':           # nothing dry is left
                got_wet = rec
            for lag in (0, 1, 2, 3, 4):
                w = [v.resample(x, a + a0, p - lag, ratio, n) for x in wet]
                c = [v.corr(x, y) for x, y in zip(got_wet, w)]
                if best is None or min(c) > min(best[0]):
                    whole = w if name == 'FILTER' else [[x + y for x, y in zip(q, z)] for q, z in zip(dry, w)]
                    best = (c, [v.corr(x, y) for x, y in zip(rec, whole)],
                            (fit(got_wet[0], w[0]) + fit(got_wet[1], w[1])) / 2 / unity / (g or 1), late / 44.1, lag)
        c, whole, level, late, lag = best
        tail = 0.97 if name in ('ECHO', 'REVERB') else 0.99
        ok = min(whole) > 0.98 and min(c) > 0.95 and abs(level - 1) < 0.06 and after > tail and abs(gain / unity - 1) < 0.04
        bad += not ok
        print(f'{name:8} {whole[0]:8.4f} {whole[1]:8.4f} {c[0]:8.4f} {c[1]:8.4f} {level:6.3f}x {after:8.4f} {gain / unity:6.3f}x'
              f'  sweep {late:+.0f} ms' + ('' if ok else '   <--'), flush=True)
    # ---- clicks: the sharpest corner around each change, against the music's own
    def corner(ch, a, b):
        x = ch[int((t0 + a) * rate):int((t0 + b) * rate)]
        return max(abs(x[j] - 3 * x[j + 1] + 3 * x[j + 2] - x[j + 3]) for j in range(len(x) - 3))

    usual = max(corner(ch, 8 * j + 10, 8 * j + 11.9) for j in range(8) for ch in (L, R))
    worst, at = max((corner(ch, j - 0.05, j + 0.75), j) for j in range(68, 80) for ch in (L, R))
    ok = worst < 1.6 * usual
    bad += not ok
    print(f'changes while on: sharpest corner {worst / usual:.2f}x the music\'s, at {at} s' + ('' if ok else '   <--'))
    print('\nPASS' if not bad else f'\n{bad} problem(s)')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
