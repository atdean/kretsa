"""Kretsa's look: colours, and how a knob, button, fader or icon is drawn.

Charcoal metal with 1-pixel bevels, recessed displays, orange for the deck in
hand and its effects, cyan for whatever is switched on. All edges are one pixel,
so nothing looks stretched; what isn't text keeps them low in contrast, which
also keeps them quiet on an interlaced CRT.

src/ui.c draws the live parts from what is defined here: button styles as
tables, everything else as ready-made pictures (SPRITES in build_ui.py).
"""
import math

import fonts
from fonts import BOLD, SMALL, UI
from pixel import Canvas, Palette

# ------------------------------------------------------------------ colours
pal = Palette()
for _i in range(32):                                     # g0 black .. g31 white: steel greys
    _c = [_i, _i, min(31, _i + (1 if 3 <= _i <= 26 else 0))]
    pal.add(f'g{_i}', tuple((v << 3) | (v >> 2) for v in _c))
PANEL, DECK, WELL = 'g6', 'g4', 'g2'                     # mixer and FX; decks; recessed displays
RAMP = 8                                                 # cy and or: same steps, so C can swap them
pal.ramp('cy', '#1c2126', '#3cc4f7', RAMP)
pal.ramp('or', '#262019', '#ff8a14', RAMP)
for _n, _c in [
    ('cy_hi', '#b4ecff'), ('cy_top', '#74d8fc'), ('cy_lo', '#1f93c6'), ('cy_edge', '#0c3e58'),
    ('or_hi', '#ffd9a0'), ('or_top', '#ffab4a'), ('or_lo', '#d2620a'), ('or_edge', '#542404'),
    ('gn_hi', '#caffc0'), ('gn_top', '#7cf07a'), ('gn', '#46d84e'), ('gn_lo', '#26a238'), ('gn_edge', '#0c4018'),
    ('gn_off', '#1c3a20'),
    ('red', '#ff3c28'), ('red_lo', '#8c1c14'), ('yel', '#f7c832'),
    ('sel', '#1c5078'), ('sel_hi', '#2f74a4'), ('sel_lo', '#143c5c'),
    # waveforms: low, middle, high, and the soft edge around them
    ('wv_bg', '#0c1018'), ('wv_grid', '#20303c'), ('wv_bar', '#46606c'),
    ('wv_low', '#1c5cb4'), ('wv_mid', '#3c96ec'), ('wv_high', '#b4e4ff'), ('wv_edge', '#14345c'),
    ('wv_loop', '#0c2c1c'), ('ov_low', '#1c3454'), ('ov_high', '#486484'),
    ('art0', '#c0c6ce'), ('art1', '#8a919c'),            # metal highlights
]:
    pal.add(_n, _c)
UI_COLORS = len(pal.colors)
assert UI_COLORS <= 128, UI_COLORS                       # 128 and up are covers


# ------------------------------------------------------------------ text
def text(cv, x, y, s, col, font=UI, right=False, center=None, max_w=None):
    if max_w is not None:
        s = fonts.fit(font, s, max_w)
    if center is not None:
        x += (center - fonts.width(font, s)) // 2
    elif right:
        x -= fonts.width(font, s)
    for ch in s:
        g = fonts.glyph(font, ch)
        if g is None:
            x += fonts.space(font)
            continue
        for j, row in enumerate(g):
            for i, b in enumerate(row):
                if b == '#':
                    cv.set(x + i, y + j, col)
        x += len(g[0]) + 1
    return x


def small(cv, x, y, s, col='g17', **kw):
    return text(cv, x, y, s, col, SMALL, **kw)


# ------------------------------------------------------------------ surfaces
def plate(cv, x, y, w, h, fill=PANEL):
    """A panel with a fine bevel; its neighbours' shadows make the gaps."""
    cv.rect(x, y, w, h, fill)
    n = int(fill[1:])
    cv.frame(x, y, w, h, f'g{n + 3}', 'g1')
    cv.set(x + w - 1, y, f'g{n}'); cv.set(x, y + h - 1, f'g{n}')


def well(cv, x, y, w, h, fill=WELL, around=6):
    """A recessed display: x, y, w, h is the inside; the rim is 1 pixel outside."""
    cv.frame(x - 1, y - 1, w + 2, h + 2, 'g0', f'g{around + 3}')
    cv.rect(x, y, w, h, fill)
    cv.rect(x, y, w, 1, 'g1')


def groove(cv, x, y, w, on=6):
    cv.rect(x, y, w, 1, f'g{on - 4}')
    cv.rect(x, y + 1, w, 1, f'g{on + 2}')


# Buttons: edge, highlight, five body shades from top to bottom, text. ui.c has
# the same routine.
BUTTONS = {
    'off':    ('g1', 'g13', ('g10', 'g9', 'g8', 'g8', 'g7'), 'g23'),
    'empty':  ('g1', 'g7', ('g5', 'g5', 'g4', 'g4', 'g4'), 'g13'),
    'cyan':   ('cy_edge', 'cy_hi', ('cy_top', 'cy_top', 'cy7', 'cy7', 'cy_lo'), 'g1'),
    'orange': ('or_edge', 'or_hi', ('or_top', 'or_top', 'or7', 'or7', 'or_lo'), 'g1'),
    'green':  ('gn_edge', 'gn_hi', ('gn_top', 'gn_top', 'gn', 'gn', 'gn_lo'), 'g1'),
}


def button(cv, x, y, w, h, s='', style='off', on=DECK, font=SMALL, left=False):
    """Body h - 1 lines tall, then a line of light on the panel below it."""
    edge, hi, body, ink = BUTTONS[style]
    n = int(on[1:])
    cv.rect(x + 1, y, w - 2, 1, edge)
    cv.rect(x, y + 1, w, h - 3, edge)
    cv.rect(x + 1, y + h - 2, w - 2, 1, edge)
    cv.rect(x + 1, y + h - 1, w - 2, 1, f'g{n + 2}')
    cv.rect(x + 1, y + 1, w - 2, 1, hi)
    for j in range(2, h - 2):
        cv.rect(x + 1, y + j, w - 2, 1, body[(j - 2) * 5 // (h - 4)])
    cap = fonts.SMALL_CAP if font is SMALL else fonts.UI_CAP
    if left:
        text(cv, x + 5, y + (h - cap) // 2, s, ink, font)
    else:
        text(cv, x, y + (h - cap) // 2, s, ink, font, center=w)


def light(cv, x, y, col=None):
    """5x5 round lamp; col None = off."""
    ring_ = {'gn': 'gn_edge', 'cy7': 'cy_edge', 'or7': 'or_edge'}.get(col, 'g2')
    cv.rect(x + 1, y, 3, 5, ring_); cv.rect(x, y + 1, 5, 3, ring_)
    cv.rect(x + 1, y + 1, 3, 3, col or 'g8')
    if col:
        cv.set(x + 1, y + 1, {'gn': 'gn_hi', 'cy7': 'cy_hi', 'or7': 'or_hi'}[col])


# ------------------------------------------------------------------ knobs
def knob(cv, x, y, value, size=23, arc='cy', bipolar=True, on=PANEL):
    """value 0..1 sweeps 270 degrees. Drawn in a size x size square."""
    c, k = size / 2, size / 23
    r_out, r_in, r_cap = 11.2 * k, 9.2 * k, 7.6 * k
    a0, sweep = math.radians(225), math.radians(270)
    cv.rect(x, y, size, size, on)

    def polar(u, v):
        return math.hypot(u - c, v - c), (a0 - math.atan2(c - v, u - c)) % (2 * math.pi)

    def track(u, v):
        r, t = polar(u, v)
        return r_in <= r <= r_out and t <= sweep

    lo, hi = sorted((value * sweep, sweep / 2)) if bipolar else (0, value * sweep)

    def lit(u, v):
        r, t = polar(u, v)
        return r_in <= r <= r_out and lo <= t <= hi

    cv.shape(x, y, size, size, track, 'g3')
    if bipolar:                                          # the detent
        cv.shape(x, y, size, size, lambda u, v: track(u, v) and abs(polar(u, v)[1] - sweep / 2) < 0.1, 'g11')
    if hi - lo > 0.01:
        cv.shape(x, y, size, size, lit, f'{arc}{RAMP - 1}')
    # the cap: shadow, a bright rim lit from the top left, a dished top
    cv.shape(x, y, size, size, lambda u, v: math.hypot(u - c, v - c - 1.4 * k) <= r_cap + 0.9 * k, 'g2', 0.75)

    def shade(d, a, b):
        def col(u, v):
            t = max(0.0, min(1.0, 0.5 + ((u - c) * 0.45 + (v - c) * 0.9) / (2 * d)))
            p, q = pal.rgb(a), pal.rgb(b)
            return tuple(round(m + (n - m) * t) for m, n in zip(p, q))
        return col

    cv.shape(x, y, size, size, lambda u, v: math.hypot(u - c, v - c) <= r_cap, shade(r_cap, 'g19', 'g4'))
    cv.shape(x, y, size, size, lambda u, v: math.hypot(u - c, v - c) <= r_cap - 1.1, shade(r_cap, 'g8', 'g11'))
    a = a0 - value * sweep
    dx, dy = math.cos(a), -math.sin(a)

    def pointer(u, v):
        along, off = (u - c) * dx + (v - c) * dy, (u - c) * dy - (v - c) * dx
        return r_cap * 0.3 <= along <= r_cap + 0.2 and abs(off) <= 0.8

    cv.shape(x, y, size, size, pointer, 'g31')


# ------------------------------------------------------------------ faders
def cap_v(cv, x, y, w=23):
    """Vertical fader's cap, 11 lines; the white line is what it points with."""
    h = 11
    cv.rect(x, y, w, h, 'g1')
    for j, c in enumerate(['g24', 'g17', 'g14', 'g12', None, 'g9', 'g8', 'g10', 'g12'], 1):
        cv.rect(x + 1, y + j, w - 2, 1, c or 'g31')
    cv.rect(x + 1, y + 4, w - 2, 1, 'g2'); cv.rect(x + 1, y + 5, w - 2, 1, 'g31'); cv.rect(x + 1, y + 6, w - 2, 1, 'g3')
    cv.rect(x + 1, y + 2, 1, 2, 'g20'); cv.rect(x + 1, y + 7, 1, 2, 'g12')


def cap_h(cv, x, y, h=17):
    """The crossfader's cap, 13 wide."""
    w = 13
    cv.rect(x, y, w, h, 'g1')
    for i, c in enumerate(['g20', 'g15', 'g13', 'g11', 'g2', 'g31', 'g3', 'g9', 'g8', 'g9', 'g11'], 1):
        cv.rect(x + i, y + 1, 1, h - 2, c)
    cv.rect(x + 1, y + 1, 4, 1, 'g26'); cv.rect(x + 8, y + 1, 4, 1, 'g19')


# ------------------------------------------------------------------ icons
ICONS = {
    'phones': ['...#####...', '..#.....#..', '.#.......#.', '.#.......#.', '.#.......#.', '###.....###', '###.....###',
               '###.....###', '.##.....##.'],
    'search': ['..###...', '.#...#..', '#.....#.', '#.....#.', '#.....#.', '.#...#..', '..###.#.', '.......#'],
    'disc':   ['..#####..', '.#.....#.', '#..###..#', '#.#...#.#', '#.#.#.#.#', '#.#...#.#', '#..###..#', '.#.....#.',
               '..#####..'],
    'list':   ['#########', '.........', '.........', '#########', '.........', '.........', '#########'],
    'play':   ['#######.#', '........#', '#####...#', '........#', '#######.#', '......###', '###...###'],
    'clock':  ['..#####..', '.#.....#.', '#...#...#', '#...#...#', '#...###.#', '#.......#', '#.......#', '.#.....#.',
               '..#####..'],
    'card':   ['#######..', '#.#.#.##.', '#.#.#..##', '#.......#', '#.......#', '#.#####.#', '#.......#', '#.......#',
               '#########'],
    'open':   ['#######', '.#####.', '..###..', '...#...'],
    'shut':   ['#...', '##..', '###.', '####', '###.', '##..', '#...'],
    'left':   ['...#', '..##', '.###', '####', '.###', '..##', '...#'],
    'right':  ['#...', '##..', '###.', '####', '###.', '##..', '#...'],
}


def icon(cv, x, y, name, col='g18'):
    cv.art(x, y, ICONS[name], {'#': col})


def play_icon(cv, x, y, col):
    """9 x 11, soft on its slopes."""
    cv.shape(x, y, 9, 11, fonts.poly((0, 0), (9, 5.5), (0, 11)), col)


def slot(cv, x, y, h, on=PANEL):
    """What a vertical fader runs in: 3 wide."""
    lit = f'g{int(on[1:]) + 3}'
    cv.rect(x, y, 3, h, 'g1')
    cv.rect(x + 2, y + 1, 1, h - 1, lit); cv.rect(x, y + h - 1, 3, 1, lit)


# ------------------------------------------------------------------ lettering
def number(cv, x, y, s, col, w=7, h=11, r=3, gap=2):
    """Antialiased numerals; . and : take 2 pixels."""
    for ch in s:
        cw = 2 if ch in '.:' else w
        cv.shape(x, y, cw, h, fonts.numeral(ch, w, h, 2, r), col)
        x += cw + gap
    return x


def wordmark(cv, x, y):
    grad = ['g31', 'g31', 'g30', 'g28', 'g26', 'g24', 'g22', 'g21', 'g21', 'g22', 'g24']
    for ch in 'KRETSA':
        cv.shape(x, y + 1, 12, 11, fonts.wordmark(ch), 'g1', 0.6)
        cv.shape(x, y, 12, 11, fonts.wordmark(ch), lambda u, v: pal.rgb(grad[int(v)]))
        x += 14
    return x


def emblem(cv, cx, cy):
    """A record with an orbit round it."""
    tilt = math.radians(-20)
    ca, sa = math.cos(tilt), math.sin(tilt)
    x0, y0, w, h = int(cx) - 15, int(cy) - 10, 30, 20
    ox, oy = cx - x0, cy - y0

    def orbit(front):
        def inside(u, v):
            p, q = (u - ox) * ca + (v - oy) * sa, -(u - ox) * sa + (v - oy) * ca
            e = math.hypot(p / 13.6, q / 4.6)
            thick = 0.17 if front else 0.13
            return (q >= 0) == front and 1 - thick <= e <= 1
        return inside

    def disc(r):
        return lambda u, v: math.hypot(u - ox, v - oy) <= r

    cv.shape(x0, y0, w, h, orbit(False), 'or_lo')
    cv.shape(x0, y0, w, h, disc(8.6), 'g1')
    cv.shape(x0, y0, w, h, disc(7.8), 'g8')
    cv.shape(x0, y0, w, h, disc(6.7), 'g4')
    cv.shape(x0, y0, w, h, lambda u, v: disc(6.4)(u, v) and not disc(5.6)(u, v), 'g10', 0.6)
    # light across the grooves
    cv.shape(x0, y0, w, h, lambda u, v: disc(6.7)(u, v) and abs((u - ox) * 0.9 + (v - oy) * 0.75) < 0.3 * abs(
        (u - ox) * 0.75 - (v - oy) * 0.9), 'g17', 0.55)
    cv.shape(x0, y0, w, h, disc(2.7), 'or7')
    cv.shape(x0, y0, w, h, disc(0.8), 'g2')
    cv.shape(x0, y0, w, h, orbit(True), 'or_top')


def picture(w, h, draw, on=PANEL):
    """Run draw(canvas) on a small canvas; returns its palette indices."""
    cv = Canvas(w, h, pal, on)
    draw(cv)
    return cv.indices()


__all__ = ['BOLD', 'SMALL', 'UI']
