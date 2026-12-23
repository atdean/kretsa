"""Preview the Kretsa UI without building for the Saturn: 704x480, real library.

    python tools/mockup/render_mockup.py [--library library] [--out build/mockup] [--check]

Writes (to --out):
    kretsa.png          the frame, one pixel per Saturn pixel
    kretsa-2x.png       same, doubled for viewing
  and with --check, diagnostics for interlaced CRTs (not design proposals):
    kretsa-flicker.png  1-line features that flicker (red strong, yellow mild)
    kretsa-crt.png      "CRT mode": vertical flicker filter around those

The panels come from build_ui.py; this file fills in the live parts the way
src/ui.c does, with made-up fader and knob positions.
"""
import argparse
import json
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import build_ui as b  # noqa: E402
import skin as sk  # noqa: E402
from build_ui import cv  # noqa: E402
from fonts import BOLD, SMALL, UI  # noqa: E402
from pixel import median_cut, nearest, resample, save_rgb_png  # noqa: E402

KEYS = ['C', 'Db', 'D', 'Eb', 'E', 'F', 'F#', 'G', 'Ab', 'A', 'Bb', 'B',
        'Cm', 'C#m', 'Dm', 'Ebm', 'Em', 'Fm', 'F#m', 'Gm', 'G#m', 'Am', 'Bbm', 'Bm']


pictures = []


def load_library(lib):
    tracks = json.loads((lib / 'tracks.json').read_text('utf-8'))
    for t in tracks:
        wf = (lib / 'TRACKS' / f'{t["base"]}.WFM').read_bytes()
        _m, _v, _fpc, ncol, nov, _ = struct.unpack_from('>4sHHIHH', wf, 0)
        t['overview'] = [(wf[16 + 2 * i], wf[17 + 2 * i]) for i in range(nov)]
        base = 16 + 2 * nov
        t['columns'] = [(wf[base + 2 * i], wf[base + 1 + 2 * i]) for i in range(ncol)]
        cvr = lib / 'TRACKS' / f'{t["base"]}.CVR'
        t['cover'] = None
        if cvr.exists():
            raw = cvr.read_bytes()
            v = [(raw[i] << 8) | raw[i + 1] for i in range(0, len(raw), 2)]
            t['cover'] = [tuple(((c >> s) & 31) << 3 | ((c >> s) & 31) >> 2 for s in (0, 5, 10)) for c in v]
    return tracks


def picture(px, w, h, ncolors):
    cols = median_cut(px, ncolors)
    return w, h, [cols[nearest(p, cols)] for p in px]


# ------------------------------------------------------------------ parts
def bands(lv, lo, half):
    """Heights of a column's three nested bands: everything, middle, high.
    The more of it is above the bass, the taller the bright core."""
    h = (lv * half + 127) // 255
    hi = max(0, lv * 11 // 10 - lo)
    return h, min(h, (h * 5 >> 3) if hi * 6 > lv else h * 3 >> 3), min(h, (hi * half + 127) // 255)


def waveform(x, t, pos, loop):
    ww, wh, half = b.WAVE_W, b.WAVE_H, b.WAVE_H // 2
    c0 = pos // 441 - ww // 2
    beat = 6000 / t['bpm']
    grid = t['grid_frame'] / 441
    y = b.WAVE_Y
    keep = [(i, j) for j in range(wh) for i in range(ww) if cv.px[(y + j) * b.W + x + i] is not None]
    keep = {p: cv.px[(y + p[1]) * b.W + x + p[0]] for p in keep}
    for i in range(ww):
        c = c0 + i
        bg = 'wv_bg'
        in_loop = loop and loop[0] <= c < loop[1]
        if in_loop:
            bg = 'wv_loop'
        n = (c - grid) / beat
        if abs(n - round(n)) * beat < 0.5 and 0 <= c < len(t['columns']):
            bg = 'wv_bar' if round(n) % 4 == 0 else 'wv_grid'
        cv.rect(x + i, y, 1, wh, bg)
        if 0 <= c < len(t['columns']):
            lv, lo = t['columns'][c]
            h, m, k = bands(lv, lo, half - 3)
            cv.rect(x + i, y + half - h - 1, 1, 2 * h + 2, 'wv_edge')
            cv.rect(x + i, y + half - h, 1, 2 * h, 'wv_low')
            cv.rect(x + i, y + half - m, 1, 2 * m, 'wv_mid')
            cv.rect(x + i, y + half - k, 1, 2 * k, 'wv_high')
        if in_loop:
            cv.rect(x + i, y, 1, 2, 'gn'); cv.rect(x + i, y + wh - 2, 1, 2, 'gn')
    for c in t['cues']:
        if c['hotcue'] < 0:
            continue
        cx = c['start_frame'] // 441 - c0
        col = 'gn' if c['type'] == 5 else 'g28' if c['type'] == 4 else 'cy7'
        for e in ([cx, cx + c['length_frames'] // 441] if c['type'] == 5 else [cx]):
            if 0 <= e < ww:
                cv.rect(x + e, y, 1, wh, col)
        for i in range(9):
            if 0 <= cx + i < ww:
                cv.rect(x + cx + i, y, 1, 10 if i < 8 else 9, col)
        if 0 <= cx < ww - 9:
            sk.small(cv, x + cx, y + 2, str(c['hotcue'] + 1), 'g1', center=9)
    for (i, j), p in keep.items():
        cv.set(x + i, y + j, p)


def overview(x, t, pos, loop):
    y, w, h = b.OVER_Y, b.WAVE_W, b.OVER_H
    px = pos * w // t['frames']
    for i in range(w):
        lv, lo = t['overview'][i * len(t['overview']) // w]
        a, _, k = bands(lv, lo, h // 2 - 1)
        a = max(1, a)
        cv.rect(x + i, y + h // 2 - a, 1, 2 * a, 'ov_low' if i < px else 'wv_low')
        cv.rect(x + i, y + h // 2 - k, 1, 2 * k, 'ov_high' if i < px else 'wv_high')
    for c in t['cues']:
        cx = c['start_frame'] * w // t['frames']
        if c['type'] == 5:
            cv.rect(x + cx, y, max(2, c['length_frames'] * w // t['frames']), 2, 'gn')
        elif c['hotcue'] >= 0:
            cv.rect(x + cx, y, 1, h, 'g28' if c['type'] == 4 else 'cy7')
    cv.rect(x + px, y, 1, h, 'red')
    cv.rect(x + px - 1, y, 3, 1, 'red'); cv.rect(x + px - 1, y + h - 1, 3, 1, 'red')


def deck(n, t, pos_s, pitch, playing, synced, master, focus, cover, loop_slot=None, phase=0):
    x = (b.DECK_AX, b.DECK_BX)[n]
    pictures.append((x, b.COVER_Y, cover))
    tx = x + b.TEXT_DX
    sk.text(cv, tx, b.TITLE_Y, t['title'], 'g31', BOLD, max_w=b.TEXT_W)
    sk.text(cv, tx, b.ARTIST_Y, t['artist'], 'g25', max_w=b.TEXT_W)
    sk.small(cv, tx, b.LABEL_Y, t['label'] or t['album'], 'g17', max_w=b.TEXT_W)
    sk.small(cv, tx, b.GENRE_Y, f'{t["year"]} · {t["genre"]}', 'g14', max_w=b.TEXT_W)
    speed = 1 + pitch / 100
    left = (t['frames'] / 44100 - pos_s) / speed
    rx = x + b.READ_DX
    sk.number(cv, rx, b.TIME_Y, f'-{int(left // 60):02d}:{int(left % 60):02d}', 'g28')
    s = f'{t["bpm"] * speed:6.2f}'
    sk.number(cv, rx, b.BPM_Y, s, 'g28')
    sk.text(cv, rx, b.KEY_Y, KEYS[t['key_index']], 'cy7')
    sk.small(cv, rx + b.READ_W - 1, b.KEY_Y + 2, f'{pitch:+.2f}%' if pitch else '0.00%', 'g17', right=True)
    if focus:
        b.badge(cv, x + b.BADGE_DX, b.BADGE_Y, 'AB'[n], True)
    sk.button(cv, x, b.SYNC_Y, b.SYNC_W, b.SYNC_H, 'SYNC', 'cyan' if synced else 'off')
    sk.button(cv, x + b.MST_DX, b.SYNC_Y, b.MST_W, b.SYNC_H, 'MASTER', 'cyan' if master else 'off')
    b.phase_meter(x, None if master else phase)

    loop = None
    if loop_slot is not None:
        c = next(c for c in t['cues'] if c['hotcue'] == loop_slot)
        loop = (c['start_frame'] // 441, (c['start_frame'] + c['length_frames']) // 441)
    pos = int(pos_s * 44100)
    waveform(x, t, pos, loop)
    overview(x, t, pos, loop)

    cv.rect(x + b.TEMPO_DX, b.TEMPO_Y, b.TEMPO_W, b.TEMPO_H, sk.DECK)
    b.tempo_fader(x, pitch)
    b.play(cv, x, b.PLAY_Y, playing)
    beats = round((loop[1] - loop[0]) / (6000 / t['bpm'])) if loop else None
    for s, dx, w in b.loop_buttons():
        on = loop and (s in ('IN', 'OUT') or s == str(beats))
        sk.button(cv, x + dx, b.PLAY_Y, w, b.PLAY_H, s, 'green' if on else 'off')
    slots = {c['hotcue']: c for c in t['cues']}
    for i in range(8):
        c = slots.get(i)
        st = 'empty' if c is None else 'green' if c['type'] == 5 else 'off' if c['type'] == 4 else 'cyan'
        sk.button(cv, x + i * b.HOT_STEP, b.HOT_Y, b.HOT_W, b.HOT_H, str(i + 1), st, left=True)


def mixer(vals, kills, vol, xf):
    for d in (0, 1):
        col = (b.KNOB_XS[0], b.KNOB_XS[1]) if d == 0 else (b.KNOB_XS[3], b.KNOB_XS[2])
        gain, hi, mid, low, flt = vals[d]
        ky = [b.KNOB_Y + i * b.KNOB_STEP for i in range(3)]
        sk.knob(cv, col[0], ky[0], gain)
        sk.knob(cv, col[0], ky[1], flt, arc='or')
        for i, v in enumerate((hi, mid, low)):
            sk.knob(cv, col[1], ky[i], v)
            if kills[d] == i:
                sk.light(cv, col[1] + 18, ky[i] + 25, 'cy7')
        lit = (24, 21)[d]
        for i in range(lit):
            c = 'red' if i > 29 else 'or7' if i > 23 else 'cy7'
            cv.rect(b.VU_XS[d], b.VU_Y + (b.VU_SEGS - 1 - i) * 3, 4, 2, c)
        cv.rect(col[1], b.VOL_Y, b.VOL_W, b.VOL_H, sk.PANEL)
        b.volume_fader(d, vol[d])
    cv.rect(b.XFADE_X, b.XFADE_Y, b.XFADE_W, b.XFADE_H, sk.PANEL)
    b.crossfader(xf)


def fx(n, name, labels, vals, on):
    x = (b.DECK_AX, b.DECK_BX)[n]
    sk.text(cv, x + b.FX_NAME_DX + 12, b.FX_NAME_Y + 3, name, 'g31' if on else 'g20', BOLD, center=b.FX_NAME_W - 24)
    sk.button(cv, x + b.FX_NAME_DX, b.FX_ON_Y, b.FX_NAME_W, b.FX_ON_H, 'ON' if on else 'OFF', 'orange' if on else 'off', on=sk.PANEL)
    for i, (s, v) in enumerate(zip(labels, vals)):
        kx = x + b.FX_KNOB_DX + i * b.FX_KNOB_STEP
        sk.knob(cv, kx, b.FX_KNOB_Y, v, arc='or', bipolar=False)
        sk.small(cv, kx - 8, b.FX_LABEL_Y, s, center=39)


def top(bpm, master, synced, level):
    sk.light(cv, b.LED_XS[0], b.LED_Y, 'gn'); sk.light(cv, b.LED_XS[1], b.LED_Y, 'gn')
    cv.rect(b.CPU_X, b.CPU_Y, b.CPU_W, 5, 'g4'); cv.rect(b.CPU_X, b.CPU_Y, 17, 5, 'or_lo')
    for i in range(b.OUT_SEGS):
        c = 'red' if i > 17 else 'or7' if i > 14 else 'cy7'
        cv.rect(b.OUT_X + i * 4, b.OUT_Y, 3, 7, c if i < level else 'g4')
    sk.text(cv, b.CLOCK_X, b.CLOCK_Y, '21:42', 'g26')
    sk.number(cv, b.MASTER_X, b.MASTER_Y, f'{bpm:6.2f}', 'cy_hi', 9, 14, 3.5)
    b.master_buttons(master)
    sk.light(cv, b.SYNC_LIGHT_X, b.SYNC_LIGHT_Y, 'cy7' if synced else None)


def library(tracks, loaded, cursor):
    x = b.LIST_X
    col = [x + dx for _, dx in b.LIST_COLS]
    for r, t in enumerate(tracks[:8]):
        y = b.LIST_Y + r * b.ROW_H
        sel = r == cursor
        b.list_row_bg(cv, x, y, r, sel)
        tc, dim = ('g31', 'g27') if sel else ('g24', 'g17')
        if r in loaded:
            c = loaded[r]
            cv.rect(col[0], y + 2, 9, 10, 'or7' if c == 'A' else 'cy7')
            sk.small(cv, col[0], y + 4, c, 'g1', center=9)
        sk.text(cv, col[1] + 11, y + 3, str(r + 1), dim, right=True)
        if t['cover']:
            w, h = b.THUMB_W, b.THUMB_H
            pictures.append((col[2], y, picture(resample(t['cover'], 64, 64, 24, 24)[24 * 5:24 * 18], w, h, 16)))
        sk.text(cv, col[3] + 32, y + 3, f'{t["bpm"]:.2f}', tc, right=True)
        sk.text(cv, col[4], y + 3, KEYS[t['key_index']], tc)
        s = t['frames'] // 44100
        sk.text(cv, col[5] + 24, y + 3, f'{s // 60}:{s % 60:02d}', tc, right=True)
        sk.text(cv, col[6], y + 3, t['title'], tc, BOLD if sel else UI, max_w=143)
        sk.text(cv, col[7], y + 3, t['artist'], tc, max_w=107)
        sk.text(cv, col[8], y + 3, t['label'] or '', dim, max_w=92)
    cv.rect(b.SCROLL_X, b.LIST_Y, b.SCROLL_W, 112, 'g2')
    cv.rect(b.SCROLL_X, b.LIST_Y, b.SCROLL_W, 112, 'g10'); cv.frame(b.SCROLL_X, b.LIST_Y, b.SCROLL_W, 112, 'g15', 'g6')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--library', type=Path, default=Path('library'))
    ap.add_argument('--out', type=Path, default=Path('build/mockup'))
    ap.add_argument('--check', action='store_true')
    args = ap.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    tracks = load_library(args.library)
    b.static_panels()
    ta, tb = tracks[0], tracks[1]
    n = b.COVER_SIZE
    covers = [picture(resample(t['cover'], 64, 64, n, n), n, n, 128) if t['cover'] else (0, 0, []) for t in (ta, tb)]
    loop = next(c for c in tb['cues'] if c['hotcue'] == 3)
    top(tb['bpm'], 1, True, 16)
    deck(0, ta, 83.4, (tb['bpm'] / ta['bpm'] - 1) * 100, True, True, False, True, covers[0], phase=9)
    deck(1, tb, loop['start_frame'] / 44100 + 3.1, 0.0, True, False, True, False, covers[1], loop_slot=3)
    mixer([(0.55, 0.5, 0.42, 0.18, 0.5), (0.5, 0.62, 0.5, 0.5, 0.72)], (2, None), (0, 24), 16)
    fx(0, 'ECHO', ('D/W', 'TIME', 'FDBK'), (0.35, 0.6, 0.45), True)
    fx(1, 'FLANGE', ('D/W', 'RATE', 'FDBK'), (0.0, 0.3, 0.7), False)
    library(tracks, {0: 'A', 1: 'B'}, 3)
    sk.small(cv, b.STATUS_X, b.STATUS_Y, '5 tracks · 28:26 · on disc', 'g16')

    rgb = cv.saturn()
    for x, y, (w, h, px) in pictures:                   # they have palettes of their own
        for j in range(h):
            rgb[(y + j) * b.W + x:(y + j) * b.W + x + w] = px[j * w:(j + 1) * w]
    save_rgb_png(args.out / 'kretsa.png', b.W, b.H, rgb)
    save_rgb_png(args.out / 'kretsa-2x.png', b.W, b.H, rgb, 2)
    if args.check:
        ridges = cv.ridges()
        dim = [tuple(c // 3 for c in p) for p in rgb]
        for (x, y), v in ridges.items():
            dim[y * b.W + x] = (255, 40, 40) if v > 0.35 else (240, 200, 40)
        save_rgb_png(args.out / 'kretsa-flicker.png', b.W, b.H, dim, 2)
        save_rgb_png(args.out / 'kretsa-crt.png', b.W, b.H, cv.crt_filtered(), 2)
        print(f'{len(ridges)} flicker pixels, {sum(v > 0.35 for v in ridges.values())} strong')
    print(f'{sk.UI_COLORS} UI colours -> {args.out}')


if __name__ == '__main__':
    main()
