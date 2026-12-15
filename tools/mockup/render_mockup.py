"""Render the Kretsa UI mockup at native Saturn resolution: 704x480 interlaced.

    python tools/mockup/render_mockup.py [--library library] [--out build/mockup]

Writes (to --out):
    kretsa-704x480.png       the frame, one pixel per Saturn pixel (8 bpp, one palette)
    kretsa-704x480-2x.png    same, doubled for viewing
    kretsa-field-even.png    the two interlace fields, line-doubled, as a CRT shows
    kretsa-field-odd.png     them one after the other (60 fields/s)
    kretsa-flicker.png       1-line features that flicker on a CRT (red strong, yellow mild)
    kretsa-crt.png           "CRT mode": vertical flicker filter around those features

Pixels in 704-wide NTSC mode are about 0.86:1 (slightly narrower than tall), so
the 2x view is ~14% wider than a TV shows it. The outer 18 columns on each side
sit in a CRT's overscan; they hold only rack ears.

Design rules for 480i: every horizontal edge, bevel and stroke that isn't text
is 2 lines tall, so it is present in both fields. The CAPS/TEXT fonts keep
crisp 1-px strokes; they are what the flicker map flags, and what CRT mode
softens. Uses the real converted library (covers, waveforms, grids, cues).
"""
import argparse
import json
import math
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fonts  # noqa: E402
from fonts import BIG, CAPS, TEXT  # noqa: E402
from pixel import (Canvas, Palette, median_cut, nearest, resample,  # noqa: E402
                   save_rgb_png)

W, H = 704, 480
EAR = 18                       # overscan rack ears, each side
PAR = 0.86                     # pixel aspect (width / height) in 704 mode
KEYS = ['C', 'Db', 'D', 'Eb', 'E', 'F', 'F#', 'G', 'Ab', 'A', 'Bb', 'B',
        'Cm', 'C#m', 'Dm', 'Ebm', 'Em', 'Fm', 'F#m', 'Gm', 'G#m', 'Am', 'Bbm', 'Bm']

# ------------------------------------------------------------------ palette
pal = Palette()
for name, hx in [
    ('black', '#000000'),
    ('void', '#101215'),
    ('ch0', '#1b1d21'), ('ch1', '#25282d'), ('ch2', '#2f3238'),
    ('ch3', '#3b3f46'), ('ch4', '#555b64'), ('ch5', '#767d88'),
    ('shadow', '#0b0c0e'),
    ('tdim', '#7d8590'), ('text', '#c3c9d1'), ('tbright', '#eef2f6'),
    ('hdr', '#2d4d75'), ('hdr_hi', '#4a73a3'), ('hdr_lo', '#1a2f4a'),
    ('or', '#ff8c1a'), ('or_mid', '#c2621a'), ('or_off', '#43260f'),
    ('lcd_bg', '#120605'), ('lcd_on', '#ff3a26'), ('lcd_off', '#2a0c08'),
    ('grn', '#46d83a'), ('grn_dim', '#1a3f17'),
    ('yel', '#f2cf3a'), ('red', '#ff2e2e'),
    ('blue', '#3d8eff'), ('blue_dim', '#16305a'),
    ('knob', '#2a2d33'), ('knob_hi', '#4f555e'), ('knob_lo', '#17191c'),
    ('white', '#f4f4f4'),
    ('sel', '#2c4a70'), ('stripe', '#1e2125'),
    ('wbg', '#0c1017'), ('grid', '#232c3a'), ('grid_bar', '#3e4c63'),
    ('loopbg', '#11291a'), ('loop', '#38d266'),
    ('w_deep', '#1c4aa6'), ('w_mid', '#3a7fe6'), ('w_bright', '#8fd0ff'), ('w_core', '#0f2b66'),
    ('o_play', '#243f6b'), ('o_play_hi', '#3c5c8c'),
    ('screw', '#6d737c'), ('screw_lo', '#2b2e33'),
    ('ear', '#34373d'), ('ear_hi', '#5d636c'),
]:
    pal.add(name, hx)
UI_COLORS = len(pal.colors)
PHOTO_MASKS = []               # cover-art rects, excluded from flicker analysis


# ------------------------------------------------------------------ data
def load_library(lib):
    tracks = json.loads((lib / 'tracks.json').read_text('utf-8'))
    for t in tracks:
        wf = (lib / 'TRACKS' / f'{t["base"]}.WFM').read_bytes()
        _m, _v, _fpc, ncol, nov, _ = struct.unpack_from('>4sHHIHH', wf, 0)
        t['overview'] = [(wf[16 + 2 * i], wf[17 + 2 * i]) for i in range(nov)]
        base = 16 + 2 * nov
        t['columns'] = memoryview(wf)[base:base + 2 * ncol]
        cvr = lib / 'TRACKS' / f'{t["base"]}.CVR'
        t['cover'] = None
        if cvr.exists():
            raw = cvr.read_bytes()
            px = []
            for i in range(0, len(raw), 2):
                v = (raw[i] << 8) | raw[i + 1]
                r, g, b = v & 31, (v >> 5) & 31, (v >> 10) & 31
                px.append(((r << 3) | (r >> 2), (g << 3) | (g >> 2), (b << 3) | (b >> 2)))
            t['cover'] = px
    return tracks


def cover_sprite(t, w, h, ncolors):
    """Cover resampled to w x h in its own palette slice (sprite + palette bank)."""
    if not t['cover']:
        return None
    img = resample(t['cover'], 64, 64, w, h)
    cols = median_cut(img, ncolors)
    base = len(pal.colors)
    for c in cols:
        pal.add_rgb(tuple(((v >> 3) << 3) | (v >> 5) for v in c))
    return [base + nearest(p, cols) for p in img]


# ------------------------------------------------------------------ widgets
cv = Canvas(W, H, pal, bg=pal['void'])


def label(x, y, s, col='tdim', center_w=None, right=False):
    """5x7 capitals."""
    s = s.upper()
    if center_w is not None:
        x += (center_w - fonts.width(CAPS, s)) // 2
    elif right:
        x -= fonts.width(CAPS, s)
    return fonts.draw(cv, CAPS, x, y, s, col)


def text(x, y, s, col='text', max_w=None):
    if max_w is not None:
        s = fonts.fit(TEXT, s, max_w)
    return fonts.draw(cv, TEXT, x, y, s, col)


def big(x, y, s, col='tbright', max_w=None, spacing=0):
    if max_w is not None:
        s = fonts.fit(BIG, s, max_w)
    if not spacing:
        return fonts.draw(cv, BIG, x, y, s, col, space=4)
    for ch in s:
        x = fonts.draw(cv, BIG, x, y, ch, col, space=4) + spacing
    return x


def screw(cx, cy):
    """Round (on screen) screw head with a slot."""
    cv.ellipse_fill(cx, cy, 3.5, 3.5 / PAR, 'screw_lo')
    cv.ellipse_fill(cx, cy, 2.6, 2.6 / PAR, 'screw')
    cv.rect(int(cx) - 2, int(cy) - 1, 5, 2, 'screw_lo')


def plate(x, y, w, h, fill='ch2'):
    cv.bevel(x, y, w, h, fill, 'ch4', 'shadow')


def tab(x, y, w, s, h=12):
    """Virus-style section header tab."""
    cv.rect(x, y, w, h, 'hdr')
    cv.rect(x, y, w, 2, 'hdr_hi')
    cv.rect(x, y + h - 2, w, 2, 'hdr_lo')
    label(x + 4, y + (h - 7) // 2, s, 'tbright')


BUTTON_STYLE = {
    'off': ('ch3', 'ch4', 'shadow', 'tdim'),
    'on': ('or', 'white', 'or_mid', 'shadow'),
    'green': ('grn', 'white', 'grn_dim', 'shadow'),
    'blue': ('blue', 'white', 'hdr_lo', 'shadow'),
    'dark': ('ch1', 'ch3', 'shadow', 'tdim'),
}


def button(x, y, w, h, s, state='off'):
    fill, hi, lo, tc = BUTTON_STYLE[state]
    cv.bevel(x, y, w, h, fill, hi, lo)
    label(x, y + (h - 7) // 2, s, tc, center_w=w + 1)


def led(x, y, on, col='or'):
    off = {'or': 'or_off', 'grn': 'grn_dim', 'blue': 'blue_dim', 'lcd_on': 'lcd_off'}[col]
    cv.rect(x, y, 4, 4, col if on else off)


def lcd(x, y, w, h):
    cv.rect(x, y, w, h, 'lcd_bg')
    cv.rect(x, y, w, 2, 'shadow'); cv.vline(x, y, h, 'shadow')
    cv.rect(x, y + h, w + 1, 2, 'ch4'); cv.vline(x + w, y, h + 2, 'ch4')


def knob(cx, cy, value, r=8.0, arc='or', bipolar=False):
    """Virus-style knob, round on screen: dark cap, white pointer, lit value arc.
    value 0..1 sweeps 270 degrees from lower-left to lower-right."""
    rx, ry = r, r / PAR
    a0, a1 = math.radians(225), math.radians(-45)
    av = a0 + (a1 - a0) * value
    centre = a0 + (a1 - a0) * 0.5
    for y in range(int(cy - ry - 3), int(cy + ry + 3) + 1):
        for x in range(int(cx - rx - 3), int(cx + rx + 3) + 1):
            u, v = (x + 0.5 - cx) / rx, (y + 0.5 - cy) / ry
            rr = math.hypot(u, v)
            ang = math.atan2(-v, u)
            if rr <= 0.74:
                col = 'knob'
                if v < -0.3 and rr > 0.4:
                    col = 'knob_hi'
                if v > 0.42:
                    col = 'knob_lo'
                cv.set(x, y, col)
            elif rr <= 0.9:
                cv.set(x, y, 'shadow')
            elif 1.02 <= rr <= 1.3:
                t = (a0 - ang) % (2 * math.pi)
                if t > (a0 - a1):
                    continue
                tv = a0 - av
                if bipolar:
                    tc = a0 - centre
                    lit = min(tv, tc) <= t <= max(tv, tc)
                else:
                    lit = t <= tv
                cv.set(x, y, arc if lit else 'ch1')
    for i in range(1, 12):                     # pointer, 2 lines tall
        f = i / 12 * 0.72
        px = cx - 0.5 + math.cos(av) * rx * f
        py = cy - 0.5 - math.sin(av) * ry * f
        cv.set(round(px), round(py), 'white')
        cv.set(round(px), round(py) + 1, 'white')


def vfader(x, y, h, value, w=13):
    """Vertical fader: slot, ticks, bevelled cap. value 0..1 (1 = top)."""
    mid = x + w // 2
    for ty in range(y + 3, y + h - 3, 8):
        cv.rect(x, ty, 2, 2, 'ch4'); cv.rect(x + w - 2, ty, 2, 2, 'ch4')
    cv.rect(mid - 1, y, 3, h, 'shadow')
    cy = y + round((1 - value) * (h - 10))
    cv.bevel(x + 1, cy, w - 2, 10, 'ch5', 'white', 'ch3')
    cv.rect(x + 2, cy + 4, w - 4, 2, 'shadow')


def hfader(x, y, w, value):
    cv.rect(x, y + 5, w, 2, 'shadow')
    for tx in range(x, x + w + 1, w // 8):
        cv.rect(tx, y, 1, 2, 'ch4'); cv.rect(tx, y + 10, 1, 2, 'ch4')
    cx = x + round(value * (w - 10))
    cv.bevel(cx, y, 10, 12, 'ch5', 'white', 'ch3')
    cv.vline(cx + 4, y + 2, 8, 'shadow'); cv.vline(cx + 5, y + 2, 8, 'shadow')


def vu(x, y, h, level, w=4):
    """Segmented meter: 2 lit lines + 2 dark per segment (both fields)."""
    n = h // 4
    lit = round(level * n)
    for i in range(n):
        sy = y + h - 4 - 4 * i
        frac = i / n
        col = 'red' if frac > 0.85 else 'yel' if frac > 0.65 else 'grn'
        cv.rect(x, sy + 1, w, 2, col if i < lit else 'ch0')


def play_icon(x, y, col, h=12):
    for i in range(h):
        cv.hline(x, y + i, min(i, h - 1 - i) * 7 // (h // 2) + 1, col)


def seg(x, y, s, w=8, h=15):
    return fonts.draw_seg2(cv, x, y, s, 'lcd_on', 'lcd_off', w=w, h=h)


# ------------------------------------------------------------------ rack
def rack_ears():
    for x0 in (0, W - EAR):
        cv.rect(x0, 0, EAR, H, 'ear')
        cv.vline(x0, 0, H, 'ear_hi' if x0 == 0 else 'shadow')
        cv.vline(x0 + EAR - 1, 0, H, 'shadow' if x0 == 0 else 'ear_hi')
        for y in (22, 156, 300, 446):
            cx = x0 + EAR // 2
            cv.ellipse_fill(cx, y, 4.5, 8, 'shadow')       # slotted mounting hole
            cv.ellipse_fill(cx, y + 1, 3.5, 7, 'void')
            screw(cx, y + 1)


# ------------------------------------------------------------------ top bar
def top_bar(master_bpm):
    x0, x1, y0 = EAR, W - EAR, 4
    cv.rect(x0, y0, x1 - x0, 28, 'ch1')
    cv.rect(x0, y0, x1 - x0, 2, 'ch3')
    cv.rect(x0, y0 + 26, x1 - x0, 2, 'shadow')
    # emblem: a record with an orbit ring passing behind it
    cx, cy = x0 + 22, y0 + 14
    rx_ring = 19

    def ring(front):
        for a in range(0, 360):
            r = math.radians(a)
            x = cx + math.cos(r) * rx_ring
            y = cy + math.sin(r) * 4.2 - math.cos(r) * 2.2
            if (math.sin(r) >= 0) == front:
                cv.rect(round(x), round(y), 1, 2, 'or')
    ring(False)
    cv.ellipse_fill(cx, cy, 9, 9 / PAR, 'ch0')
    cv.ellipse_fill(cx, cy, 7.5, 7.5 / PAR, 'ch3')
    for rr in (5.8, 4.2):                                  # grooves
        for a in range(200, 340, 6):
            r = math.radians(a)
            cv.set(round(cx + math.cos(r) * rr), round(cy + math.sin(r) * rr / PAR), 'ch4')
    cv.ellipse_fill(cx, cy, 2.6, 2.6 / PAR, 'or')
    ring(True)
    x = big(x0 + 50, y0 + 8, 'KRETSA', 'tbright', spacing=3)
    cv.rect(x - 1, y0 + 18, 2, 2, 'or')

    # master tempo + clock
    x = label(x0 + 152, y0 + 11, 'MASTER', 'tdim') + 6
    lcd(x, y0 + 5, 66, 19)
    seg(x + 4, y0 + 7, f'{master_bpm:6.2f}')
    x += 74
    lcd(x, y0 + 5, 52, 19)
    seg(x + 4, y0 + 7, '21:42')

    # status LEDs
    x += 64
    for s, on, col in [('CART 4M', True, 'grn'), ('SD', True, 'grn'), ('CD', False, 'grn'),
                       ('REC', False, 'lcd_on')]:
        led(x, y0 + 12, on, col)
        x = label(x + 7, y0 + 11, s, 'text' if on else 'tdim') + 10
    # CPU load + output meter
    x = 512
    for name, load in (('M', 0.41), ('S', 0.63)):
        label(x, y0 + 11, name, 'tdim')
        cv.rect(x + 8, y0 + 10, 34, 10, 'ch0')
        cv.rect(x + 8, y0 + 12, round(34 * load), 6, 'or_mid')
        x += 48
    label(x, y0 + 11, 'OUT', 'tdim')
    for i, lv in enumerate((0.72, 0.69)):
        for s_ in range(12):
            col = 'red' if s_ > 9 else 'yel' if s_ > 7 else 'grn'
            cv.rect(x + 21 + s_ * 4, y0 + 8 + i * 6, 3, 4, col if s_ < lv * 12 else 'ch0')


# ------------------------------------------------------------------ deck
DECK_W, DECK_Y, DECK_H = 261, 36, 244


def deck(x, letter, t, pos_s, pitch_pct, playing, synced, master, cover_px, loop_slot=None):
    y0, w = DECK_Y, DECK_W
    accent = 'or' if letter == 'A' else 'blue'
    plate(x, y0, w, DECK_H)

    # header: cover (square on screen), title, artist, label
    cv.frame(x + 4, y0 + 3, 66, 60, 'shadow')
    if cover_px:
        cv.blit(x + 5, y0 + 5, 64, 56, cover_px)
        PHOTO_MASKS.append((x + 5, y0 + 5, 64, 56))
    else:
        cv.rect(x + 5, y0 + 5, 64, 56, 'ch0')
        label(x + 5, y0 + 30, 'NO ART', 'tdim', center_w=64)
    tx = x + 76
    big(tx, y0 + 6, t['title'], 'tbright', max_w=80)
    text(tx, y0 + 25, t['artist'], 'text', max_w=80)
    label(tx, y0 + 38, fonts.fit(CAPS, (t['label'] or t['album']).upper(), 80), 'tdim')
    label(tx, y0 + 50, f'{t["year"]} · {t["genre"]}', 'ch5')

    # LCD: remaining time, BPM, key + pitch
    lx = x + 160
    lcd(lx, y0 + 3, 76, 58)
    speed = 1 + pitch_pct / 100
    remain = (t['frames'] / t['sample_rate'] - pos_s) / speed
    seg(lx + 4, y0 + 7, f'-{int(remain // 60):02d}:{int(remain % 60):02d}', w=7)
    label(lx + 73, y0 + 11, 'REM', 'lcd_off', right=True)
    seg(lx + 4, y0 + 26, f'{t["bpm"] * speed:6.2f}'[:6], w=7)
    label(lx + 73, y0 + 30, 'BPM', 'lcd_off', right=True)
    key = KEYS[t['key_index']] if 0 <= t['key_index'] < 24 else '--'
    fonts.draw(cv, TEXT, lx + 4, y0 + 46, key, 'lcd_on')
    p = f'{pitch_pct:+.1f}%' if abs(pitch_pct) >= 0.05 else '0.0%'
    label(lx + 73, y0 + 47, p, 'lcd_on' if pitch_pct else 'lcd_off', right=True)

    # deck letter badge
    cv.bevel(x + 240, y0 + 3, 17, 20, accent, 'white', 'shadow')
    big(x + 246, y0 + 7, letter, 'shadow')

    # zoomed waveform
    wx, wy, ww, wh = x + 5, y0 + 68, 230, 100
    cv.rect(wx, wy, ww, wh, 'wbg')
    cv.frame(wx - 1, wy - 2, ww + 2, wh + 4, 'shadow')
    mid = wy + wh // 2
    cols = t['columns']
    ncol = len(cols) // 2
    pos_col = int(pos_s * 100)
    c0 = pos_col - ww // 2
    beat_cols = 6000 / t['bpm']
    grid_col = t['grid_frame'] / 441

    loops = [c for c in t['cues'] if c['type'] == 5]
    active = next((c for c in loops if c['hotcue'] == loop_slot), None)
    if active:
        a, b = active['start_frame'] / 441, (active['start_frame'] + active['length_frames']) / 441
        for px in range(ww):
            if a <= c0 + px < b:
                cv.vline(wx + px, wy, wh, 'loopbg')
    for px in range(ww):                          # beat grid, bars brighter
        beat = (c0 + px - grid_col) / beat_cols
        if abs(beat - round(beat)) * beat_cols < 0.5:
            cv.vline(wx + px, wy, wh, 'grid_bar' if round(beat) % 4 == 0 else 'grid')
    half = wh // 2 - 2
    for px in range(ww):                          # waveform
        c = c0 + px
        if not 0 <= c < ncol:
            continue
        lv, lo = cols[2 * c], cols[2 * c + 1]
        h = round(lv / 255 * half)
        hl = round(lo / 255 * half * 0.8)
        ratio = lo / lv if lv else 0
        col = 'w_deep' if ratio > 0.8 else 'w_mid' if ratio > 0.55 else 'w_bright'
        cv.vline(wx + px, mid - h, 2 * h, col)
        if hl > 1:
            cv.vline(wx + px, mid - hl, 2 * hl, 'w_core')
    for c in t['cues']:                           # cue / loop flags
        if c['hotcue'] < 0:
            continue
        cx = round(c['start_frame'] / 441) - c0
        col = 'loop' if c['type'] == 5 else 'white' if c['type'] == 4 else 'blue'
        edges = [cx, cx + round(c['length_frames'] / 441)] if c['type'] == 5 else [cx]
        for e in edges:
            if 0 <= e < ww:
                cv.vline(wx + e, wy, wh, col)
        if 0 <= cx < ww - 8:
            cv.rect(wx + cx, wy, 8, 11, col)
            label(wx + cx + 2, wy + 2, str(c['hotcue'] + 1), 'shadow')
    cv.rect(wx + ww // 2, wy - 2, 2, wh + 4, 'red')   # playhead

    # overview: played part dimmed, cues, visible-window box
    oy, oh = y0 + 174, 20
    cv.rect(wx, oy, ww, oh, 'wbg')
    cv.frame(wx - 1, oy - 2, ww + 2, oh + 4, 'shadow')
    ov = t['overview']
    play_px = round(pos_col / ncol * ww)
    for px in range(ww):
        lv, lo = ov[px * len(ov) // ww]
        h = max(1, round(lv / 255 * (oh // 2 - 1)))
        bright = lo / max(lv, 1) < 0.55
        if px < play_px:
            col = 'o_play_hi' if bright else 'o_play'
        else:
            col = 'w_bright' if bright else 'w_mid'
        cv.vline(wx + px, oy + oh // 2 - h, 2 * h, col)
    for c in t['cues']:
        cx = round(c['start_frame'] / t['frames'] * ww)
        if c['type'] == 5:
            cv.rect(wx + cx, oy, max(2, round(c['length_frames'] / t['frames'] * ww)), 2, 'loop')
        elif c['hotcue'] >= 0:
            cv.vline(wx + cx, oy, oh, 'white' if c['type'] == 4 else 'blue')
    vis = max(3, round(ww / ncol * ww))
    cv.frame(wx + play_px - vis // 2, oy, vis, oh, 'red')

    # transport
    by = y0 + 200
    button(x + 4, by, 24, 18, 'CUE', 'dark')
    button(x + 4, by + 21, 24, 18, 'CUP', 'dark')
    cv.bevel(x + 31, by, 26, 39, 'grn' if playing else 'ch3', 'white' if playing else 'ch4',
             'grn_dim' if playing else 'shadow')
    play_icon(x + 41, by + 13, 'shadow' if playing else 'tdim')
    button(x + 60, by, 30, 18, 'SYNC', 'on' if synced else 'off')
    button(x + 60, by + 21, 30, 18, 'MST', 'on' if master else 'off')
    # hot cues: colour by type (blue cue, green loop, grey grid)
    slots = {c['hotcue']: c for c in t['cues'] if c['hotcue'] >= 0}
    for i in range(8):
        c = slots.get(i)
        state = 'dark' if c is None else 'green' if c['type'] == 5 else 'off' if c['type'] == 4 else 'blue'
        if c is not None and c['type'] == 5 and i == loop_slot:
            state = 'on'
        button(x + 93 + i * 18, by, 17, 18, str(i + 1), state)
    # loop row
    active_beats = round(active['length_frames'] / 441 / beat_cols) if active else None
    bx = x + 93
    for s in ['IN', 'OUT', '1/2', '1', '2', '4', '8', '16', '32']:
        bw = fonts.width(CAPS, s) + 6
        on = active_beats is not None and s == str(active_beats)
        button(bx, by + 21, bw, 18, s, 'on' if on else 'dark')
        bx += bw + 1

    # tempo fader (outer column)
    fx = x + 242
    cv.rect(fx - 1, y0 + 68 + 55, 15, 2, 'or_mid')          # centre detent
    vfader(fx, y0 + 68, 120, 0.5 - pitch_pct / 16)
    label(fx, y0 + 194, '±8', 'tdim', center_w=14)
    label(fx, y0 + 204, '%', 'tdim', center_w=14)


# ------------------------------------------------------------------ mixer
def mixer(x, w=140):
    y0 = DECK_Y
    plate(x, y0, w, DECK_H)
    tab(x + 3, y0 + 3, w - 6, 'MIXER')
    knobs_a = [('GAIN', 0.55, False), ('HI', 0.5, True), ('MID', 0.42, True), ('LOW', 0.18, True),
               ('FLT', 0.5, True)]
    knobs_b = [('GAIN', 0.5, False), ('HI', 0.62, True), ('MID', 0.5, True), ('LOW', 0.5, True),
               ('FLT', 0.68, True)]
    for i, ((la, va, ba), (lb, vb, bb)) in enumerate(zip(knobs_a, knobs_b)):
        cy = y0 + 33 + i * 30
        knob(x + 12, cy, va, bipolar=ba, arc='or')
        label(x + 24, cy - 6, la, 'tdim')
        knob(x + w - 12, cy, vb, bipolar=bb, arc='blue')
        label(x + w - 23, cy - 6, lb, 'tdim', right=True)
        if la in ('HI', 'MID', 'LOW'):              # EQ kill LEDs
            led(x + 24, cy + 4, la == 'LOW')
            led(x + w - 27, cy + 4, False, 'blue')
    cx = x + w // 2
    vfader(cx - 24, y0 + 20, 150, 0.86)
    vu(cx - 9, y0 + 20, 150, 0.78); vu(cx - 4, y0 + 20, 150, 0.74)
    vu(cx + 1, y0 + 20, 150, 0.70); vu(cx + 6, y0 + 20, 150, 0.66)
    vfader(cx + 11, y0 + 20, 150, 0.86)
    label(cx - 20, y0 + 174, 'A', 'or'); label(cx + 15, y0 + 174, 'B', 'blue')
    label(x + 5, y0 + 182, 'PFL', 'tdim'); label(x + w - 5, y0 + 182, 'PFL', 'tdim', right=True)
    button(x + 4, y0 + 192, 34, 18, 'CUE', 'off')
    button(x + w - 38, y0 + 192, 34, 18, 'CUE', 'on')
    hfader(cx - 36, y0 + 220, 72, 0.5)
    label(cx - 46, y0 + 223, 'A', 'or'); label(cx + 41, y0 + 223, 'B', 'blue')


# ------------------------------------------------------------------ FX row
FX_Y, FX_H = 283, 32


def fx_unit(x, n, name, vals, on):
    y = FX_Y
    plate(x, y, DECK_W, FX_H)
    cv.rect(x + 4, y + 4, 26, 24, 'hdr')
    cv.rect(x + 4, y + 4, 26, 2, 'hdr_hi'); cv.rect(x + 4, y + 26, 26, 2, 'hdr_lo')
    label(x + 4, y + 13, f'FX{n}', 'tbright', center_w=26)
    lcd(x + 34, y + 5, 58, 21)
    big(x + 38, y + 10, name, 'lcd_on')
    for i, (s, v) in enumerate(vals):
        kx = x + 104 + i * 46
        knob(kx, y + 16, v, r=7.5)
        label(kx + 11, y + 13, s, 'tdim')
    button(x + 232, y + 7, 25, 18, 'ON', 'on' if on else 'off')


def master_section(x, w=140):
    y = FX_Y
    plate(x, y, w, FX_H)
    for i, (s, v) in enumerate([('MAIN', 0.72), ('PHONES', 0.6)]):
        kx = x + 12 + i * 44
        knob(kx, y + 16, v, r=7.5)
        label(kx + 11, y + 13, s, 'tdim')
    button(x + 104, y + 7, 32, 18, 'SPLIT', 'on')


# ------------------------------------------------------------------ library
LIB_Y = 318


def library(tracks, thumbs, loaded, cursor):
    y0 = LIB_Y
    x0, x1 = EAR, W - EAR
    cv.rect(x0, y0, x1 - x0, 458 - y0, 'ch0')
    cv.rect(x0, y0, x1 - x0, 2, 'ch3')
    tab(x0 + 3, y0 + 4, 70, 'BROWSER', h=16)
    x = x0 + 78
    for s, on in [('COLLECTION', True), ('PLAYLISTS', False), ('HISTORY', False), ('SATIATOR SD', False)]:
        bw = fonts.width(CAPS, s) + 12
        button(x, y0 + 4, bw, 16, s, 'on' if on else 'dark')
        x += bw + 2
    cv.bevel(x1 - 180, y0 + 4, 177, 16, 'ch0', 'shadow', 'ch3')
    label(x1 - 175, y0 + 9, 'SEARCH', 'tdim')
    cv.rect(x1 - 136, y0 + 8, 1, 9, 'or')

    # folder tree
    ty = y0 + 24
    tw = 124
    cv.rect(x0 + 3, ty, tw, 456 - ty, 'ch1')
    folders = [('Collection', 0, False), ('All Tracks (5)', 1, True), ('Playlists', 0, False),
               ('Peak Time', 1, False), ('Warm Up', 1, False), ('History', 0, False),
               ('Satiator SD', 0, False), ('Disc', 0, False)]
    for i, (name, depth, sel) in enumerate(folders):
        ry = ty + 2 + i * 14
        if sel:
            cv.rect(x0 + 3, ry, tw, 14, 'sel')
        ix = x0 + 7 + depth * 9
        col = 'or' if depth == 0 else 'blue'
        cv.rect(ix, ry + 4, 3, 2, col)                    # folder tab
        cv.rect(ix, ry + 6, 7, 6, col)
        text(ix + 11, ry + 4, name, 'tbright' if sel else 'text', max_w=tw - (ix - x0) - 12)

    # track list
    lx = x0 + tw + 6
    lw = x1 - lx - 3
    cols = [('', 12), ('#', 18), ('', 20), ('TITLE', 132), ('ARTIST', 112), ('BPM', 46), ('KEY', 32),
            ('TIME', 34), ('LABEL', 120)]
    cv.rect(lx, ty, lw, 14, 'ch2')
    cv.rect(lx, ty + 14, lw, 2, 'shadow')
    xs = []
    x = lx + 3
    for name, cw in cols:
        xs.append(x)
        label(x, ty + 4, name, 'tdim')
        if name:
            cv.vline(x - 4, ty + 2, 10, 'ch4')
        x += cw
    for row in range(8):
        ry = ty + 16 + row * 14
        cv.rect(lx, ry, lw - 7, 14, 'stripe' if row % 2 else 'ch0')
        if row >= len(tracks):
            continue
        t = tracks[row]
        if row == cursor:
            cv.rect(lx, ry, lw - 7, 14, 'sel')
            cv.rect(lx, ry, 3, 14, 'or')
        d = loaded.get(row)
        if d:
            cv.rect(xs[0], ry + 2, 9, 10, 'or' if d == 'A' else 'blue')
            label(xs[0] + 2, ry + 4, d, 'shadow')
        label(xs[1], ry + 4, f'{row + 1:02d}', 'tdim')
        if thumbs[row]:
            cv.blit(xs[2], ry + 1, 14, 12, thumbs[row])
            PHOTO_MASKS.append((xs[2], ry + 1, 14, 12))
        tc = 'tbright' if row == cursor else 'text'
        text(xs[3], ry + 3, t['title'], tc, max_w=cols[3][1] - 6)
        text(xs[4], ry + 3, t['artist'], tc, max_w=cols[4][1] - 6)
        label(xs[5], ry + 4, f'{t["bpm"]:.2f}', tc)
        fonts.draw(cv, TEXT, xs[6], ry + 3, KEYS[t['key_index']] if 0 <= t['key_index'] < 24 else '-', tc)
        secs = t['frames'] // t['sample_rate']
        label(xs[7], ry + 4, f'{secs // 60}:{secs % 60:02d}', tc)
        text(xs[8], ry + 3, t['label'] or '', 'tdim' if row != cursor else 'text', max_w=cols[8][1] - 6)
    cv.rect(x1 - 9, ty + 16, 6, 112, 'ch1')                 # scrollbar
    cv.bevel(x1 - 9, ty + 16, 6, 60, 'ch4', 'ch5', 'ch3')

    # status bar
    sy = 460
    cv.rect(x0, sy, x1 - x0, 14, 'ch1')
    cv.rect(x0, sy, x1 - x0, 2, 'ch3')
    total = sum(t['frames'] // t['sample_rate'] for t in tracks)
    label(x0 + 5, sy + 5, f'{len(tracks)} TRACKS · {total // 60}:{total % 60:02d} · '
                          f'LIBRARY ON SATIATOR SD · 4 MB CART · DECK BUFFERS 46 S / 46 S', 'tdim')
    label(x1 - 5, sy + 5, 'KRETSA 0.1', 'or_mid', right=True)


# ------------------------------------------------------------------ outputs
def write_outputs(out):
    cv.save_png(out / 'kretsa-704x480.png')
    cv.save_png(out / 'kretsa-704x480-2x.png', sx=2, sy=2)
    cv.save_png(out / 'kretsa-field-even.png', sy=2, rows=range(0, H, 2))
    cv.save_png(out / 'kretsa-field-odd.png', sy=2, rows=range(1, H, 2))

    ridges = cv.ridges(PHOTO_MASKS)
    strong = sum(1 for v in ridges.values() if v > 0.35)
    rgb = [tuple(c // 3 for c in p) for p in cv.rgb()]      # frame dimmed, ridges on top
    for (x, y), v in ridges.items():
        rgb[y * W + x] = (255, 40, 40) if v > 0.35 else (240, 200, 40)
    save_rgb_png(out / 'kretsa-flicker.png', W, H, rgb, sx=2, sy=2)

    crt, ncolors = cv.crt_filtered(PHOTO_MASKS)
    save_rgb_png(out / 'kretsa-crt.png', W, H, crt, sx=2, sy=2)
    return len(ridges), strong, ncolors


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--library', type=Path, default=Path('library'))
    ap.add_argument('--out', type=Path, default=Path('build/mockup'))
    args = ap.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)

    tracks = load_library(args.library)
    a, b = tracks[0], tracks[1]                 # GFX on A, Fractions on B
    cover_a = cover_sprite(a, 64, 56, 32)
    cover_b = cover_sprite(b, 64, 56, 32)
    thumbs = [cover_sprite(t, 14, 12, 8) for t in tracks]
    assert len(pal.colors) <= 256, len(pal.colors)

    master_bpm = b['bpm']                       # B is master, A synced to it
    pitch_a = (master_bpm / a['bpm'] - 1) * 100
    loop = next(c for c in b['cues'] if c['hotcue'] == 3)
    pos_b = loop['start_frame'] / 44100 + 3.1

    rack_ears()
    top_bar(master_bpm)
    xa = EAR
    xm = xa + DECK_W + 3
    xb = xm + 140 + 3
    deck(xa, 'A', a, 83.4, pitch_a, True, True, False, cover_a)
    mixer(xm)
    deck(xb, 'B', b, pos_b, 0.0, True, False, True, cover_b, loop_slot=3)
    fx_unit(xa, 1, 'DELAY', [('D/W', 0.35), ('TIME', 0.6), ('FDBK', 0.45)], True)
    master_section(xm)
    fx_unit(xb, 2, 'FLANGE', [('D/W', 0.0), ('RATE', 0.3), ('DPTH', 0.7)], False)
    library(tracks, thumbs, {0: 'A', 1: 'B'}, cursor=3)

    n, strong, ncol = write_outputs(args.out)
    print(f'{len(pal.colors)} palette entries ({UI_COLORS} UI); '
          f'{n} flicker pixels ({strong} strong); CRT mode needs {ncol} colours -> {args.out}')


if __name__ == '__main__':
    main()
