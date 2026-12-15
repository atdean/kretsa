"""Check a recording of the loop self-test (KRETSA_SELFTEST=6).

    python tools/verify_loops.py rec.wav [--library library]

The script (loop_script in src/main.c): deck A plays T000 from 1:00 and loops
4 beats, 1/2, 8, none, then IN/OUT, none; at 36 s deck B takes over, synced to
A, and loops 4 beats, 1/2, none. Then A loops 25 s with IN/OUT while B loops 32
beats, and B jumps to a stored loop far away.

Deck A: for each section this builds what should be heard - the track, folded
into the loop - and compares every 50 ms of the recording with it, the loops'
joins included. It is lined up once per section, so a gap, a repeat or a loop
of the wrong length fails from there on. "shift" is how far the deck landed
from where it would have been had nothing been redone.

Deck B changes speed all the time to follow A, so there each 85 ms is located
in the track and its place in the beat compared with A's.
"""
import argparse
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import verify_playback as v  # noqa: E402

FR = v.REF_RATE
# (from, to, half beats looped or None); sections of deck A, seconds
A_SCRIPT = [(0, 4, None), (4, 10, 8), (10, 13, 1), (13, 21, 16), (21, 24, None), (24, 27, None), (27, 33, 'in/out'),
            (33, 36, None), (58, 83, None), (83, 120, 'in/out')]
IN_AT = {27: 24, 83: 58}
B_SCRIPT = [(36, 40, None), (40, 47, 8), (47, 52, 1), (52, 57, None), (120, 140, 64), (140, 170, 64)]
SETTLE = 0.35        # s after an event: the main loop reacts, the deck swaps banks


def fold(p, loop):
    if loop is None or p < loop[1]:
        return p
    return loop[0] + (p - loop[0]) % (loop[1] - loop[0])


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('wav')
    ap.add_argument('--library', type=Path, default=Path('library'))
    ap.add_argument('-v', action='store_true', help='list every window of deck B')
    args = ap.parse_args()
    ta, tb = json.loads((args.library / 'tracks.json').read_text('utf-8'))[:2]
    rate, L, R = v.read_wav(args.wav)
    (a0, AL, AR), = v.decode_ref(args.library / 'TRACKS' / f'{ta["base"]}.ADP', [(58, 124)])
    (b0, BL, BR), = v.decode_ref(args.library / 'TRACKS' / f'{tb["base"]}.ADP', [(57, 90)])
    cue = next(c for c in tb['cues'] if c['hotcue'] == 4)
    later, = v.decode_ref(args.library / 'TRACKS' / f'{tb["base"]}.ADP', [(140, 157)])
    ratio, bad = FR / rate, 0

    def exact(t, n):
        return t['grid_frame'] + n * 60 * FR / t['bpm']

    def beat(t, n):
        # rounded down to a whole frame, as deck_nearest_beat() does
        return t['grid_frame'] + int(n * 60 * FR * 65536 // round(t['bpm'] * 65536))

    def near(t, p):
        return round((p - t['grid_frame']) * t['bpm'] / 60 / FR)

    renv = v.envelope(L, R, rate)
    k = (60 * FR - a0) * v.ENV // FR
    envA = v.envelope(AL, AR, FR)[k:k + 300]
    _, e0 = max((v.corr(renv[j:j + 300], envA), j) for j in range(1000, 2400))
    # The loudness of one bar looks like the next: settle which by the samples
    s0 = int((e0 / v.ENV + 1) * rate)
    x = list(L[s0:s0 + 4096])
    c, p = max((v.corr(x[::16], v.resample(AL, a0, 61 * FR + o, ratio * 16, 256)), 61 * FR + o)
               for o in range(-2 * FR, 2 * FR, 4))
    c, p = v.align_list(x, AL, a0, p, ratio, 16)
    t0 = s0 / rate - (p / FR - 60)
    print(f'playback starts at {t0:.2f} s (match {c:.4f})\n')

    def free(s, at=None):                  # position if nothing changed since (s1, p1)
        s1, p1 = at
        return p1 + (s - s1) * ratio

    print('deck A           loop (beats)    from      to   shift   windows  worst match')
    at, loop, n = (s0, p), None, rate // 20
    for start, end, what in A_SCRIPT:
        s = int((t0 + start + SETTLE) * rate)
        now = fold(free(int((t0 + start) * rate), at), loop)     # when the button was pressed
        old = loop
        if what is None:
            options = [None]
        elif what == 'in/out':
            first = near(ta, fold(free(int((t0 + IN_AT[start]) * rate), at), None))
            last = near(ta, now)
            options = [(beat(ta, i), beat(ta, j)) for i in (first, first - 1, first + 1)
                       for j in (last, last - 1, last + 1)]
        else:
            first = [old[0]] if old else [beat(ta, near(ta, now) + i) for i in (0, -1, 1)]
            options = [(f, f + round(what * 30 * FR / ta['bpm'])) for f in first]
        best = None
        for o in options:
            # the old loop held until the press, the new one since
            guess = fold(now + (s - int((t0 + start) * rate)) * ratio, o)
            x = list(L[s:s + 4096])

            def expect(off, m, s=s, guess=guess, o=o, ch=AL):
                out = []
                for i in range(m):
                    q = fold(guess + off + i * ratio, o)
                    j = int(q)
                    f = q - j
                    j -= a0
                    j2 = j + 1 if o is None or j + 1 + a0 < o[1] else o[0] - a0
                    out.append(ch[j] * (1 - f) + ch[j2] * f)
                return out
            top = max((v.corr(x[::8], expect(off, 4096)[::8]), off) for off in range(-160, 161, 8))
            top = max((v.corr(x, expect(top[1] + d / 4, 4096)), top[1] + d / 4) for d in range(-40, 41))
            m = int((t0 + end - 0.05) * rate) - s
            refs = [expect(top[1], m, ch=ch) for ch in (AL, AR)]
            cs = []
            for w in range(0, m - n, n):
                for ch, ref in zip((L, R), refs):
                    y = ref[w:w + n]
                    if sum(q * q for q in y) / n > 2500:
                        cs.append(v.corr(list(ch[s + w:s + w + n]), y))
            hurt = sum(c < 0.99 for c in cs)
            if best is None or hurt < best[0]:
                best = (hurt, min(cs), len(cs), top[1], o, guess)
            if hurt == 0:
                break
        hurt, worst, total, off, loop, guess = best
        ok = hurt == 0 and abs(off) < FR / 1000
        bad += not ok
        beats = '-' if loop is None else f'{(loop[1] - loop[0]) * ta["bpm"] / 60 / FR:.2f}'
        a, b = (loop[0], loop[1]) if loop else (guess, guess)
        print(f'{start:3}-{end:2} s {beats:>19}  {a / FR:7.3f} {b / FR:7.3f} {1000 * off / FR:+6.2f}ms '
              f'{total - hurt:4} of {total:3}  {worst:.4f}' + ('' if ok else '   <--'))
        at = (s, guess + off)

    rb = ratio * ta['bpm'] / tb['bpm']      # B's speed, following A
    print('\ndeck B, synced    loop    worst fit to one loop   off beat: mean   worst   worst match')
    for start, end, half in B_SCRIPT:
        if start == 140:
            b0, BL, BR = later
        errs, cs, spots, table = [], [], 0, []
        t = start + (1.2 if start in (36, 140) else 0.6)
        while t < end - 0.15:
            s = int((t0 + t) * rate)
            t += 0.31
            ph = (free(s, at) - ta['grid_frame']) * ta['bpm'] / 60 / FR     # A's beats now
            # short windows in the short loop, or most would have a join in them
            step = 4 if half == 1 else 16
            x = list(L[s:s + 256 * step])
            lo = near(tb, cue['start_frame'] if start == 140 else 60 * FR) - 1
            cand = []
            for i in range(lo, lo + 60):
                for h in ((0, 0.5) if half == 1 else (0,)):
                    g = exact(tb, i + ph % 1 + h)
                    if g - b0 < 3000 or g - b0 + 8000 > len(BL):
                        continue
                    cand += [(v.corr(x[::step], v.resample(BL, b0, g + o, rb * step, 256)), g + o, g)
                             for o in range(-24, 25, 4)]
            if not cand:
                continue
            _, q, g = max(cand)
            c, q2 = v.align_list(x, BL, b0, q, rb, 24)
            if half != 1:                  # how well each beat fits, for the check below
                fit = {}
                for g1 in {g1 for _, _, g1 in cand}:
                    n1 = near(tb, g1 - ph % 1 * 60 * FR / tb['bpm'])
                    fit[n1] = v.corr(x[::4], v.resample(BL, b0, g1 + q2 - g, rb * 4, 1024))
                table.append((int(ph), ph % 1, fit, (q2 - g, t - 0.31)))
            spots += 1
            if '-v' in sys.argv:
                print(f'     {t - 0.31:.2f} s: at {q2 / FR:.3f}, match {c:.4f}, {(q2 - g) / FR * 1000:+.2f} ms')
            if c < 0.97:                   # a join, or a change of speed, inside this window
                continue
            cs.append(c)
            errs.append((q2 - g) / FR * 1000)
        if not errs:
            print(f'{start:3}-{end:2} s   nothing matched   <--')
            bad += 1
            continue
        mean, worst = sum(errs) / len(errs), max(errs, key=abs)
        ok = abs(worst) < 3 and len(errs) >= 0.6 * spots
        # One loop must explain every window, in order: B is on beat
        # first + (A's beat + k) mod length. Windows with the join in are left out.
        story = '-'
        if half is None or half > 1:
            size, best = half // 2 if half else 1000, (-2, 0, 0)
            for first in (range(lo - 1, lo + 60) if half else [0]):
                for k in range(size):
                    worst_fit = 1
                    for a, frac, fit, _ in table:
                        m1 = (a + k) % size
                        if half and m1 == size - 1 and frac > 0.75:
                            continue
                        worst_fit = min(worst_fit, fit.get(first + m1, -1))
                        if worst_fit <= best[0]:
                            break
                    if worst_fit > best[0]:
                        best = (worst_fit, first, k)
            # Now closely, at the beat the loop says: every 21 ms piece on its own,
            # since B's speed changes as it follows A.
            worst_fit, lowest = 1, 0
            for a, frac, _, (o, t1) in table:
                m1 = (a + best[2]) % size
                if half and m1 == size - 1 and frac > 0.75:
                    continue
                s1, g1 = int((t0 + t1) * rate), exact(tb, best[1] + m1 + frac) + o
                for w in range(0, 4096, 1024):
                    piece = list(L[s1 + w:s1 + w + 1024])
                    f1 = max(v.corr(piece, v.resample(BL, b0, g1 + w * rb + d / 2, rb, 1024)) for d in range(-8, 9))
                    if f1 < worst_fit:
                        worst_fit, lowest = f1, t1
            best = (worst_fit,) + best[1:]
            if '-v' in sys.argv:
                print(f'     lowest at {lowest:.2f} s')
            story = f'{best[0]:.4f} from {exact(tb, best[1]) / FR:.2f} s' if half else f'{best[0]:.4f}'
            ok = ok and best[0] > 0.98
        bad += not ok
        print(f'{start:3}-{end:2} s {"-" if half is None else half / 2:>12} {story:>22} {mean:+10.2f} ms {worst:+6.2f} ms'
              f'   {min(cs):.4f} ({len(errs)} of {spots})' + ('' if ok else '   <--'))
    print('\nPASS' if not bad else f'\n{bad} problem(s)')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
