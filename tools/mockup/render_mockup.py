"""Render the Kretsa UI mockup at native Saturn resolution.

    python tools/mockup/render_mockup.py [--library library] [--out build/mockup]

Writes:
    kretsa-640x240.png     native indexed image (what VDP1/VDP2 would show)
    kretsa-preview.png     2x wide, 4x tall: the same at CRT pixel aspect

Uses the real converted library: covers (CVR), waveforms (WFM), beatgrids
and cue points (TRACKS.DB / tracks.json). Colours are Saturn RGB555 and the
whole screen fits one 256-entry palette, as the hi-res 8 bpp modes require.
"""
import argparse
import json
import math
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fonts  # noqa: E402
from fonts import LABEL, TEXT  # noqa: E402
from pixel import Canvas, Palette, median_cut, nearest, resample  # noqa: E402

W, H = 640, 240
KEYS = ['C', 'Db', 'D', 'Eb', 'E', 'F', 'F#', 'G', 'Ab', 'A', 'Bb', 'B',
        'Cm', 'C#m', 'Dm', 'Ebm', 'Em', 'Fm', 'F#m', 'Gm', 'G#m', 'Am', 'Bbm', 'Bm']

# ------------------------------------------------------------------ palette
pal = Palette()
for name, hx in [
    ('black', '#000000'),
    ('void', '#101215'),        # deepest background / gaps between panels
    ('ch0', '#1b1d21'),         # chassis, darkest
    ('ch1', '#25282d'),         # chassis
    ('ch2', '#2f3238'),         # chassis, raised plates
    ('ch3', '#3b3f46'),         # bevel light
    ('ch4', '#555b64'),         # bevel highlight
    ('ch5', '#767d88'),         # bright edge / metal
    ('shadow', '#0b0c0e'),
    ('tdim', '#7d8590'),        # label text
    ('text', '#c3c9d1'),
    ('tbright', '#eef2f6'),
    ('hdr', '#2d4d75'),         # Virus-style section tab
    ('hdr_hi', '#4a73a3'),
    ('hdr_lo', '#1a2f4a'),
    ('or', '#ff8c1a'),          # orange: active
    ('or_mid', '#c2621a'),
    ('or_off', '#43260f'),
    ('lcd_bg', '#120605'),
    ('lcd_on', '#ff3a26'),
    ('lcd_off', '#2a0c08'),
    ('grn', '#46d83a'),
    ('grn_dim', '#1a3f17'),
    ('yel', '#f2cf3a'),
    ('red', '#ff2e2e'),
    ('blue', '#3d8eff'),        # deck B / cue markers
    ('blue_dim', '#16305a'),
    ('knob', '#2a2d33'),
    ('knob_hi', '#4f555e'),
    ('knob_lo', '#17191c'),
    ('white', '#f4f4f4'),
    ('sel', '#2c4a70'),         # selected library row
    ('stripe', '#1e2125'),
    ('wbg', '#0c1017'),         # waveform background
    ('grid', '#232c3a'),
    ('grid_bar', '#3e4c63'),
    ('loopbg', '#11291a'),
    ('loop', '#38d266'),
    ('w_deep', '#1c4aa6'),      # waveform: bass-heavy
    ('w_mid', '#3a7fe6'),
    ('w_bright', '#8fd0ff'),    # bright / hi-hats
    ('w_core', '#0f2b66'),      # bass core inside the waveform
    ('o_play', '#243f6b'),      # overview, already played
    ('o_play_hi', '#3c5c8c'),
    ('screw', '#6d737c'),
    ('screw_lo', '#2b2e33'),
]:
    pal.add(name, hx)
UI_COLORS = len(pal.colors)


# ------------------------------------------------------------------ data
def load_library(lib):
    tracks = json.loads((lib / 'tracks.json').read_text('utf-8'))
    for t in tracks:
        wf = (lib / 'TRACKS' / f'{t["base"]}.WFM').read_bytes()
        _m, _v, fpc, ncol, nov, _ = struct.unpack_from('>4sHHIHH', wf, 0)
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
    """Cover resampled to w x h (shown square on the 1:2 screen) in its own palette slice."""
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


def label(x, y, s, col='tdim', center_w=None):
    if center_w is not None:
        x += (center_w - fonts.width(LABEL, s)) // 2
    return fonts.draw(cv, LABEL, x, y, s, col)


def text(x, y, s, col='text', max_w=None):
    if max_w is not None:
        s = fonts.fit(TEXT, s, max_w)
    return fonts.draw(cv, TEXT, x, y, s, col)


def screw(x, y):
    cv.hline(x, y, 3, 'screw'); cv.set(x + 1, y, 'screw_lo')
    cv.hline(x, y + 1, 3, 'screw_lo')


def plate(x, y, w, h, screws=True, fill='ch2'):
    """Raised rack plate (Reason-style), optional corner screws."""
    cv.bevel(x, y, w, h, fill, 'ch4', 'shadow')
    if screws:
        for sx, sy in ((x + 2, y + 2), (x + w - 5, y + 2), (x + 2, y + h - 4), (x + w - 5, y + h - 4)):
            screw(sx, sy)


def tab(x, y, w, s):
    """Virus-style section header tab, 7 lines tall."""
    cv.rect(x, y, w, 7, 'hdr')
    cv.hline(x, y, w, 'hdr_hi')
    cv.hline(x, y + 6, w, 'hdr_lo')
    label(x + 3, y + 1, s, 'tbright')


def button(x, y, w, h, s, state='off', font=LABEL):
    fill, hi, lo, tc = {
        'off': ('ch3', 'ch4', 'shadow', 'tdim'),
        'on': ('or', 'white', 'or_mid', 'shadow'),
        'green': ('grn', 'white', 'grn_dim', 'shadow'),
        'blue': ('blue', 'white', 'hdr_lo', 'shadow'),
        'dark': ('ch1', 'ch3', 'shadow', 'tdim'),
    }[state]
    cv.bevel(x, y, w, h, fill, hi, lo)
    tw = fonts.width(font, s)
    th = fonts.LABEL_H if font is LABEL else 7
    fonts.draw(cv, font, x + (w - tw + 1) // 2, y + (h - th + 1) // 2, s, tc)


def led(x, y, on, col='or'):
    off = {'or': 'or_off', 'grn': 'grn_dim', 'blue': 'blue_dim', 'lcd_on': 'lcd_off'}[col]
    cv.rect(x, y, 3, 2, col if on else off)


def lcd(x, y, w, h):
    cv.rect(x, y, w, h, 'lcd_bg')
    cv.hline(x, y, w, 'shadow'); cv.vline(x, y, h, 'shadow')
    cv.hline(x, y + h, w + 1, 'ch4'); cv.vline(x + w, y, h, 'ch4')


def knob(cx, cy, value, rx=7.5, ry=4.0, arc='or', bipolar=False):
    """Virus-style knob: dark cap, white pointer, lit value arc around it.

    value 0..1; pointer sweeps 270 degrees from lower-left to lower-right."""
    a0, a1 = math.radians(225), math.radians(-45)
    av = a0 + (a1 - a0) * value
    centre = a0 + (a1 - a0) * 0.5
    for y in range(int(cy - ry - 2), int(cy + ry + 2) + 1):
        for x in range(int(cx - rx - 2), int(cx + rx + 2) + 1):
            u, v = (x + 0.5 - cx) / rx, (y + 0.5 - cy) / ry
            r = math.hypot(u, v)
            ang = math.atan2(-v, u)
            if r <= 0.78:
                col = 'knob_hi' if v < -0.35 and r > 0.35 else 'knob'
                if v > 0.45:
                    col = 'knob_lo'
                cv.set(x, y, col)
            elif r <= 0.92:
                cv.set(x, y, 'shadow')
            elif 1.05 <= r <= 1.32:
                # arc: angles measured clockwise from a0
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
    # pointer
    for i in range(1, 8):
        f = i / 8 * 0.75
        cv.set(round(cx - 0.5 + math.cos(av) * rx * f), round(cy - 0.5 - math.sin(av) * ry * f), 'white')


def knob_with_label(cx, cy, value, s, **kw):
    knob(cx, cy, value, **kw)
    label(int(cx) - 12, int(cy + 6), s, 'tdim', center_w=24)


def vfader(x, y, h, value, w=11):
    """Vertical fader: slot, dB ticks, bevelled cap. value 0..1 (1 = top)."""
    mid = x + w // 2
    for ty in range(y + 2, y + h - 2, 4):
        cv.hline(x, ty, 2, 'ch4'); cv.hline(x + w - 2, ty, 2, 'ch4')
    cv.rect(mid - 1, y, 3, h, 'shadow')
    cy = y + round((1 - value) * (h - 5))
    cv.bevel(x + 1, cy, w - 2, 5, 'ch5', 'white', 'ch3')
    cv.hline(x + 2, cy + 2, w - 4, 'shadow')


def hfader(x, y, w, value):
    cv.rect(x, y + 3, w, 1, 'shadow')
    cv.rect(x, y + 2, w, 1, 'ch1')
    for tx in range(x, x + w + 1, w // 8):
        cv.set(tx, y, 'ch4'); cv.set(tx, y + 6, 'ch4')
    cx = x + round(value * (w - 8))
    cv.bevel(cx, y, 8, 7, 'ch5', 'white', 'ch3')
    cv.vline(cx + 3, y + 1, 5, 'shadow')


def vu(x, y, h, level, w=3):
    """Segmented meter: 1 lit line + 1 gap per segment, green/yellow/red."""
    n = h // 2
    lit = round(level * n)
    for i in range(n):
        sy = y + h - 2 - 2 * i
        frac = i / n
        col = 'red' if frac > 0.85 else 'yel' if frac > 0.65 else 'grn'
        cv.hline(x, sy, w, col if i < lit else 'ch0')


def play_icon(x, y, col):
    for i in range(5):
        cv.hline(x, y + i, 1 + i, col)
    for i in range(4):
        cv.hline(x, y + 5 + i, 4 - i, col)


# ------------------------------------------------------------------ deck
def deck(x, letter, t, pos_s, pitch_pct, playing, synced, master, cover_px, loop_slot=None):
    dw = 250
    accent = 'or' if letter == 'A' else 'blue'
    plate(x, 15, dw, 107, screws=False)

    # header: cover, title, artist, readouts
    cv.frame(x + 3, 17, 50, 26, 'shadow')
    if cover_px:
        cv.blit(x + 4, 18, 48, 24, cover_px)
    else:
        cv.rect(x + 4, 18, 48, 24, 'ch0')
        label(x + 4, 28, 'NO ART', 'tdim', center_w=48)
    tx = x + 57
    text(tx, 18, t['title'], 'tbright', max_w=98)
    text(tx, 27, t['artist'], 'text', max_w=98)
    label(tx, 37, f'{t["label"] or t["album"]}'.upper()[:18], 'tdim')

    # LCD block: remaining time, BPM, pitch, key
    lx = x + 158
    lcd(lx, 17, 72, 26)
    speed = 1 + pitch_pct / 100
    remain = (t['frames'] / t['sample_rate'] - pos_s) / speed
    fonts.draw_seg(cv, lx + 3, 19, f'-{int(remain // 60):02d}:{int(remain % 60):02d}', 'lcd_on', 'lcd_off')
    label(lx + 52, 19, 'REM', 'lcd_off')
    bpm = t['bpm'] * speed
    fonts.draw_seg(cv, lx + 3, 31, f'{bpm:6.2f}', 'lcd_on', 'lcd_off')
    label(lx + 52, 31, 'BPM', 'lcd_off')
    fonts.draw(cv, TEXT, lx + 52, 35, KEYS[t['key_index']] if 0 <= t['key_index'] < 24 else '--', 'lcd_on')

    # deck letter badge + pitch readout
    cv.bevel(x + 233, 17, 14, 12, accent, 'white', 'shadow')
    fonts.draw(cv, TEXT, x + 238, 19, letter, 'shadow')
    label(x + 232, 33, f'{pitch_pct:+.1f}'.replace('+0.0', '0.0'), 'or' if pitch_pct else 'tdim')
    label(x + 233, 39, '%', 'tdim')

    # zoomed waveform
    wx, wy, ww, wh = x + 3, 46, 226, 36
    cv.rect(wx, wy, ww, wh, 'wbg')
    cv.frame(wx - 1, wy - 1, ww + 2, wh + 2, 'shadow')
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
    for px in range(ww):                          # beat grid
        c = c0 + px
        beat = (c - grid_col) / beat_cols
        if abs(beat - round(beat)) * beat_cols < 0.5:
            bar = round(beat) % 4 == 0
            cv.vline(wx + px, wy, wh, 'grid_bar' if bar else 'grid')
    for px in range(ww):                          # waveform
        c = c0 + px
        if not 0 <= c < ncol:
            continue
        lv, lo = cols[2 * c], cols[2 * c + 1]
        h = round(lv / 255 * (wh // 2 - 1))
        hl = round(lo / 255 * (wh // 2 - 1) * 0.8)
        ratio = lo / lv if lv else 0
        col = 'w_deep' if ratio > 0.8 else 'w_mid' if ratio > 0.55 else 'w_bright'
        cv.vline(wx + px, mid - h, 2 * h + 1, col)
        if hl > 1:
            cv.vline(wx + px, mid - hl, 2 * hl + 1, 'w_core')
    for c in t['cues']:                           # cue / loop flags
        if c['hotcue'] < 0:
            continue
        cx = round(c['start_frame'] / 441) - c0
        col = 'loop' if c['type'] == 5 else 'white' if c['type'] == 4 else 'blue'
        for edge in ([cx, cx + round(c['length_frames'] / 441)] if c['type'] == 5 else [cx]):
            if 0 <= edge < ww:
                cv.vline(wx + edge, wy, wh, col)
        if 0 <= cx < ww - 6:
            cv.rect(wx + cx, wy, 6, 7, col)
            label(wx + cx + 1, wy + 1, str(c['hotcue'] + 1), 'shadow')
    cv.vline(wx + ww // 2, wy - 1, wh + 2, 'red')  # playhead
    cv.vline(wx + ww // 2 + 1, wy - 1, wh + 2, 'red')

    # overview strip with played region, cues, visible-window box
    oy, oh = 86, 11
    cv.rect(wx, oy, ww, oh, 'wbg')
    cv.frame(wx - 1, oy - 1, ww + 2, oh + 2, 'shadow')
    ov = t['overview']
    play_px = round(pos_col / ncol * ww)
    for px in range(ww):
        lv, lo = ov[px * len(ov) // ww]
        h = max(1, round(lv / 255 * (oh // 2)))
        played = px < play_px
        col = ('o_play_hi' if lo / max(lv, 1) < 0.55 else 'o_play') if played else \
              ('w_bright' if lo / max(lv, 1) < 0.55 else 'w_mid')
        cv.vline(wx + px, oy + oh // 2 - h + 1, 2 * h - 1, col)
    for c in t['cues']:
        cx = round(c['start_frame'] / (t['frames']) * ww)
        if c['type'] == 5:
            cv.hline(wx + cx, oy, max(2, round(c['length_frames'] / t['frames'] * ww)), 'loop')
        elif c['hotcue'] >= 0:
            cv.vline(wx + cx, oy, oh, 'white' if c['type'] == 4 else 'blue')
    vis = round(ww / ncol * ww)
    cv.frame(wx + play_px - vis // 2, oy, max(3, vis), oh, 'red')

    # transport + hot cues + loop
    by = 101
    button(x + 3, by, 22, 9, 'CUE', 'dark')
    cv.bevel(x + 27, by, 24, 19, 'grn' if playing else 'ch3', 'white' if playing else 'ch4',
             'grn_dim' if playing else 'shadow')
    play_icon(x + 36, by + 5, 'shadow' if playing else 'tdim')
    button(x + 3, by + 10, 22, 9, 'CUP', 'dark')
    button(x + 53, by, 26, 9, 'SYNC', 'on' if synced else 'off')
    button(x + 53, by + 10, 26, 9, 'MST', 'on' if master else 'off')
    slots = {c['hotcue']: c for c in t['cues'] if c['hotcue'] >= 0}
    for i in range(8):
        c = slots.get(i)
        state = 'dark' if c is None else 'green' if c['type'] == 5 else 'off' if c['type'] == 4 else 'blue'
        if c is not None and c['type'] == 5 and i == loop_slot:
            state = 'on'
        button(x + 82 + i * 18, by, 17, 9, str(i + 1), state)
    sizes = ['1/2', '1', '2', '4', '8', '16', '32']
    active_beats = round(active['length_frames'] / 441 / beat_cols) if active else None
    bx = x + 82
    button(bx, by + 10, 15, 9, 'IN', 'dark'); bx += 16
    button(bx, by + 10, 17, 9, 'OUT', 'dark'); bx += 18
    for s in sizes:
        w = fonts.width(LABEL, s) + 6
        on = active_beats is not None and s == str(active_beats)
        button(bx, by + 10, w, 9, s, 'on' if on else 'dark')
        bx += w + 1

    # tempo fader on the outside edge, centre detent marked
    fx = x + 234
    cv.hline(fx - 1, 46 + 26, 13, 'or_mid')
    vfader(fx, 46, 56, 0.5 - pitch_pct / 16)
    label(fx + 1, 105, '±8', 'tdim')
    label(fx + 1, 112, '%', 'tdim')


# ------------------------------------------------------------------ mixer
def mixer(x, w=134):
    plate(x, 15, w, 107, screws=False)
    tab(x + 2, 17, w - 4, 'MIXER')
    # Knobs on the outside, labels toward the centre, faders + meters between.
    knobs = [('GAIN', 0.55, False), ('HI', 0.5, True), ('MID', 0.42, True), ('LOW', 0.18, True),
             ('FLT', 0.5, True)]
    knobs_b = [('GAIN', 0.5, False), ('HI', 0.62, True), ('MID', 0.5, True), ('LOW', 0.5, True),
               ('FLT', 0.68, True)]
    for i, ((la, va, ba), (lb, vb, bb)) in enumerate(zip(knobs, knobs_b)):
        cy = 31 + i * 13
        knob(x + 11, cy, va, bipolar=ba, arc='or')
        label(x + 21, cy - 2, la, 'tdim')
        knob(x + w - 11, cy, vb, bipolar=bb, arc='blue')
        label(x + w - 21 - fonts.width(LABEL, lb), cy - 2, lb, 'tdim')
        if la in ('HI', 'MID', 'LOW'):      # EQ kill LEDs
            led(x + 21, cy + 4, la == 'LOW')
            led(x + w - 24, cy + 4, False, 'blue')
    cx = x + w // 2
    vfader(cx - 21, 27, 66, 0.86)
    vu(cx - 8, 27, 66, 0.78); vu(cx - 4, 27, 66, 0.74)
    vu(cx + 2, 27, 66, 0.70); vu(cx + 6, 27, 66, 0.66)
    vfader(cx + 11, 27, 66, 0.86)
    label(cx - 17, 95, 'A', 'or'); label(cx + 15, 95, 'B', 'blue')
    # headphone cue buttons + crossfader
    button(x + 4, 99, 30, 9, 'CUE', 'off')
    button(x + w - 34, 99, 30, 9, 'CUE', 'on')
    label(x + 5, 92, 'PFL', 'tdim'); label(x + w - 18, 92, 'PFL', 'tdim')
    hfader(cx - 30, 111, 60, 0.5)
    label(cx - 38, 112, 'A', 'or'); label(cx + 35, 112, 'B', 'blue')


# ------------------------------------------------------------------ FX row
def fx_unit(x, n, name, vals, on):
    plate(x, 124, 250, 17, screws=False)
    cv.rect(x + 2, 126, 22, 13, 'hdr'); cv.hline(x + 2, 126, 22, 'hdr_hi')
    label(x + 5, 130, f'FX{n}', 'tbright')
    lcd(x + 27, 127, 44, 11)
    label(x + 30, 130, name, 'lcd_on')
    for i, (s, v) in enumerate(vals):
        kx = x + 88 + i * 46
        knob(kx, 131, v, rx=6.5, ry=3.5)
        label(kx + 9, 129, s, 'tdim')
    button(x + 226, 127, 21, 11, 'ON', 'on' if on else 'off')


def master_section(x, w=134):
    plate(x, 124, w, 17, screws=False)
    for i, (s, v) in enumerate([('MAIN', 0.72), ('PHONES', 0.6)]):
        kx = x + 11 + i * 40
        knob(kx, 131, v, rx=6.5, ry=3.5)
        label(kx + 9, 129, s, 'tdim')
    button(x + 100, 127, 31, 11, 'SPLIT', 'on')


# ------------------------------------------------------------------ top bar
def top_bar(tracks, master_bpm):
    cv.rect(0, 0, W, 14, 'ch1')
    cv.hline(0, 13, W, 'shadow'); cv.hline(0, 0, W, 'ch3')
    # emblem: a record (disc) with an orbit ring
    cv.ellipse_fill(15, 7, 7, 3.6, 'ch0')
    cv.ellipse_fill(15, 7, 5.5, 2.8, 'ch3')
    cv.ellipse_fill(15, 7, 1.6, 1, 'or')
    for a in range(0, 360, 3):
        r = math.radians(a)
        x, y = 15 + math.cos(r) * 13, 7 + math.sin(r) * 2.2 - math.cos(r) * 1.3
        if not (math.sin(r) < 0 and abs(math.cos(r)) < 0.55):   # ring passes behind
            cv.set(round(x), round(y), 'or')
    # wordmark: TEXT font, letters spread
    x = 34
    for ch in 'KRETSA':
        x = fonts.draw(cv, TEXT, x, 3, ch, 'tbright') + 2
    cv.set(x - 1, 9, 'or')
    # master tempo + clock
    label(111, 4, 'MASTER', 'tdim')
    lcd(150, 2, 48, 10)
    fonts.draw_seg(cv, 152, 2, f'{master_bpm:6.2f}'[:6], 'lcd_on', 'lcd_off')
    lcd(208, 2, 37, 10)
    fonts.draw_seg(cv, 211, 2, '21:42', 'lcd_on', 'lcd_off')
    # status LEDs
    x = 256
    for s, on, col in [('CART 4M', True, 'grn'), ('SD', True, 'grn'), ('CD', False, 'grn'),
                       ('REC', False, 'lcd_on'), ('SLV SH2', True, 'or')]:
        led(x, 6, on, col)
        x = label(x + 5, 4, s, 'text' if on else 'tdim') + 8
    # CPU meters (master/slave SH-2 load) + master level
    x = 470
    for name, load in (('M', 0.41), ('S', 0.63)):
        label(x, 4, name, 'tdim')
        cv.rect(x + 7, 4, 40, 5, 'ch0')
        cv.rect(x + 7, 4, round(40 * load), 5, 'or_mid')
        x += 52
    label(574, 4, 'OUT', 'tdim')
    for i, lv in enumerate((0.72, 0.69)):
        for s in range(14):
            col = 'red' if s > 11 else 'yel' if s > 9 else 'grn'
            cv.rect(590 + s * 3, 3 + i * 4, 2, 3, col if s < lv * 14 else 'ch0')


# ------------------------------------------------------------------ library
def library(tracks, thumbs, loaded, cursor):
    y0 = 143
    cv.rect(0, y0, W, H - y0, 'ch0')
    cv.hline(0, y0, W, 'ch3')
    # browser header: tabs + search
    tab(2, y0 + 2, 60, 'BROWSER')
    x = 68
    for s, on in [('COLLECTION', True), ('PLAYLISTS', False), ('HISTORY', False), ('SATIATOR SD', False)]:
        w = fonts.width(LABEL, s) + 10
        button(x, y0 + 2, w, 8, s, 'on' if on else 'dark')
        x += w + 2
    cv.bevel(470, y0 + 2, 166, 8, 'ch0', 'shadow', 'ch3')
    label(474, y0 + 4, 'SEARCH', 'tdim')
    cv.vline(503, y0 + 4, 5, 'or')

    # folder tree
    ty = y0 + 13
    cv.rect(2, ty, 110, H - ty - 10, 'ch1')
    folders = [('Collection', 0, True), ('All Tracks (5)', 1, False), ('Playlists', 0, False),
               ('Peak Time', 1, False), ('Warm Up', 1, False), ('History', 0, False),
               ('Satiator SD', 0, False), ('Disc', 0, False)]
    for i, (name, depth, sel) in enumerate(folders):
        ry = ty + 1 + i * 9
        if sel:
            cv.rect(2, ry, 110, 9, 'sel')
        ix = 5 + depth * 8
        cv.rect(ix, ry + 3, 6, 4, 'or' if depth == 0 else 'blue')
        cv.hline(ix, ry + 2, 3, 'or' if depth == 0 else 'blue')
        text(ix + 9, ry + 1, name, 'tbright' if sel else 'text', max_w=110 - ix - 11)

    # track list
    lx = 115
    cols = [('', 10), ('#', 14), ('', 20), ('TITLE', 120), ('ARTIST', 104), ('BPM', 34), ('KEY', 26),
            ('TIME', 30), ('LABEL', 160)]
    cv.rect(lx, ty, W - lx - 2, 8, 'ch2')
    cv.hline(lx, ty + 8, W - lx - 2, 'shadow')
    x = lx + 2
    xs = []
    for name, w in cols:
        xs.append(x)
        label(x, ty + 2, name, 'tdim')
        if name:
            cv.vline(x - 3, ty + 1, 6, 'ch4')
        x += w
    for row in range(8):
        ry = ty + 9 + row * 9
        cv.rect(lx, ry, W - lx - 2, 9, 'stripe' if row % 2 else 'ch0')
        if row >= len(tracks):
            continue
        t = tracks[row]
        if row == cursor:
            cv.rect(lx, ry, W - lx - 2, 9, 'sel')
            cv.rect(lx, ry, 2, 9, 'or')
        deck_letter = loaded.get(row)
        if deck_letter:
            cv.rect(xs[0], ry + 1, 7, 7, 'or' if deck_letter == 'A' else 'blue')
            label(xs[0] + 1, ry + 2, deck_letter, 'shadow')
        label(xs[1], ry + 2, f'{row + 1:02d}', 'tdim')
        if thumbs[row]:
            cv.blit(xs[2], ry, 16, 8, thumbs[row])
        tc = 'tbright' if row == cursor else 'text'
        text(xs[3], ry + 1, t['title'], tc, max_w=cols[3][1] - 4)
        text(xs[4], ry + 1, t['artist'], tc, max_w=cols[4][1] - 4)
        label(xs[5], ry + 2, f'{t["bpm"]:.2f}', tc)
        text(xs[6], ry + 1, KEYS[t['key_index']] if 0 <= t['key_index'] < 24 else '-', tc)
        secs = t['frames'] // t['sample_rate']
        label(xs[7], ry + 2, f'{secs // 60}:{secs % 60:02d}', tc)
        text(xs[8], ry + 1, t['label'] or '', 'tdim' if row != cursor else 'text', max_w=cols[8][1] - 4)
    # scrollbar
    cv.rect(W - 6, ty + 9, 4, 72, 'ch1')
    cv.bevel(W - 6, ty + 9, 4, 40, 'ch4', 'ch5', 'ch3')

    # status bar
    sy = H - 9
    cv.rect(0, sy, W, 9, 'ch1')
    cv.hline(0, sy, W, 'ch3')
    total = sum(t['frames'] // t['sample_rate'] for t in tracks)
    label(4, sy + 2, f'{len(tracks)} TRACKS · {total // 60}:{total % 60:02d} · '
                     f'LIBRARY ON SATIATOR SD · 4 MB CART · DECK BUFFERS 46 S / 46 S', 'tdim')
    label(W - 4 - fonts.width(LABEL, 'KRETSA 0.1'), sy + 2, 'KRETSA 0.1', 'or_mid')


# ------------------------------------------------------------------ main
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--library', type=Path, default=Path('library'))
    ap.add_argument('--out', type=Path, default=Path('build/mockup'))
    args = ap.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)

    tracks = load_library(args.library)
    a, b = tracks[0], tracks[1]                 # GFX on A, Fractions on B
    deck_a_cover = cover_sprite(a, 48, 24, 24)
    deck_b_cover = cover_sprite(b, 48, 24, 24)
    thumbs = [cover_sprite(t, 16, 8, 10) for t in tracks]
    assert len(pal.colors) <= 256, len(pal.colors)

    master_bpm = b['bpm']                       # B is master, A synced to it
    pitch_a = (master_bpm / a['bpm'] - 1) * 100
    loop = next(c for c in b['cues'] if c['hotcue'] == 3)
    pos_b = loop['start_frame'] / 44100 + 3.1

    top_bar(tracks, master_bpm)
    deck(2, 'A', a, 83.4, pitch_a, True, True, False, deck_a_cover)
    mixer(253)
    deck(388, 'B', b, pos_b, 0.0, True, False, True, deck_b_cover, loop_slot=3)
    fx_unit(2, 1, 'DELAY', [('D/W', 0.35), ('TIME', 0.6), ('FDBK', 0.45)], True)
    master_section(253)
    fx_unit(388, 2, 'FLANGE', [('D/W', 0.0), ('RATE', 0.3), ('DPTH', 0.7)], False)
    library(tracks, thumbs, {0: 'A', 1: 'B'}, cursor=3)

    cv.save_png(args.out / 'kretsa-640x240.png')
    cv.save_png(args.out / 'kretsa-preview.png', sx=2, sy=4)
    print(f'{len(pal.colors)} palette entries ({UI_COLORS} UI) -> {args.out}')


if __name__ == '__main__':
    main()
