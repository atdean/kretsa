"""Generate the Saturn UI assets: layout, static panels, sprites, fonts.

    python tools/mockup/build_ui.py OUTDIR

Writes (run by CMake at build time):
    UI.BIN      the static panels as 8x8 256-colour cells + map + palette
    ui_gen.h    colour indices, coordinates, button styles, sprites and bitmap
                fonts for src/ui.c

Only what never changes is drawn on the panels; everything live (text, readouts,
buttons, faders, meters, waveforms) is drawn on the Saturn by src/ui.c, from the
sprites and tables made here. Colour 0 is transparent: the waveform holes.

UI.BIN, big-endian: 'KUI1', u16 cells unique, u16 cols, u16 rows, u16 0,
u16 palette[256] (Saturn RGB555), u16 map[cols*rows], u8 cells[n][64].
"""
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fonts  # noqa: E402
import skin as sk  # noqa: E402
from fonts import BOLD, SMALL, UI  # noqa: E402
from pixel import Canvas, save_rgb_png  # noqa: E402
from skin import PANEL, pal  # noqa: E402

W, H = 704, 480
VERSION = '0.1'

# ------------------------------------------------------------------ layout
# Exported to C as UI_<name>. X, Y: on screen; DX: from a deck's left edge.
# The outer 11 columns hold no content: CRTs may hide them.
L = dict(
    DECK_AX=11, DECK_BX=431, DECK_W=262,
    # top bar
    LED_Y=8, CPU_X=337, CPU_Y=8, CPU_W=40, OUT_X=402, OUT_Y=7, OUT_SEGS=20, CLOCK_X=489, CLOCK_Y=6,
    # effects
    FX_Y=22, FX_NAME_DX=35, FX_NAME_Y=27, FX_NAME_W=88, FX_NAME_H=15, FX_ON_Y=46, FX_ON_H=14,
    FX_KNOB_DX=139, FX_KNOB_STEP=44, FX_KNOB_Y=26, FX_LABEL_Y=52,
    # master tempo
    MASTER_X=316, MASTER_Y=27, MASTER_BTN_Y=46, MASTER_BTN_H=14, SYNC_LIGHT_X=295, SYNC_LIGHT_Y=54,
    # deck
    COVER_Y=71, COVER_SIZE=48, TEXT_DX=57, TEXT_W=118, TITLE_Y=71, ARTIST_Y=84, LABEL_Y=99, GENRE_Y=110,
    TIME_Y=71, BPM_Y=88, KEY_Y=106, READ_DX=183, READ_W=49, BADGE_DX=241, BADGE_Y=71, BADGE_W=21, BADGE_H=25,
    SYNC_Y=121, SYNC_H=14, SYNC_W=38, MST_DX=40, MST_W=42, PHASE_DX=86, PHASE_W=145,
    WAVE_W=232, WAVE_H=96, WAVE_Y=136, OVER_Y=236, OVER_H=18,
    TEMPO_DX=239, TEMPO_W=23, TEMPO_Y=126, TEMPO_H=123, TEMPO_TRAVEL=56,
    PLAY_Y=259, PLAY_H=16, PLAY_W=38, CUE_DX=40, CUP_DX=69, CUE_W=27,
    HOT_Y=278, HOT_H=14, HOT_W=31, HOT_STEP=33,
    # mixer
    MIXER_X=280, MIXER_W=144, KNOB_Y=70, KNOB_STEP=35, VU_Y=71, VU_SEGS=33,
    VOL_Y=181, VOL_H=107, VOL_TRAVEL=96, VOL_W=23,
    XFADE_X=313, XFADE_Y=297, XFADE_W=77, XFADE_H=17,
    # browser
    TREE_W=152, LIST_X=156, LIST_Y=350, LIST_W=526, ROW_H=14, SCROLL_X=685, SCROLL_W=6,
    THUMB_W=24, THUMB_H=13,
    STATUS_X=11, STATUS_Y=469, STATUS_W=560,
)
globals().update(L)
KNOB_XS = (286, 324, 357, 395)                            # left edges: GAIN/FLT A, EQ A, EQ B, GAIN/FLT B
KNOB_W, KNOB_FRAMES = 23, 65
VU_XS = (314, 386)
LED_NAMES, LED_XS = ['CART', 'DISC', 'SD'], [204, 240, 276]
LIST_COLS = [('', 4), ('#', 18), ('COVER', 38), ('BPM', 70), ('KEY', 108), ('TIME', 134), ('TITLE', 168),
             ('ARTIST', 318), ('LABEL', 432)]
DB_MARKS = [('0', 0), ('3', 40), ('6', 57), ('12', 80), ('24', 113), ('-', 140)]   # fader law in main.c: v * v / 200

cv = Canvas(W, H, pal, 'g0')


def loop_buttons():
    """(label, x from the deck's left edge, width)"""
    out, dx = [], 101
    for s, w, gap in [('IN', 22, 2), ('OUT', 26, 6), ('1/2', 20, 1), ('1', 12, 1), ('2', 12, 1), ('4', 12, 1),
                      ('8', 12, 1), ('16', 15, 1), ('32', 16, 0)]:
        out.append((s, dx, w))
        dx += w + gap
    assert dx == DECK_W, dx
    return out


# ------------------------------------------------------------------ panels
def top_bar():
    cv.rows(0, 0, W, ['g13', 'g12', 'g11', 'g11', 'g10', 'g10', 'g9', 'g9', 'g9', 'g8', 'g8', 'g8', 'g8', 'g7', 'g7',
                      'g7', 'g7', 'g6', 'g6', 'g6', 'g5', 'g1'])
    sk.emblem(cv, 26.5, 10.5)
    sk.wordmark(cv, 47, 5)
    sk.well(cv, 197, 3, 326, 15, around=8)
    for s, x in zip(LED_NAMES, LED_XS):
        sk.light(cv, x, LED_Y)
        sk.small(cv, x + 8, LED_Y, s)
    sk.small(cv, CPU_X - 19, LED_Y, 'CPU')
    sk.small(cv, OUT_X - 18, LED_Y, 'OUT')
    for x in (309, 382 - 4, 483):
        cv.rect(x, 5, 1, 11, 'g6')
    sk.small(cv, 692, 8, f'TWO DECK DJ SYSTEM  {VERSION}', 'g20', right=True)


def fx_panel(x, n):
    sk.plate(cv, x - (11 if n == 1 else 7), FX_Y, 280, 42)
    sk.text(cv, x, FX_Y + 7, 'FX', 'g27', BOLD)
    sk.text(cv, x + 17, FX_Y + 7, str(n), 'or7', BOLD)
    sk.small(cv, x, FX_Y + 24, 'DECK')
    sk.small(cv, x, FX_Y + 32, 'AB'[n - 1], 'g24')
    sk.well(cv, x + FX_NAME_DX, FX_NAME_Y, FX_NAME_W, FX_NAME_H)
    sk.icon(cv, x + FX_NAME_DX + 5, FX_NAME_Y + 4, 'left', 'or7')
    sk.icon(cv, x + FX_NAME_DX + FX_NAME_W - 9, FX_NAME_Y + 4, 'right', 'or7')
    sk.button(cv, x + FX_NAME_DX, FX_ON_Y, FX_NAME_W, FX_ON_H, 'OFF', on=PANEL)
    for i in range(3):
        sk.knob(cv, x + FX_KNOB_DX + i * FX_KNOB_STEP, FX_KNOB_Y, 0, arc='or', bipolar=False)


def master_panel():
    x = MIXER_X
    sk.plate(cv, x, FX_Y, MIXER_W, 42)
    sk.small(cv, x + 7, MASTER_Y + 4, 'BPM', center=21)
    sk.light(cv, SYNC_LIGHT_X, SYNC_LIGHT_Y)
    sk.small(cv, x + 7, SYNC_LIGHT_Y - 8, 'SYNC', center=21)
    sk.well(cv, MASTER_X - 4, MASTER_Y - 2, 70, 17)
    master_buttons(None)
    sk.knob(cv, KNOB_XS[3] - 3, FX_KNOB_Y - 1, 0.72, bipolar=False)
    sk.small(cv, KNOB_XS[3] - 3, FX_LABEL_Y, 'MAIN', center=23)


def master_buttons(lit):
    for i in (0, 1):
        sk.button(cv, MASTER_X - 4 + i * 36, MASTER_BTN_Y, 34, MASTER_BTN_H, 'AB'[i],
                  'cyan' if lit == i else 'off', on=PANEL)


def tempo_fader(x, pitch):
    """A tick for each per cent, long ones at 0, 4 and 8."""
    fx, cy = x + TEMPO_DX, TEMPO_Y + TEMPO_H // 2
    for i in range(-8, 9):
        long_ = i % 4 == 0
        c = 'or7' if i == 0 else 'g14' if long_ else 'g10'
        cv.rect(fx + (1 if long_ else 3), cy + 7 * i, 6 if long_ else 4, 1, c)
        cv.rect(fx + 16, cy + 7 * i, 6 if long_ else 4, 1, c)
    sk.slot(cv, fx + 10, TEMPO_Y, TEMPO_H, sk.DECK)
    sk.cap_v(cv, fx, cy - 5 + round(pitch * TEMPO_TRAVEL / 8))


def volume_fader(d, v):
    """v: 0 = full, 140 = off, as in main.c."""
    x, y = KNOB_XS[1 + d], VOL_Y
    sk.slot(cv, x + 10, y, VOL_H)
    cy = v * VOL_TRAVEL // 140
    cv.rect(x + 11, y + cy + 11, 1, max(0, VOL_H - cy - 13), 'cy7')
    sk.cap_v(cv, x, y + cy)


def crossfader(v):
    """v: 0 = all A, 32 = all B."""
    x, y = XFADE_X, XFADE_Y
    for i in range(-4, 5):
        n = 4 if i % 4 == 0 else 2
        cv.rect(x + 38 + i * 8, y + 1, 1, n, 'g14'); cv.rect(x + 38 + i * 8, y + 16 - n, 1, n, 'g14')
    cv.rect(x, y + 7, XFADE_W, 3, 'g1'); cv.rect(x + 1, y + 9, XFADE_W - 1, 1, 'g9')
    sk.cap_h(cv, x + v * 2, y)


def phase_meter(x, off=None):
    """off: pixels from the middle; None = nothing to compare with."""
    x, y, w = x + PHASE_DX, SYNC_Y + 1, PHASE_W
    c = w // 2
    if off is not None:
        lo, n = min(0, off) + c - 2, abs(off) + 5
        cv.rows(x + lo, y + 2, n, ['or_top'] + ['or7'] * 5 + ['or_lo'])
    cv.rect(x + c - w // 4, y + 3, 1, 5, 'g13'); cv.rect(x + c + w // 4, y + 3, 1, 5, 'g13')
    cv.rect(x + c, y + 1, 1, 9, 'g31')


def deck(x, n):
    x0, y0 = x - (11 if n == 0 else 7), 64
    sk.plate(cv, x0, y0, 280, 230, sk.DECK)
    sk.well(cv, x, COVER_Y, COVER_SIZE, COVER_SIZE, around=4)
    # phase meter
    sk.well(cv, x + PHASE_DX, SYNC_Y + 1, PHASE_W, SYNC_H - 3, around=4)
    # waveform and overview
    cv.frame(x - 1, WAVE_Y - 1, WAVE_W + 2, WAVE_H + 2, 'g0', 'g7')
    cv.rect(x, WAVE_Y, WAVE_W, WAVE_H, None)
    px = x + WAVE_W // 2
    cv.rect(px, WAVE_Y, 1, WAVE_H, 'red')
    for j in range(4):
        cv.rect(px - 3 + j, WAVE_Y + j, 7 - 2 * j, 1, 'red')
        cv.rect(px - 3 + j, WAVE_Y + WAVE_H - 1 - j, 7 - 2 * j, 1, 'red')
    sk.well(cv, x, OVER_Y, WAVE_W, OVER_H, 'wv_bg', around=4)
    # tempo fader: a tick for each per cent
    cx, cy = x + TEMPO_DX + TEMPO_W // 2, TEMPO_Y + TEMPO_H // 2
    cv.rect(cx - 2, TEMPO_Y - 3, 5, 1, 'g15')
    cv.rect(cx - 2, TEMPO_Y + TEMPO_H + 2, 5, 1, 'g15'); cv.rect(cx, TEMPO_Y + TEMPO_H, 1, 5, 'g15')
    assert cy - TEMPO_TRAVEL - 5 >= TEMPO_Y
    # everything at rest, until the Saturn has loaded a track
    tempo_fader(x, 0)
    phase_meter(x)
    badge(cv, x + BADGE_DX, BADGE_Y, 'AB'[n], False)
    sk.button(cv, x, SYNC_Y, SYNC_W, SYNC_H, 'SYNC')
    sk.button(cv, x + MST_DX, SYNC_Y, MST_W, SYNC_H, 'MASTER')
    play(cv, x, PLAY_Y, False)
    sk.button(cv, x + CUE_DX, PLAY_Y, CUE_W, PLAY_H, 'CUE')
    sk.button(cv, x + CUP_DX, PLAY_Y, CUE_W, PLAY_H, 'CUP')
    for s, dx, w in loop_buttons():
        sk.button(cv, x + dx, PLAY_Y, w, PLAY_H, s)
    for i in range(8):
        sk.button(cv, x + i * HOT_STEP, HOT_Y, HOT_W, HOT_H, str(i + 1), 'empty', left=True)


def badge(c, x, y, ch, on):
    if on:
        sk.button(c, x, y, BADGE_W, BADGE_H, style='orange')
    c.shape(x + 4, y + 4, 14, 16, fonts.letter(ch, 13, 15), 'g2' if on else 'g15')


def play(c, x, y, on):
    sk.button(c, x, y, PLAY_W, PLAY_H, style='green' if on else 'off')
    sk.play_icon(c, x + 15, y + 2, 'g1' if on else 'g25')


def mixer():
    x = MIXER_X
    sk.plate(cv, x, 64, MIXER_W, 230)
    cv.rect(351, 66, 1, 226, 'g3'); cv.rect(352, 66, 1, 226, 'g8')
    for i, (a, b) in enumerate([('GAIN', 'HI'), ('FLT', 'MID'), ('', 'LOW')]):
        ly = KNOB_Y + i * KNOB_STEP + 25
        for kx in (KNOB_XS[0], KNOB_XS[3]):
            if a:
                sk.small(cv, kx, ly, a, center=23)
        for kx in KNOB_XS[1:3]:
            sk.small(cv, kx - 3, ly, b, center=20)
            sk.light(cv, kx + 18, ly)
    for d, kx in enumerate((KNOB_XS[0], KNOB_XS[3])):
        y = KNOB_Y + 2 * KNOB_STEP
        sk.button(cv, kx, y + 1, 23, 20, on=sk.PANEL)
        sk.icon(cv, kx + 6, y + 5, 'phones', 'g23')
        sk.small(cv, kx, y + 25, 'CUE', center=23)
        sk.well(cv, VU_XS[d], VU_Y, 4, VU_SEGS * 3 - 1, 'g1')
        for i in range(VU_SEGS):
            cv.rect(VU_XS[d], VU_Y + i * 3, 4, 2, 'g4')
    sk.groove(cv, x + 4, 175, 66); sk.groove(cv, x + 75, 175, 65)
    # channel faders and what their positions mean, in dB
    for d in (0, 1):
        fx = KNOB_XS[1 + d]
        for s, v in DB_MARKS:
            ty = VOL_Y + 5 + v * VOL_TRAVEL // 140
            lx = fx - 6 if d == 0 else fx + VOL_W + 6
            cv.rect(fx - 4 if d == 0 else fx + VOL_W, ty, 4, 1, 'g14')
            if s == '-':                                      # silence: infinity
                cv.art(lx - 7 if d == 0 else lx, ty - 2, ['.##.##.', '#..#..#', '#..#..#', '.##.##.'], {'#': 'g15'})
            else:
                sk.small(cv, lx, ty - 2, s, 'g15', right=d == 0)
        sk.text(cv, KNOB_XS[3 * d] + (0 if d == 0 else 12), 183, 'dB', 'g12')
        volume_fader(d, 0)
    for kx in KNOB_XS:
        for i in range(2 if kx in (KNOB_XS[0], KNOB_XS[3]) else 3):
            sk.knob(cv, kx, KNOB_Y + i * KNOB_STEP, 0.5)


def xfade_strip():
    sk.plate(cv, 0, 294, W, 24)
    y = XFADE_Y
    crossfader(16)
    sk.text(cv, XFADE_X - 14, y + 4, 'A', 'g24', BOLD)
    sk.text(cv, XFADE_X + XFADE_W + 8, y + 4, 'B', 'g24', BOLD)
    # what the pad's buttons do
    x = 11
    for key, what in [('A', 'CUE/PLAY'), ('B', 'DECK'), ('C', 'CLICK'), ('L/R', 'NUDGE'), ('X', 'DEL CUE')]:
        w = max(9, fonts.width(SMALL, key) + 4)
        cv.rect(x + 1, y + 3, w - 2, 10, 'g13'); cv.rect(x, y + 4, w, 8, 'g13')
        sk.small(cv, x, y + 5, key, 'g2', center=w)
        x = sk.small(cv, x + w + 3, y + 5, what, 'g16') + 7
    sk.button(cv, 552, y + 1, 38, 15, 'SPLIT', on=sk.PANEL)
    sk.icon(cv, 606, y + 4, 'phones', 'g18')
    sk.small(cv, 647, y + 5, 'LEVEL', 'g17')
    sk.knob(cv, 623, y - 1, 0.6, size=19, bipolar=False)


TABS = [('Track Collection', 'disc'), ('Playlists', 'play'), ('History', 'clock'), ('Satiator SD', 'card')]
TAB_W = 102


def browser():
    y0, y1 = 318, 464
    # the tree
    cv.rect(0, y0, TREE_W, y1 - y0, 'g4')
    cv.rect(TREE_W - 1, y0, 1, y1 - y0, 'g0')
    sk.well(cv, 12, y0 + 4, 132, 13, around=4)
    sk.icon(cv, 16, y0 + 6, 'search', 'g17')
    sk.text(cv, 28, y0 + 6, 'Search', 'g12')
    for i, (name, ic) in enumerate([TABS[0], ('All Tracks', 'list')] + TABS[1:]):
        y = y0 + 22 + i * ROW_H
        on = i == 0
        if on:
            sk_bar(11, y, 134)
        depth = 1 if i == 1 else 0
        if i != 1:
            sk.icon(cv, 15 if on else 16, y + 5 if on else y + 4, 'open' if on else 'shut', 'g27' if on else 'g12')
        ix = 26 + depth * 10
        sk.icon(cv, ix, y + (4 if ic == 'list' else 3), ic, 'g29' if on else 'g17')
        sk.text(cv, ix + 14, y + 3, name, 'g31' if on else 'g22', BOLD if on else UI)
    # favourites
    cv.rect(TREE_W, y0, W - TREE_W, 19, 'g5')
    cv.rect(TREE_W, y0 + 18, W - TREE_W, 1, 'g1')
    for i, (name, ic) in enumerate(TABS):
        x = LIST_X + i * TAB_W
        if i == 0:
            sk_bar(x, y0 + 2, TAB_W + 12, 16)
        x += 12 if i else 0
        sk.icon(cv, x + 5, y0 + 5, ic, 'g29' if i == 0 else 'g17')
        sk.text(cv, x + 18, y0 + 5, name, 'g31' if i == 0 else 'g22', BOLD if i == 0 else UI)
    # column heads
    cv.rows(TREE_W, y0 + 19, W - TREE_W, ['g9'] + ['g7'] * 5 + ['g6'] * 6 + ['g1'])
    for i, (name, dx) in enumerate(LIST_COLS):
        sk.small(cv, LIST_X + dx, y0 + 22, name, 'g18')
        if i:
            cv.rect(LIST_X + dx - 5, y0 + 20, 1, 11, 'g3'); cv.rect(LIST_X + dx - 4, y0 + 20, 1, 11, 'g9')
    cv.rect(TREE_W, LIST_Y, W - TREE_W, y1 - LIST_Y, 'g3')
    for r in range(8):
        list_row_bg(cv, LIST_X, LIST_Y + r * ROW_H, r)
    # status bar
    cv.rows(0, y1, W, ['g0', 'g9'] + ['g6'] * 14)
    sk.small(cv, 692, STATUS_Y, 'KRETSA', 'or7', right=True)


def sk_bar(x, y, w, h=ROW_H):
    """The selection bar."""
    cv.rect(x, y, w, h, 'sel')
    cv.rect(x, y, w, 1, 'sel_hi'); cv.rect(x, y + h - 1, w, 1, 'sel_lo')


def list_row_bg(c, x, y, row, sel=False):
    if sel:
        c.rect(x, y, LIST_W, ROW_H, 'sel'); c.rect(x, y, LIST_W, 1, 'sel_hi'); c.rect(x, y + ROW_H - 1, LIST_W, 1, 'sel_lo')
        return
    c.rect(x, y, LIST_W, ROW_H, 'g4' if row & 1 else 'g3')
    for _, dx in LIST_COLS[1:]:
        c.rect(x + dx - 5, y, 1, ROW_H, 'g2')


def static_panels():
    top_bar()
    fx_panel(DECK_AX, 1); master_panel(); fx_panel(DECK_BX, 2)
    deck(DECK_AX, 0); mixer(); deck(DECK_BX, 1)
    xfade_strip()
    browser()


def later_controls():
    """Everything on the panels that looks clickable but isn't drawn by src/ui.c:
    (name, x, y, w, h). The cursor highlights these; clicking says 'not yet'."""
    ky = KNOB_Y + 2 * KNOB_STEP
    out = [('Headphone cue', KNOB_XS[0], ky + 1, 23, 20), ('Headphone cue', KNOB_XS[3], ky + 1, 23, 20),
           ('Master volume', KNOB_XS[3] - 3, FX_KNOB_Y - 1, 23, 23), ('Headphone split', 552, XFADE_Y + 1, 38, 15),
           ('Headphone volume', 623, XFADE_Y - 1, 19, 19), ('Search', 11, 321, 134, 15)]
    for i, (name, _) in enumerate(TABS[1:], 1):
        name = {'Satiator SD': 'The SD card'}.get(name, name)
        out.append((name, LIST_X + i * TAB_W + 12, 320, TAB_W - 8, 16))
        out.append((name, 11, 318 + 22 + (i + 1) * ROW_H, 134, ROW_H))
    return out


# ------------------------------------------------------------------ sprites
def sprites():
    """name -> (w, h, frames). What src/ui.c can't draw from plain rectangles."""
    pic = sk.picture
    out = {}
    for name, bipolar, arc in (('knob_eq', True, 'cy'), ('knob_flt', True, 'or'), ('knob_fx', False, 'or')):
        out[name] = (KNOB_W, KNOB_W, [pic(KNOB_W, KNOB_W, lambda c, i=i: sk.knob(
            c, 0, 0, i / (KNOB_FRAMES - 1), bipolar=bipolar, arc=arc)) for i in range(KNOB_FRAMES)])
    for name, w, h, r, col, on in (('digit', 7, 11, 3, 'g28', sk.DECK), ('digit_big', 9, 14, 3.5, 'cy_hi', sk.WELL)):
        out[name] = (w, h, [pic(w, h, lambda c, ch=ch: sk.number(c, 0, 0, ch, col, w, h, r), on) for ch in '0123456789- '])
        out[name + '_dot'] = (2, h, [pic(2, h, lambda c, ch=ch: sk.number(c, 0, 0, ch, col, w, h, r), on) for ch in '.:'])
    out['badge'] = (BADGE_W, BADGE_H, [pic(BADGE_W, BADGE_H, lambda c, ch=ch, on=on: badge(c, 0, 0, ch, on), sk.DECK)
                                       for ch in 'AB' for on in (False, True)])
    out['play'] = (PLAY_W, PLAY_H, [pic(PLAY_W, PLAY_H, lambda c, on=on: play(c, 0, 0, on), sk.DECK)
                                    for on in (False, True)])
    out['cap_v'] = (23, 11, [pic(23, 11, lambda c: sk.cap_v(c, 0, 0))])
    out['cap_h'] = (13, 17, [pic(13, 17, lambda c: sk.cap_h(c, 0, 0))])
    out['light'] = (5, 5, [pic(5, 5, lambda c, col=col: sk.light(c, 0, 0, col), on)
                           for on, col in ((sk.WELL, None), (sk.WELL, 'gn'), (sk.PANEL, None), (sk.PANEL, 'cy7'))])
    return out


# ------------------------------------------------------------------ output
def rgb555(c):
    r, g, b = c
    return 0x8000 | (b >> 3) << 10 | (g >> 3) << 5 | (r >> 3)


def font_c(name, font, rows):
    out = [f'static const ui_glyph_t {name}[96] = {{']
    for code in range(0x20, 0x80):
        g = fonts.glyph(font, '·' if code == 0x7F else chr(code))
        if g is None:
            continue
        bits = [sum(0x8000 >> i for i, b in enumerate(r) if b == '#') for r in g]
        out.append(f'        [{code - 0x20}] = {{ {len(g[0])}, {{ ' + ', '.join(f'0x{b:04X}' for b in bits[:rows]) + ' } },')
    return '\n'.join(out + ['};'])


def header():
    h = ['/* Generated by tools/mockup/build_ui.py. Do not edit. */',
         '#ifndef KRETSA_UI_GEN_H', '#define KRETSA_UI_GEN_H', '#include <stdint.h>', '']
    h.append('enum ui_color {')
    h += [f'        C_{name.upper()} = {i},' for name, i in sorted(pal.names.items(), key=lambda kv: kv[1])]
    h += ['};', '']
    h += [f'#define UI_{k} {v}' for k, v in L.items()]

    def table(ctype, name, vals):
        vals = list(vals)
        return f'static const {ctype} {name}[{len(vals)}] = {{ ' + ', '.join(map(str, vals)) + ' };'
    h += ['', table('uint16_t', 'ui_led_x', LED_XS), table('uint16_t', 'ui_list_col', [LIST_X + dx for _, dx in LIST_COLS]),
          table('uint16_t', 'ui_knob_x', KNOB_XS), table('uint16_t', 'ui_vu_x', VU_XS),
          'static const struct { const char *name; uint8_t x, w; } ui_loop_button[9] = { '
          + ', '.join(f'{{ "{s}", {dx}, {bw} }}' for s, dx, bw in loop_buttons()) + ' };']
    h += ['', 'enum button_style { ' + ', '.join('B_' + n.upper() for n in sk.BUTTONS) + ' };',
          'static const struct { uint8_t edge, hi, body[5], ink; } ui_button_style[] = {']
    for edge, hi, body, ink in sk.BUTTONS.values():
        h.append(f'        {{ {pal[edge]}, {pal[hi]}, {{ ' + ', '.join(str(pal[b]) for b in body) + f' }}, {pal[ink]} }},')
    later = later_controls()
    h += ['};', '', '/* Drawn on the panels, not implemented yet */',
          f'static const struct {{ const char *name; int16_t x, y, w, h; }} ui_later[{len(later)}] = {{']
    h += [f'        {{ "{n}", {x}, {y}, {w}, {ht} }},' for n, x, y, w, ht in later]
    h += ['};', '']
    for name, (w, ht, frames) in sprites().items():
        up = name.upper()
        h += [f'#define SPR_{up}_W {w}', f'#define SPR_{up}_H {ht}', f'#define SPR_{up}_N {len(frames)}',
              f'static const uint8_t spr_{name}[SPR_{up}_N][SPR_{up}_W * SPR_{up}_H] = {{']
        h += ['        { ' + ','.join(map(str, f)) + ' },' for f in frames] + ['};']
    h += ['', '/* Bitmap fonts, ASCII 0x20-0x7F (0x7F = middle dot), MSB = leftmost pixel; w = 0: none */',
          f'typedef struct {{ uint8_t w; uint16_t row[{fonts.UI_ROWS}]; }} ui_glyph_t;']
    for name, font, r in (('font_ui', UI, fonts.UI_ROWS), ('font_bold', BOLD, fonts.UI_ROWS),
                          ('font_small', SMALL, fonts.SMALL_ROWS)):
        h += [font_c(name, font, r), '']
    h.append('#endif')
    return '\n'.join(h) + '\n'


def main():
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    static_panels()
    px = cv.indices()
    cols, rows = W // 8, H // 8
    cells, index, cmap = [], {}, []
    for cy in range(rows):
        for cx in range(cols):
            c = b''.join(px[(cy * 8 + y) * W + cx * 8:(cy * 8 + y) * W + cx * 8 + 8] for y in range(8))
            if c not in index:
                index[c] = len(cells)
                cells.append(c)
            cmap.append(index[c])
    colors = [rgb555(c) for c in pal.colors]
    colors += [0x8000] * (256 - len(colors))
    with open(out / 'UI.BIN', 'wb') as f:
        f.write(struct.pack('>4s4H', b'KUI1', len(cells), cols, rows, 0))
        f.write(struct.pack('>256H', *colors))
        f.write(struct.pack(f'>{len(cmap)}H', *cmap))
        f.write(b''.join(cells))
    (out / 'ui_gen.h').write_text(header(), 'utf-8', newline='\n')
    save_rgb_png(out / 'ui-static.png', W, H, cv.saturn())
    size = (out / 'UI.BIN').stat().st_size
    assert size <= 0x18000, f'UI.BIN is {size} bytes; its buffer in main.c is 96 KB'
    print(f'UI.BIN: {len(cells)} unique cells of {cols * rows}, {size} bytes, {sk.UI_COLORS} colours')


if __name__ == '__main__':
    main()
