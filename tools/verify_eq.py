"""Check a recording of the EQ self-test (KRETSA_SELFTEST=5).

    python tools/verify_eq.py rec.wav library/TRACKS/T000.ADP

Deck A plays T000 from 1:00 and every 4 s the mixer moves to the next setting
in SCRIPT (src/main.c, eq_script). For each, half a second of the recording is
compared with the track run through the simulated filters (tools/dsp/eq.py):
how well the waveforms match, and the level against the neutral setting.
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parent / 'dsp'))
import eq  # noqa: E402
import verify_playback as v  # noqa: E402

SCRIPT = [('all centred', (0, 0, 0, 0)), ('LOW killed', (-64, 0, 0, 0)), ('MID killed', (0, -64, 0, 0)),
          ('HI killed', (0, 0, -64, 0)), ('LOW +32, MID -20, HI +10', (32, -20, 10, 0)),
          ('filter LP -16', (0, 0, 0, -16)), ('filter LP -40', (0, 0, 0, -40)), ('filter HP +20', (0, 0, 0, 20)),
          ('filter HP +44', (0, 0, 0, 44)), ('all centred', (0, 0, 0, 0))]


def main():
    rate, L, R = v.read_wav(sys.argv[1])
    (a0, AL, AR), = v.decode_ref(sys.argv[2], [(58, 101)])
    renv = v.envelope(L, R, rate)
    k = (60 * v.REF_RATE - a0) * v.ENV // v.REF_RATE
    envA = v.envelope(AL, AR, v.REF_RATE)[k:k + 300]
    _, e0 = max((v.corr(renv[j:j + 300], envA), j) for j in range(1000, 2400))
    t0, ratio, bad, unity, pos0 = e0 / v.ENV, v.REF_RATE / rate, 0, None, None
    print(f'playback starts at {t0:.2f} s')
    print(f'{"setting":26} {"match L":>8} {"R":>8} {"level":>8}')
    for i, (name, knobs) in enumerate(SCRIPT):
        at, n = 4 * i + 2.0, rate // 2
        s = int((t0 + at) * rate)
        if s + n > len(L):
            print(f'{name:26} not in the recording')
            bad += 1
            continue
        guess = 60 * v.REF_RATE + at * v.REF_RATE if pos0 is None else pos0 + (s - s0) * ratio
        # filter from 1 s earlier, so the filters have settled
        # (and the first time, search +-1.5 beats: one beat looks like the next)
        wide = 30000 if pos0 is None else 8
        a = int(guess) - a0 - v.REF_RATE - wide
        refs = [eq.model(ch[a:a + 2 * v.REF_RATE + 2 * wide], knobs) for ch in (AL, AR)]
        c, p = v.align_list(list(L[s:s + 4096]), refs[0], a + a0, guess, ratio, wide)
        if pos0 is None:
            pos0, s0 = p, s
        cs, gain = [], 0
        for ch, ref in zip((L, R), refs):
            x = list(ch[s:s + n])
            y = v.resample(ref, a + a0, p, ratio, n)
            cs.append(v.corr(x, y))
            gain += sum(q * w for q, w in zip(x, y)) / sum(w * w for w in y) / 2
        unity = unity or gain
        off = abs(gain / unity - 1)
        ok = min(cs) > 0.995 and off < 0.05      # the chip's rounding shows when little is left
        bad += not ok
        print(f'{name:26} {cs[0]:8.4f} {cs[1]:8.4f} {gain / unity:7.3f}x' + ('' if ok else '   <--'))
    print(f'neutral level: {unity:.3f} of the decoded samples')
    print('\nPASS' if not bad else f'\n{bad} problem(s)')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
