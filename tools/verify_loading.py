"""Check a recording of the loading self-test (KRETSA_SELFTEST=4).

    python tools/verify_loading.py rec.wav [--library library]

Deck A plays T000 from 0:00; deck B starts on T001 in sync, and a new track is
loaded on it at 4, 10, 16, 22, 28... s. The crossfader is all A until 21 s,
then all B. So:
  1. up to 21 s, deck A must match its track in every 50 ms window: loading on
     the other deck may not disturb it;
  2. after 21 s, deck B must never fall silent around a load: the old track has
     to play until the new one takes over. Reports the quietest 10 ms and any
     gap, and which track is heard before and after.
"""
import argparse
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import verify_playback as v  # noqa: E402


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('wav')
    ap.add_argument('--library', type=Path, default=Path('library'))
    args = ap.parse_args()
    tracks = json.loads((args.library / 'tracks.json').read_text('utf-8'))
    adp = [args.library / 'TRACKS' / f'{t["base"]}.ADP' for t in tracks]

    rate, L, R = v.read_wav(args.wav)
    (a0, AL, AR), = v.decode_ref(adp[0], [(0, 23)])
    renv, envA = v.envelope(L, R, rate), v.envelope(AL, AR, v.REF_RATE)
    # playback start: best match after the BIOS jingle
    score, e0 = max((v.corr(renv[j:j + 300], envA[:300]), j) for j in range(1000, 2200, 2))
    score, e0 = max((v.corr(renv[j:j + 300], envA[:300]), j) for j in range(e0 - 4, e0 + 5))
    t0 = e0 / v.ENV
    print(f'playback starts at {t0:.2f} s (match {score:.3f})')
    ratio, bad = v.REF_RATE / rate, 0

    s0 = int((t0 + 2) * rate)
    c, p = v.align_list(list(L[s0:s0 + 4096]), AL, a0, 2 * v.REF_RATE, ratio, 3000)
    n, s, total, hurt = rate // 20, int((t0 + 0.3) * rate), 0, []
    while s + n < (t0 + 20.8) * rate:
        ref = v.resample(AL, a0, p + (s - s0) * ratio, ratio, n)
        if sum(x * x for x in ref) / n > 2500:
            total += 1
            cc = v.corr(list(L[s:s + n]), ref)
            if cc < 0.99:
                hurt.append((round(s / rate - t0, 2), round(cc, 3)))
        s += n
    print(f'deck A during loads on B: {len(hurt)} of {total} windows damaged {hurt[:8]}')
    bad += len(hurt)

    print('\nloads on the playing deck B:')
    for k in range(3, 10):
        at = 4 + 6 * k
        a, b = int((t0 + at - 0.5) * v.ENV), int((t0 + at + 2.5) * v.ENV)
        if b > len(renv):
            break
        seg = renv[a:b]
        gaps, run = [], 0
        for x in seg + [1e9]:
            if x < 60:
                run += 1
            else:
                if run:
                    gaps.append(run * 10)
                run = 0
        longest = max(gaps, default=0)
        new = tracks[(1 + k + 1) % len(tracks)]
        print(f'  {at} s -> {new["title"]:15} quietest 10 ms: {min(seg):6.0f} of {sum(seg) / len(seg):6.0f} average, '
              f'longest silence {longest} ms' + ('' if longest <= 20 else '   <--'))
        bad += longest > 20
    print('\nPASS' if not bad else f'\n{bad} problem(s)')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
