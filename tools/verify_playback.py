"""Check a Mednafen recording of the KRETSA_SELFTEST build against the track.

    mednafen ... -soundrecord rec.wav build/selftest/kretsa.cue   (~60 s)
    python tools/verify_playback.py rec.wav library/TRACKS/T000.ADP

The self-test script (src/main.c, selftest()) on the VBlank clock:
    0-10 s  play from 0:00 at 0 %      10-20 s  +6 %      20-30 s  -6 %
    30 s    pitch 0, seek to 2:00      40 s     pause     42 s     play

For every second of the recording it finds where in the track the audio comes
from (envelope match over a range of rates and offsets), then checks sample
level fidelity, channel mapping and drift in the 0 % sections.
Stdlib only.
"""
import argparse
import math
import struct
import sys
from array import array
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from satdj import adpcm  # noqa: E402

REF_RATE = 44100
ENV = 100                     # envelope frames per second


def read_wav(path):
    d = Path(path).read_bytes()
    fmt = d.find(b'fmt ')
    ch, rate = struct.unpack_from('<HI', d, fmt + 10)
    data = d.find(b'data')
    raw = d[data + 8:]
    raw = raw[:len(raw) // (2 * ch) * 2 * ch]
    a = array('h')
    a.frombytes(raw)
    if sys.byteorder == 'big':
        a.byteswap()
    return rate, a[0::2], a[1::2]


def decode_ref(adp, ranges):
    """Decode frames in the given (start_s, end_s) ranges. Returns dict frame0 -> (L, R)."""
    data = Path(adp).read_bytes()
    out = []
    for s, e in ranges:
        b0 = int(s * REF_RATE) // adpcm.FRAMES_PER_BLOCK
        b1 = int(e * REF_RATE) // adpcm.FRAMES_PER_BLOCK + 1
        L, R = array('h'), array('h')
        for b in range(b0, min(b1, len(data) // adpcm.BLOCK_BYTES)):
            l, r = adpcm.decode_block(data[b * 2048:(b + 1) * 2048], b)
            L.extend(l)
            R.extend(r)
        out.append((b0 * adpcm.FRAMES_PER_BLOCK, L, R))
    return out


def envelope(L, R, rate):
    """RMS of the mono mix in 10 ms frames."""
    n = rate // ENV
    env = []
    for i in range(0, len(L) - n + 1, n):
        s = 0
        for k in range(i, i + n, 2):            # every other sample is plenty
            m = L[k] + R[k]
            s += m * m
        env.append(math.sqrt(s / (n // 2)))
    return env


def corr(a, b):
    n = len(a)
    ma, mb = sum(a) / n, sum(b) / n
    va = sum((x - ma) ** 2 for x in a)
    vb = sum((y - mb) ** 2 for y in b)
    if va == 0 or vb == 0:
        return 0.0
    return sum((x - ma) * (y - mb) for x, y in zip(a, b)) / math.sqrt(va * vb)


def match_window(renv, i0, wlen, refenv, guess, rates, span):
    """Best (corr, ref_pos, rate) for rec envelope window [i0, i0+wlen)."""
    w = renv[i0:i0 + wlen]
    best = (-2, 0, 1.0)
    lo = max(0, int(guess) - span)
    hi = int(guess) + span
    for r in rates:
        for j in range(lo, hi):
            idx = [int(j + k * r) for k in range(wlen)]
            if idx[-1] >= len(refenv):
                break
            c = corr(w, [refenv[x] for x in idx])
            if c > best[0]:
                best = (c, j, r)
    return best


def fine_align(rec, ref, ref0, rec_start, ref_guess, ratio, n=4096, search=600):
    """Sample-level match of rec[rec_start:+n] against ref resampled by `ratio`
    (ref frames per rec sample). Returns (corr, ref position in frames)."""
    def sample_ref(pos):
        i = int(pos)
        f = pos - i
        i -= ref0
        if i < 0 or i + 1 >= len(ref):
            return 0
        return ref[i] * (1 - f) + ref[i + 1] * f

    x = rec[rec_start:rec_start + n]
    # coarse: every 8th sample, step 8 frames
    best = (-2, ref_guess)
    for off in range(-search, search + 1, 8):
        y = [sample_ref(ref_guess + off + k * ratio) for k in range(0, n, 8)]
        c = corr(x[::8], y)
        if c > best[0]:
            best = (c, ref_guess + off)
    c0 = best[1]
    for off in [o / 4 for o in range(-40, 41)]:
        y = [sample_ref(c0 + off + k * ratio) for k in range(n)]
        c = corr(x, y)
        if c > best[0]:
            best = (c, c0 + off)
    return best


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('wav')
    ap.add_argument('adp')
    args = ap.parse_args()

    rate, RL, RR = read_wav(args.wav)
    print(f'recording: {len(RL) / rate:.1f} s at {rate} Hz')

    (ref0a, AL, AR), (ref0b, BL, BR) = decode_ref(args.adp, [(0, 32), (115, 160)])
    renv = envelope(RL, RR, rate)
    envA = envelope(AL, AR, REF_RATE)
    envB = envelope(BL, BR, REF_RATE)

    # Playback start: the onset (after >= 0.5 s of silence) whose next 3 s
    # best match the track's first 3 s. Skips the BIOS boot jingle.
    onsets, quiet = [], 0
    for i, v in enumerate(renv):
        if v < 30:
            quiet += 1
        else:
            if quiet >= 50:
                onsets.append(i)
            quiet = 0
    if renv and renv[0] >= 30:
        onsets.insert(0, 0)
    scored = [(corr(renv[j:j + 300], envA[:300]), j) for i in onsets
              for j in range(max(0, i - 60), i + 30) if j + 300 <= len(renv)]
    score, e0 = max(scored)
    t0 = int(e0 / ENV * rate)
    print(f'playback starts at {t0 / rate:.2f} s (match {score:.3f}; onsets at '
          + ', '.join(f'{i / ENV:.2f}' for i in onsets[:6]) + ')')

    # expected (section, rate) by recording time since playback start
    def expect(t):
        if t < 10: return 'A', t, 1.0
        if t < 20: return 'A', 10 + (t - 10) * 1.06, 1.06
        if t < 30: return 'A', 20.6 + (t - 20) * 0.94, 0.94
        if t < 40: return 'B', 120 + (t - 30), 1.0
        if t < 42: return '-', None, None
        return 'B', 130 + (t - 42), 1.0

    # Windows that straddle a script event (or the main loop's reaction to it,
    # which can lag by one CD read) aren't judged.
    events = (10, 20, 30, 40, 42)
    print('\n rec s   expect   found     rate    env corr')
    bad = 0
    found = {}
    for sec in range(0, min(int((len(renv) - e0) / ENV) - 1, 70)):
        i0 = e0 + sec * ENV
        part, ref_t, r = expect(sec + 0.5)
        if sec in events:
            print(f'{sec:5d}    (script event)')
            continue
        if part == '-':
            s0 = int((t0 / rate + sec + 0.5) * rate)
            level = max(abs(v) for v in RL[s0:s0 + rate // 2])
            print(f'{sec:5d}    pause    peak {level}' + ('' if level < 64 else '   <-- NOT SILENT'))
            bad += level >= 64
            continue
        env, base = (envA, ref0a) if part == 'A' else (envB, ref0b)
        guess = (ref_t - 0.5 * r) * ENV - base / REF_RATE * ENV
        rates = [round(r + d / 400, 4) for d in range(-4, 5)]
        c, j, rr = match_window(renv, i0, ENV, env, guess, rates, 150)
        pos = (j + base / REF_RATE * ENV) / ENV
        found[sec] = (part, pos, rr)
        flag = ''
        if c < 0.8:
            flag = '   <-- poor match'
        elif abs(rr - r) > 0.0126:             # envelope can't resolve finer than ~1 %
            flag = '   <-- wrong rate'
        bad += bool(flag)
        print(f'{sec:5d}  {ref_t - 0.5 * r:7.2f}  {pos:7.2f}   {rr:.4f}   {c:.3f}{flag}')

    if 31 in found:
        print(f'\nseek to 2:00: audio from 2:00 starts {31 - 30 - (found[31][1] - 120):.2f} s after the '
              'script asks (includes waiting for the main loop)')
    if 39 in found and 43 in found:
        # where the silence really is, then the track position either side of it
        s_from, s_to = e0 + 39 * ENV, e0 + 44 * ENV
        quiet = [i for i in range(s_from, s_to) if renv[i] < 30]
        if quiet:
            p_start, p_end = quiet[0] / ENV, (quiet[-1] + 1) / ENV
            at_pause = found[39][1] + (p_start - e0 / ENV - 39)
            at_resume = found[43][1] - (e0 / ENV + 43 - p_end)
            gap = at_resume - at_pause
            print(f'pause: {p_end - p_start:.2f} s of silence; resumed {gap * 1000:+.0f} ms from where it '
                  'stopped (expect 0 to -93: resume restarts the segment)')
            bad += not -0.15 < gap < 0.03

    # exact playback rate in the pitched sections, from two sample-level matches
    print('\npitch (sample level):')
    quant = {1.06: 1 + 61 / 1024, 0.94: (1 + 901 / 1024) / 2}
    for a, b, r in ((11, 18, 1.06), (21, 28, 0.94)):
        if a in found and b in found:
            ratio = REF_RATE / rate * quant[r]
            m = []
            for sec in (a, b):
                rs = int((t0 / rate + sec) * rate)
                c, p = fine_align(RL, AL, ref0a, rs, found[sec][1] * REF_RATE, ratio)
                m.append((c, p))
            measured = (m[1][1] - m[0][1]) / ((b - a) * REF_RATE)
            ok = abs(measured - quant[r]) < 0.0002 and min(m)[0] > 0.98
            print(f'  {r - 1:+.0%} asked: plays at {measured:.5f}x, SCSP step nearest is '
                  f'{quant[r]:.5f}x  (corr {m[0][0]:.4f}, {m[1][0]:.4f})' + ('' if ok else '   <-- off'))
            bad += not ok

    # sample-level checks in 0 % sections: fidelity, channels, drift
    print('\nsample level (0 % sections):')
    ratio = REF_RATE / rate
    for sec in (2, 8, 33, 38, 45):
        if sec not in found:
            continue
        part, pos, _ = found[sec]
        k = 0 if part == 'A' else 1
        ref0 = ref0a if part == 'A' else ref0b
        rs = int((t0 / rate + sec) * rate)
        cl, pl = fine_align(RL, AL if k == 0 else BL, ref0, rs, pos * REF_RATE, ratio)
        cr, pr = fine_align(RR, AR if k == 0 else BR, ref0, rs, pos * REF_RATE, ratio)
        cx, _ = fine_align(RL, AR if k == 0 else BR, ref0, rs, pos * REF_RATE, ratio)
        found[sec] = (part, pl / REF_RATE, 1.0)
        print(f'  {sec:3d} s  L~L {cl:.4f}  R~R {cr:.4f}  L~R {cx:.4f}   at {pl / REF_RATE:9.4f} s'
              f'  L/R offset {pr - pl:+.2f} frames')
        bad += cl < 0.98 or cr < 0.98
    for a, b in ((2, 8), (33, 38)):
        if a in found and b in found:
            drift = (found[b][1] - found[a][1]) * REF_RATE - (b - a) * REF_RATE
            print(f'  drift {a}->{b} s: {drift:+.1f} frames over {b - a} s')
            bad += abs(drift) > 4

    print('\nPASS' if bad == 0 else f'\n{bad} problem(s)')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
