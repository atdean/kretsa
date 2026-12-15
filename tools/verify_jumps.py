"""Check a recording of the jump self-test (KRETSA_SELFTEST=7).

    python tools/verify_jumps.py rec.wav [--library library]

Deck A plays T000 from 1:00. Deck B (T001) is the one heard: it jumps between
hot cues, whose starts the cart holds, synced to A, then with sync off; then A
itself jumps; then B jumps to a place that must come from the disc. For every jump: how long until the new place
is heard, the longest silence around it, and where the beats fall compared with
A's. Sync on, they must coincide; sync off, B must stay as far from A's beat as
it was before the jump (it drifts slowly: nothing holds the tempos together).
(B's first start is from a standstill, so there the disc read is heard.)
"""
import argparse
import json
import sys
from itertools import accumulate
from math import sqrt, sumprod
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import verify_playback as v  # noqa: E402

FR, D = v.REF_RATE, 12
# (second, hot cue of B or a name, what)
JUMPS = [(4, 'start', 'sync on, B starts'), (10, 1, 'synced'), (20, 4, 'synced'), (30, 7, 'synced'),
         (40, 4, 'synced'), (50, 4, 'synced, in the cart'), (56, 7, 'synced, hurried'), (57, 4, 'synced, hurried'),
         (58, 1, 'synced, hurried'), (59, 3, 'synced, hurried'), (72, 1, 'sync off'), (82, 4, 'sync off'),
         (92, 4, 'sync off, in the cart'), (106, 4, 'A jumps, B heard'), (116, 'A', 'A heard after it'),
         (125, 'far', 'synced, from disc'), (135, 7, 'sync off'), (144, 'far', 'sync off, from disc')]


class Region:
    """Part of a track; find() says where in it a piece of the recording is."""
    def __init__(self, adp, start, end, track, ratio):
        (self.b0, self.L, _), = v.decode_ref(adp, [(start, end)])
        self.track, self.ratio = track, ratio
        acc = [0.0] + list(accumulate(float(q) for q in self.L))
        n = int((len(self.L) - 2) / (ratio * D))
        edge = [acc[int(i * ratio * D)] for i in range(n + 1)]
        self.y = [(q - p) / D for p, q in zip(edge, edge[1:])]
        self.cs = [0.0] + list(accumulate(self.y))
        self.cq = [0.0] + list(accumulate(q * q for q in self.y))

    def find(self, x):
        z = [sum(x[i:i + D]) / D for i in range(0, len(x) - D + 1, D)]
        m, mz = len(z), sum(z) / len(z)
        z = [q - mz for q in z]
        e, top = sumprod(z, z) + 1, []
        for k in range(len(self.y) - m):
            var = self.cq[k + m] - self.cq[k] - (self.cs[k + m] - self.cs[k]) ** 2 / m
            top.append((sumprod(z, self.y[k:k + m]) / sqrt(max(var, 1) * e), k))
        top.sort(reverse=True)
        return max(v.align_list(x[:1024], self.L, self.b0, self.b0 + k * self.ratio * D, self.ratio, 16)
                   for _, k in top[:6])


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('wav')
    ap.add_argument('--library', type=Path, default=Path('library'))
    args = ap.parse_args()
    ta, tb = json.loads((args.library / 'tracks.json').read_text('utf-8'))[:2]
    adp = [args.library / 'TRACKS' / f'{t["base"]}.ADP' for t in (ta, tb)]
    rate, L, _ = v.read_wav(args.wav)
    ratio = FR / rate
    rb = ratio * ta['bpm'] / tb['bpm']
    env = v.envelope(L, L, rate)

    t0 = next(i / 100 for i in range(500, len(env)) if env[i] > 200 and max(env[i - 200:i]) < 60)
    s0 = int((t0 + 1) * rate)
    c, p0 = Region(adp[0], 58, 64, ta, ratio).find(list(L[s0:s0 + 3072]))
    t0 = s0 / rate - (p0 / FR - 60)
    print(f'playback starts at {t0:.2f} s (match {c:.4f})\n')

    cues = {c['hotcue']: c['start_frame'] / FR for c in tb['cues']}
    regions = {k: Region(adp[1], s - 2, s + 14, tb, rb) for k, s in
               [('start', 60)] + [(n, cues[n]) for n in (1, 3, 4, 7)]}
    regions['far'] = Region(adp[1], 198, 214, tb, rb)
    regions['A'] = Region(adp[0], 197, 222, ta, ratio)

    def off_beat(t, key):
        """ms between the beat heard at t and where A's would be had it not jumped;
        None if this part of the track isn't what is heard. (Bass notes look alike
        for a moment, so it must also be playing on from there 0.1 s later.)"""
        r = regions[key]
        at = [int((t0 + t + d) * rate) for d in (0, 0.1)]
        (c, q), (c2, q2) = (r.find(list(L[s:s + 3072])) for s in at)
        if min(c, c2) < 0.97 or abs(q2 - q - (at[1] - at[0]) * r.ratio) > 8:
            return None
        beats = (q - r.track['grid_frame']) * r.track['bpm'] / 60 / FR
        beats -= ((p0 + (at[0] - s0) * ratio) - ta['grid_frame']) * ta['bpm'] / 60 / FR
        return ((beats + 0.5) % 1 - 0.5) * 60000 / r.track['bpm']
    print(' at   jump                     lands after   silence   ms off the beat')
    bad, before = 0, 0.0
    for i, (t, key, name) in enumerate(JUMPS):
        end = min(JUMPS[i + 1][0] if i + 1 < len(JUMPS) else t + 8, t + 8)
        run = silence = 0
        for q in env[int((t0 + t) * 100):int((t0 + min(end, t + 3)) * 100)]:
            run = run + 1 if q < 40 else 0
            silence = max(silence, run * 10)
        lands = 0.0
        if key not in ('start', 'A') and t != 106:
            while lands < end - t and off_beat(t + lands, key) is None:
                lands += 0.05
        offs, tt = [], t + lands + 0.1
        while tt < end - 0.2:
            offs.append(off_beat(tt, key))
            tt += 1.1 if end - t > 2 else 0.15
        good = [o for o in offs if o is not None]
        free = 'off' in name
        want = before if free else 0.0
        ok = (isinstance(key, str) or lands <= 0.25) and len(good) >= 0.6 * len(offs) and bool(good) and (silence <= 60 or key == 'start') and (
            abs(good[0] - want) < (2 if free else 1)) and (free or max(map(abs, good)) < 1)
        bad += not ok
        if good:
            before = good[-1]
        print(f'{t:3}   {name:24} {lands * 1000:7.0f} ms {silence:7} ms   '
              + ' '.join('?' if o is None else f'{o:+.1f}' for o in offs) + ('' if ok else '   <--'))
    print('\nPASS' if not bad else f'\n{bad} problem(s)')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
