"""Check the beatgrids against the music itself.

    python tools/check_grids.py [--library library] [--src source-tracks]

Beat sync is only as good as the grids it lines up. For each track:

  kick      where the kick's click (1.5-6 kHz) falls relative to the grid, in
            ms, in the first, middle and last part of the track. A steady
            offset shifts the whole track; one that changes means the tempo is
            off. A few ms early is normal: it finds the very start of the click.
  bar       which beat of the bar (by the grid's count) sections change on.
            Music changes on downbeats, so anything but 1 suggests the grid's
            first beat isn't one.
  downbeat  the first strong kick on a likely downbeat: a sensible first cue.
"""
import argparse
import json
import subprocess
from array import array
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

RATE = 44100
HOP = 44                                   # envelope step, ~1 ms


def envelope(path, band):
    raw = subprocess.run(['ffmpeg', '-v', 'error', '-i', str(path), '-af', band, '-ac', '1',
                          '-ar', str(RATE), '-f', 's16le', 'pipe:1'], capture_output=True, check=True).stdout
    pcm = array('h')
    pcm.frombytes(raw[:len(raw) // 2 * 2])
    return [sum(map(abs, pcm[i:i + HOP])) / HOP for i in range(0, len(pcm) - HOP, HOP)]


def analyse(job):
    path, t = job
    env = envelope(path, 'lowpass=f=160')
    click = envelope(path, 'highpass=f=1500,lowpass=f=6000')

    beat = 60 * RATE / t['bpm'] / HOP      # in envelope steps
    grid = t['grid_frame'] / HOP
    nbeats = int((len(env) - grid) / beat) - 1
    level = []                             # bass energy of every beat
    for b in range(nbeats):
        i = int(grid + b * beat)
        level.append(sum(env[i:i + int(beat)]) / beat)
    loud = sorted(level)[int(len(level) * 0.6)]

    def kick_offset(b0, b1):
        """Average the beats, from 100 ms before to 50 ms after the grid; the
        attack is the steepest rise."""
        pre, n, w = 100, 150, 2
        fold, used = [0.0] * n, 0
        for b in range(max(b0, 1), b1):
            i = int(round(grid + b * beat)) - pre
            if i < 0 or i + n > len(click) or level[b] < loud * 0.5:
                continue
            peak = max(click[i:i + n])
            if peak < 100:
                continue
            for k in range(n):
                fold[k] += click[i + k] / peak
            used += 1
        if used < 16:
            return None
        k = max(range(n - w), key=lambda q: fold[q + w] - fold[q])
        return (k + w / 2 - pre) * HOP * 1000 / RATE
    third = nbeats // 3
    parts = [kick_offset(a, b) for a, b in ((0, third), (third, 2 * third), (2 * third, nbeats))]

    # sections: compare the 8 beats before and after every beat
    votes = [0.0] * 4
    for b in range(8, nbeats - 8):
        step = abs(sum(level[b:b + 8]) - sum(level[b - 8:b])) / 8
        around = [abs(sum(level[q:q + 8]) - sum(level[q - 8:q])) / 8
                  for q in range(max(8, b - 3), min(nbeats - 8, b + 4))]
        if step == max(around) and step > loud * 0.3:
            votes[b % 4] += step
    bar = max(range(4), key=lambda q: votes[q]) if sum(votes) else 0
    share = votes[bar] / sum(votes) if sum(votes) else 0
    first = next((b for b in range(nbeats) if b % 4 == bar and level[b] > loud * 0.7), 0)
    return parts, bar, share, first, (grid + first * beat) * HOP / RATE


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--library', type=Path, default=Path('library'))
    ap.add_argument('--src', type=Path, default=Path('source-tracks'))
    args = ap.parse_args()
    tracks = json.loads((args.library / 'tracks.json').read_text('utf-8'))
    with ProcessPoolExecutor() as pool:
        results = list(pool.map(analyse, [(args.src / t['source'], t) for t in tracks]))
    print('track            BPM      grid at   kick vs grid (first / middle / last third)   bar      first strong downbeat')
    for t, (parts, bar, share, first, at) in zip(tracks, results):
        off = ' / '.join('   -   ' if p is None else f'{p:+5.1f} ms' for p in parts)
        print(f'{t["title"][:15]:15}  {t["bpm"]:6.2f}  {t["grid_frame"] / RATE:6.3f} s   {off}'
              f'   beat {bar + 1} ({share:.0%})   {at:7.3f} s (beat {first})')


if __name__ == '__main__':
    main()
