"""Generate the Saturn UI assets from the mockup's drawing code.

    python tools/mockup/build_ui.py OUTDIR

Writes (run by CMake at build time):
    UI.BIN      the static panels as 8x8 256-colour cells + map + palette
    ui_gen.h    colour indices, coordinates and bitmap fonts for src/ui.c

Only what never changes is drawn here; everything live (text, readouts,
buttons, faders, meters, waveforms) is drawn on the Saturn by src/ui.c.
Colour 0 is transparent: the waveform holes, where the scrolling layers show.

UI.BIN, big-endian: 'KUI1', u16 cells unique, u16 cols, u16 rows, u16 0,
u16 palette[256] (Saturn RGB555), u16 map[cols*rows], u8 cells[n][64].
"""
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fonts  # noqa: E402
import render_mockup as m  # noqa: E402

cv, label, big = m.cv, m.label, m.big
XA = m.EAR
XM = XA + m.DECK_W + 3
XB = XM + 140 + 3


def top_bar():
    """Frame, emblem, wordmark and the labels; live parts left blank."""
    m.top_bar(0.0)
    x0, y0 = m.EAR, 4
    # wipe the mockup's status LEDs and meters, then lay out the real ones
    cv.rect(x0 + 324, y0 + 4, m.W - m.EAR - (x0 + 324), 20, 'ch1')
    for i, s in enumerate(LED_NAMES):
        label(LED_X[i] + 7, y0 + 11, s, 'tdim')
    label(METER_X, y0 + 11, 'CPU', 'tdim')
    cv.rect(METER_X + 20, y0 + 10, 42, 10, 'ch0')
    label(METER_X + 72, y0 + 11, 'OUT', 'tdim')


LED_NAMES = ['CART', 'DISC', 'SD']
LED_X = [348, 392, 434]
METER_X = 530


def loop_buttons():
    """(label, x from the deck's left edge, width)"""
    out, dx = [], 93
    for s in ['IN', 'OUT', '1/2', '1', '2', '4', '8', '16', '32']:
        out.append((s, dx, fonts.width(fonts.CAPS, s) + 6))
        dx += out[-1][2] + 1
    return out


def deck(x):
    y0, w = m.DECK_Y, m.DECK_W
    m.plate(x, y0, w, m.DECK_H)
    cv.frame(x + 4, y0 + 3, 66, 60, 'shadow')
    cv.rect(x + 5, y0 + 5, 64, 56, 'ch0')
    lx = x + 160
    m.lcd(lx, y0 + 3, 76, 58)
    label(lx + 73, y0 + 11, 'REM', 'lcd_off', right=True)
    label(lx + 73, y0 + 30, 'BPM', 'lcd_off', right=True)
    # waveform hole with the playhead across it
    wx, wy, ww, wh = x + 5, y0 + 68, 230, 100
    cv.frame(wx - 1, wy - 2, ww + 2, wh + 4, 'shadow')
    cv.rect(wx, wy, ww, wh, 0)
    cv.rect(wx + ww // 2, wy - 2, 2, wh + 4, 'red')
    # overview
    cv.frame(wx - 1, y0 + 172, ww + 2, 24, 'shadow')
    cv.rect(wx, y0 + 174, ww, 20, 'wbg')
    # buttons that do nothing yet keep their unlit look
    by = y0 + 200
    m.button(x + 4, by, 24, 18, 'CUE', 'dark')
    m.button(x + 4, by + 21, 24, 18, 'CUP', 'dark')
    for s, dx, bw in loop_buttons():
        m.button(x + dx, by + 21, bw, 18, s, 'dark')
    label(x + 242, y0 + 194, '±8', 'tdim', center_w=14)
    label(x + 242, y0 + 204, '%', 'tdim', center_w=14)


def mixer(x, w=140):
    y0 = m.DECK_Y
    m.plate(x, y0, w, m.DECK_H)
    m.tab(x + 3, y0 + 3, w - 6, 'MIXER')
    for i, s in enumerate(['GAIN', 'HI', 'MID', 'LOW', 'FLT']):
        cy = y0 + 33 + i * 30
        m.knob(x + 12, cy, 0.5, bipolar=True, arc='or')
        label(x + 24, cy - 6, s, 'tdim')
        m.knob(x + w - 12, cy, 0.5, bipolar=True, arc='blue')
        label(x + w - 23, cy - 6, s, 'tdim', right=True)
        if s in ('HI', 'MID', 'LOW'):
            m.led(x + 24, cy + 4, False)
            m.led(x + w - 27, cy + 4, False, 'blue')
    cx = x + w // 2
    for dx in (-9, -4, 1, 6):
        m.vu(cx + dx, y0 + 20, 150, 0)
    label(cx - 20, y0 + 174, 'A', 'or'); label(cx + 15, y0 + 174, 'B', 'blue')
    label(x + 5, y0 + 182, 'PFL', 'tdim'); label(x + w - 5, y0 + 182, 'PFL', 'tdim', right=True)
    m.button(x + 4, y0 + 192, 34, 18, 'CUE', 'off')
    m.button(x + w - 38, y0 + 192, 34, 18, 'CUE', 'off')
    label(cx - 46, y0 + 223, 'A', 'or'); label(cx + 41, y0 + 223, 'B', 'blue')


# Everything on the panels that isn't drawn by src/ui.c but looks clickable:
# (name, x, y, w, h). The cursor highlights these; clicking says 'not yet'.
def later_controls():
    out = []
    for x in (XA, XB):
        for i in range(3):
            out.append(('Effects', x + 104 + i * 46 - 11, m.FX_Y + 4, 22, 24))
        out.append(('Effects', x + 232, m.FX_Y + 7, 25, 18))
    for x in (XM + 4, XM + 102):
        out.append(('Headphone cue', x, m.DECK_Y + 192, 34, 18))
    out += [('Master volume', XM + 2, m.FX_Y + 4, 22, 24), ('Headphone cue', XM + 46, m.FX_Y + 4, 22, 24),
            ('Headphone cue', XM + 104, m.FX_Y + 7, 32, 18)]
    x = m.EAR + 78
    for i, s in enumerate(['COLLECTION', 'PLAYLISTS', 'HISTORY', 'SATIATOR SD']):
        bw = fonts.width(fonts.CAPS, s) + 12
        if i:
            out.append((['', 'Playlists', 'History', 'The SD card'][i], x, m.LIB_Y + 4, bw, 16))
        x += bw + 2
    out.append(('Search', m.W - m.EAR - 180, m.LIB_Y + 4, 177, 16))
    return out


KNOB_W, KNOB_H, KNOB_FRAMES = 23, 26, 33


def knob_frames():
    """The knob at 33 positions. Drawn with deck A's arc colour; src/ui.c swaps
    in deck B's."""
    keep, out = bytes(cv.px), []
    for i in range(KNOB_FRAMES):
        cv.rect(0, 0, KNOB_W, KNOB_H, 'ch2')
        m.knob(11, 12, i / (KNOB_FRAMES - 1), bipolar=True, arc='or')
        out.append(b''.join(bytes(cv.px[y * m.W:y * m.W + KNOB_W]) for y in range(KNOB_H)))
    cv.px[:] = keep
    return out


def library():
    y0, x0, x1 = m.LIB_Y, m.EAR, m.W - m.EAR
    cv.rect(x0, y0, x1 - x0, 458 - y0, 'ch0')
    cv.rect(x0, y0, x1 - x0, 2, 'ch3')
    m.tab(x0 + 3, y0 + 4, 70, 'BROWSER', h=16)
    x = x0 + 78
    for s, on in [('COLLECTION', True), ('PLAYLISTS', False), ('HISTORY', False), ('SATIATOR SD', False)]:
        bw = fonts.width(fonts.CAPS, s) + 12
        m.button(x, y0 + 4, bw, 16, s, 'on' if on else 'dark')
        x += bw + 2
    ty, tw = y0 + 24, 124
    cv.rect(x0 + 3, ty, tw, 456 - ty, 'ch1')
    for i, (name, sel) in enumerate([('Collection', False), ('All Tracks', True)]):
        ry, ix = ty + 2 + i * 14, x0 + 7 + i * 9
        if sel:
            cv.rect(x0 + 3, ry, tw, 14, 'sel')
        col = 'blue' if i else 'or'
        cv.rect(ix, ry + 4, 3, 2, col)
        cv.rect(ix, ry + 6, 7, 6, col)
        m.text(ix + 11, ry + 4, name, 'tbright' if sel else 'text')
    lx = x0 + tw + 6
    lw = x1 - lx - 3
    cv.rect(lx, ty, lw, 14, 'ch2')
    cv.rect(lx, ty + 14, lw, 2, 'shadow')
    x, xs = lx + 3, []
    for name, cw in LIST_COLS:
        xs.append(x)
        label(x, ty + 4, name, 'tdim')
        if name:
            cv.vline(x - 4, ty + 2, 10, 'ch4')
        x += cw
    for row in range(7):
        cv.rect(lx, ty + 16 + row * 14, lw - 7, 14, 'stripe' if row % 2 else 'ch0')
    cv.rect(x1 - 9, ty + 16, 6, 98, 'ch1')
    cv.rect(x0, 460, x1 - x0, 14, 'ch1')
    cv.rect(x0, 460, x1 - x0, 2, 'ch3')
    label(x1 - 5, 465, 'KRETSA 0.1', 'or_mid', right=True)
    return lx, ty + 16, lw - 7, xs


LIST_COLS = [('', 12), ('#', 18), ('', 20), ('TITLE', 132), ('ARTIST', 112), ('BPM', 46), ('KEY', 32),
             ('TIME', 34), ('LABEL', 120)]


def rgb555(c):
    r, g, b = c
    return 0x8000 | (b >> 3) << 10 | (g >> 3) << 5 | (r >> 3)


def font_c(name, font, rows):
    out = [f'static const ui_glyph_t {name}[96] = {{']
    for code in range(0x20, 0x80):
        ch = '·' if code == 0x7F else chr(code)
        g = font.get(ch)
        if g is None:
            out.append(f'        [{code - 0x20}] = {{ 0, {{ 0 }} }},')
            continue
        bits = [sum(0x80 >> i for i, b in enumerate(r) if b == '#') for r in g] + [0] * rows
        out.append(f'        [{code - 0x20}] = {{ {len(g[0])}, {{ '
                   + ', '.join(f'0x{b:02X}' for b in bits[:rows]) + ' } },')
    return '\n'.join(out + ['};'])


def main():
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)

    m.rack_ears()
    top_bar()
    deck(XA); mixer(XM); deck(XB)
    for x, n in ((XA, 1), (XB, 2)):
        m.fx_unit(x, n, '', [('D/W', 0), ('RATE', 0), ('FDBK', 0)], False)
    m.master_section(XM)
    m.button(XM + 104, m.FX_Y + 7, 32, 18, 'SPLIT', 'off')
    lx, ly, lw, xs = library()

    cols, rows = m.W // 8, m.H // 8
    cells, index, cmap = [], {}, []
    for cy in range(rows):
        for cx in range(cols):
            c = b''.join(bytes(cv.px[(cy * 8 + y) * m.W + cx * 8:(cy * 8 + y) * m.W + cx * 8 + 8])
                         for y in range(8))
            if c not in index:
                index[c] = len(cells)
                cells.append(c)
            cmap.append(index[c])
    pal = [rgb555(c) for c in m.pal.colors]
    pal += [0x8000] * (256 - len(pal))
    with open(out / 'UI.BIN', 'wb') as f:
        f.write(struct.pack('>4s4H', b'KUI1', len(cells), cols, rows, 0))
        f.write(struct.pack('>256H', *pal))
        f.write(struct.pack(f'>{len(cmap)}H', *cmap))
        f.write(b''.join(cells))

    h = ['/* Generated by tools/mockup/build_ui.py. Do not edit. */',
         '#ifndef KRETSA_UI_GEN_H', '#define KRETSA_UI_GEN_H', '#include <stdint.h>', '']
    h.append('enum ui_color {')
    h += [f'        C_{name.upper()} = {i},' for name, i in sorted(m.pal.names.items(), key=lambda kv: kv[1])]
    h += ['};', '']
    defs = dict(UI_DECK_AX=XA, UI_DECK_BX=XB, UI_DECK_Y=m.DECK_Y, UI_MIXER_X=XM, UI_LIST_X=lx,
                UI_LIST_Y=ly, UI_LIST_W=lw, UI_CLOCK_X=m.EAR + 152 + fonts.width(fonts.CAPS, 'MASTER') + 1 + 6 + 74,
                UI_MASTER_X=m.EAR + 152 + fonts.width(fonts.CAPS, 'MASTER') + 1 + 6,
                UI_TOP_Y=4, UI_METER_X=METER_X)
    h += [f'#define {k} {v}' for k, v in defs.items()]
    h.append(f'static const uint16_t ui_led_x[{len(LED_X)}] = {{ ' + ', '.join(map(str, LED_X)) + ' };')
    h.append(f'static const uint16_t ui_list_col[{len(xs)}] = {{ ' + ', '.join(map(str, xs)) + ' };')
    h.append('static const struct { const char *name; uint8_t x, w; } ui_loop_button[9] = { '
             + ', '.join(f'{{ "{s}", {dx}, {bw} }}' for s, dx, bw in loop_buttons()) + ' };')
    later = later_controls()
    h += ['', '/* Drawn on the panels, not implemented yet */',
          f'static const struct {{ const char *name; int16_t x, y, w, h; }} ui_later[{len(later)}] = {{']
    h += [f'        {{ "{n}", {x}, {y}, {w}, {ht} }},' for n, x, y, w, ht in later]
    h.append('};')
    h += ['', f'#define UI_KNOB_W {KNOB_W}', f'#define UI_KNOB_H {KNOB_H}', f'#define UI_KNOB_FRAMES {KNOB_FRAMES}',
          'static const uint8_t ui_knob[UI_KNOB_FRAMES][UI_KNOB_W * UI_KNOB_H] = {']
    for f in knob_frames():
        h.append('        { ' + ','.join(map(str, f)) + ' },')
    h.append('};')
    h += ['', '/* Bitmap fonts, ASCII 0x20-0x7F (0x7F = middle dot), MSB = leftmost pixel */',
          'typedef struct { uint8_t w; uint8_t row[14]; } ui_glyph_t;']
    for name, font, r in (('font_caps', fonts.CAPS, 7), ('font_text', fonts.TEXT, 8), ('font_big', fonts.BIG, 14)):
        h += [font_c(name, font, r), '']
    h.append('#endif')
    (out / 'ui_gen.h').write_text('\n'.join(h) + '\n', 'utf-8', newline='\n')
    cv.save_png(out / 'ui-static.png')
    print(f'UI.BIN: {len(cells)} unique cells of {cols * rows}, {len(m.pal.names)} colours')


if __name__ == '__main__':
    main()
