/*
 * Kretsa UI: see ui.h for the layers. Everything it looks like (positions,
 * colours, sprites, fonts) comes from ui_gen.h, made by tools/mockup.
 */
#include <yaul.h>

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "dsp.h"
#include "ui.h"
#include "ui_gen.h"

/* ------------------------------------------------------------------ VRAM
 * A0/A1/B0  panel cells, one per screen cell, then the waveform cells
 * B1        pattern name tables, back screen colour
 * In hi-res each bank has 4 access slots per 8 dots; the cycle patterns in
 * ui_init() give every layer what it needs and leave the CPU one in bank A. */
#define VRAM            0x25E00000UL
#define CRAM            ((volatile uint16_t *)0x25F00000UL)
#define COLS            88
#define ROWS            60
#define WAVE_COLS       64                      /* cells: 512 pixels */
#define WAVE_ROWS       12                      /* cells: 96 lines */
#define WAVE_CHR(deck)  (VRAM + 0x52800 + (deck) * (WAVE_COLS * WAVE_ROWS * 32))
#define PND_PANEL       (VRAM + 0x60000)
#define PND_WAVE(deck)  (VRAM + 0x68000 + (deck) * 0x4000)
#define PND_CURSOR      (VRAM + 0x70000)        /* then a blank page */
#define SPARE_CELLS     (VRAM + 0x5F800)        /* 2 KB left over in B0 */
#define BACK_COLOR      (VRAM + 0x7FFFE)


#define WAVE_W          UI_WAVE_W
#define WAVE_H          UI_WAVE_H
#define FRAMES_PER_COL  441                     /* waveform column = 10 ms */

#define PAL_WAVE        768                     /* CRAM: 0-255 panels, 256/512 covers */
#define PAL_CURSOR      784
#define PAL_THUMBS      128                     /* 16 for each row of the list */

#define PANEL           C_G6                    /* backgrounds: mixer and effects, ... */
#define DECK            C_G4                    /* ... decks, ... */
#define WELL            C_G2                    /* ... displays */

_Static_assert(UI_WAVE_Y % 8 == 0 && UI_WAVE_H == WAVE_ROWS * 8, "waveform rows are whole cells");
_Static_assert(UI_LIST_ROWS * UI_ROW_H + UI_LIST_Y <= 464, "the list ends above the status bar");
_Static_assert(SPR_CAP_V_H == UI_CAP, "fader travel in main.c");
_Static_assert(UI_COVER_BYTES == 256 + UI_COVER_SIZE * UI_COVER_SIZE, "covers");
_Static_assert(UI_THUMB_BYTES == 32 + UI_THUMB_W * UI_THUMB_H / 2, "thumbnails");

static const uint16_t deck_x[2] = { UI_DECK_AX, UI_DECK_BX };

static const char *const key_names[24] = {
        "C", "Db", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B",
        "Cm", "C#m", "Dm", "Ebm", "Em", "Fm", "F#m", "Gm", "G#m", "Am", "Bbm", "Bm"
};

/* ------------------------------------------------------------------ surface
 * Everything is composed in work RAM, then copied, so nothing flickers. */
static uint8_t surf[8192] __aligned(4);
static int32_t sw, sh;

static inline uint8_t *panel_px(int32_t x, int32_t y)
{
        return (uint8_t *)(VRAM + (uint32_t)((y >> 3) * COLS + (x >> 3)) * 64 + (y & 7) * 8 + (x & 7));
}

static void s_begin(int32_t w, int32_t h, uint8_t bg)
{
        sw = w;
        sh = h;
        memset(surf, bg, (size_t)(w * h));
}

static void s_rect(int32_t x, int32_t y, int32_t w, int32_t h, uint8_t c)
{
        if (x < 0) { w += x; x = 0; }
        if (y < 0) { h += y; y = 0; }
        if (w > sw - x) w = sw - x;
        if (h > sh - y) h = sh - y;
        if (w <= 0) return;
        for (; h > 0; h--, y++) memset(&surf[y * sw + x], c, (size_t)w);
}

static void s_frame(int32_t x, int32_t y, int32_t w, int32_t h, uint8_t tl, uint8_t br)
{
        s_rect(x, y, w, 1, tl);
        s_rect(x, y, 1, h, tl);
        s_rect(x, y + h - 1, w, 1, br);
        s_rect(x + w - 1, y, 1, h, br);
}

/* A picture from ui_gen.h, all of it opaque */
static void s_put(int32_t x, int32_t y, const uint8_t *px, int32_t w, int32_t h)
{
        for (; h > 0; h--, y++, px += w) memcpy(&surf[y * sw + x], px, (size_t)w);
}

/* The hover outline is drawn over whatever is there, and the pixels under it
 * kept in out_save. Anything redrawn beneath it meanwhile goes to out_save
 * too, so the outline neither flickers nor leaves marks. */
static struct { int32_t x, y, w, h; } box;      /* w = 0: no outline */
static uint8_t out_save[1200];

/* Index into out_save of a point inside the outline's box, -1 if not on it. */
static inline int32_t outline_index(int32_t px, int32_t py)
{
        const int32_t x = px - box.x, y = py - box.y;
        if (y == 0) return x;
        if (y == box.h - 1) return box.w + x;
        if (x == 0) return 2 * box.w + 2 * y;
        if (x == box.w - 1) return 2 * box.w + 2 * y + 1;
        return -1;
}

static void outline_paint(uint8_t mode, uint8_t c)      /* 0 restore, 1 save and draw, 2 draw */
{
        for (int32_t y = 0; y < box.h; y++) {
                const bool edge = y == 0 || y == box.h - 1;
                for (int32_t x = 0; x < box.w; x += edge ? 1 : box.w - 1) {
                        volatile uint8_t *p = panel_px(box.x + x, box.y + y);
                        uint8_t *save = &out_save[outline_index(box.x + x, box.y + y)];
                        if (mode == 1) *save = *p;
                        *p = (mode == 0) ? *save : c;
                }
        }
}

static void outline_set(const ui_control_t *ctl, bool pressed)
{
        static const ui_control_t *shown;
        static bool shown_pressed;
        const uint8_t c = pressed ? C_OR7 : C_G31;

        if (ctl == shown && pressed == shown_pressed) return;
        if (ctl == shown) {
                if (shown != NULL) outline_paint(2, c);
        } else {
                if (shown != NULL) outline_paint(0, 0);
                box.w = 0;
                if (ctl != NULL) {
                        box.x = ctl->x; box.y = ctl->y; box.w = ctl->w; box.h = ctl->h;
                        if (ctl->action == UI_FX_NAME) {          /* round both halves, not through the name */
                                box.x = deck_x[ctl->deck] + UI_FX_NAME_DX - 1;
                                box.w = UI_FX_NAME_W + 2;
                        }
                        assert(2 * (box.w + box.h) <= (int32_t)sizeof(out_save));
                        outline_paint(1, c);
                }
        }
        shown = ctl;
        shown_pressed = pressed;
}

static void s_show(int32_t x, int32_t y)
{
        const uint8_t *s = surf;

        if (box.w != 0 && x < box.x + box.w && x + sw > box.x && y < box.y + box.h && y + sh > box.y) {
                for (int32_t j = y; j < y + sh; j++) {
                        for (int32_t i = x; i < x + sw; i++, s++) {
                                const bool in = i >= box.x && i < box.x + box.w && j >= box.y && j < box.y + box.h;
                                const int32_t k = in ? outline_index(i, j) : -1;
                                if (k >= 0) out_save[k] = *s;
                                else *(volatile uint8_t *)panel_px(i, j) = *s;
                        }
                }
                return;
        }
        for (int32_t j = 0; j < sh; j++) {
                int32_t i = 0;
                while (i < sw) {
                        uint8_t *d = panel_px(x + i, y + j);
                        if (((x + i) & 3) == 0 && sw - i >= 4) {
                                *(volatile uint32_t *)d = ((uint32_t)s[0] << 24) | ((uint32_t)s[1] << 16) |
                                    ((uint32_t)s[2] << 8) | s[3];
                                i += 4;
                                s += 4;
                        } else {
                                *(volatile uint8_t *)d = *s++;
                                i++;
                        }
                }
        }
}

/* ------------------------------------------------------------------ text */
typedef struct { const ui_glyph_t *glyph; uint8_t rows, cap, space; bool upper; } font_t;
static const font_t TEXT  = { font_ui, 10, 8, 4, false };
static const font_t BOLD  = { font_bold, 10, 8, 4, false };
static const font_t SMALL = { font_small, 7, 6, 3, true };
#define DOT "\x7f"                              /* middle dot */

static const ui_glyph_t *glyph(const font_t *f, char ch)
{
        uint8_t c = (uint8_t)ch;
        if (f->upper && c >= 'a' && c <= 'z') c -= 32;
        return &f->glyph[(c >= 0x20 && c < 0x80) ? c - 0x20 : 0];
}

static int32_t text_width(const font_t *f, const char *s)
{
        int32_t w = 0;
        for (; *s != '\0'; s++) {
                const uint8_t gw = glyph(f, *s)->w;
                w += gw ? gw + 1 : f->space;
        }
        return (w > 0) ? w - 1 : 0;
}

static void s_text(const font_t *f, int32_t x, int32_t y, const char *s, uint8_t c)
{
        for (; *s != '\0'; s++) {
                const ui_glyph_t *g = glyph(f, *s);
                if (g->w == 0) {
                        x += f->space;
                        continue;
                }
                for (int32_t j = 0; j < f->rows && y + j < sh; j++) {
                        const uint16_t bits = g->row[j];
                        for (int32_t i = 0; bits != 0 && i < g->w; i++) {
                                if ((bits & (0x8000 >> i)) && x + i >= 0 && x + i < sw) {
                                        surf[(y + j) * sw + x + i] = c;
                                }
                        }
                }
                x += g->w + 1;
                if (x >= sw) return;
        }
}

static void s_text_right(const font_t *f, int32_t xr, int32_t y, const char *s, uint8_t c)
{
        s_text(f, xr - text_width(f, s), y, s, c);
}

/* As s_text, dropping letters that don't fit in w pixels. */
static void s_text_fit(const font_t *f, int32_t x, int32_t y, const char *s, uint8_t c, int32_t w)
{
        char t[49];
        size_t n = strnlen(s, sizeof(t) - 1);
        memcpy(t, s, n);
        t[n] = '\0';
        while (n > 0 && text_width(f, t) > w) t[--n] = '\0';
        s_text(f, x, y, t, c);
}

static void label(const font_t *f, int32_t x, int32_t y, int32_t w, const char *s, uint8_t c, uint8_t bg)
{
        s_begin(w, f->rows, bg);
        s_text_fit(f, 0, 0, s, c, w);
        s_show(x, y);
}

static void label_right(const font_t *f, int32_t xr, int32_t y, int32_t w, const char *s, uint8_t c, uint8_t bg)
{
        s_begin(w, f->rows, bg);
        s_text(f, w - text_width(f, s), 0, s, c);
        s_show(xr - w, y);
}

/* True (and remembers s) if s differs from the cached text. */
static bool changed(char *cache, size_t size, const char *s)
{
        if (strncmp(cache, s, size - 1) == 0) {
                return false;
        }
        strncpy(cache, s, size - 1);
        cache[size - 1] = '\0';
        return true;
}

/* ------------------------------------------------------------------ widgets */
static void sprite(int32_t x, int32_t y, const uint8_t *px, int32_t w, int32_t h)
{
        s_begin(w, h, 0);
        s_put(0, 0, px, w, h);
        s_show(x, y);
}

/* Antialiased readout; redraws only the characters that changed. */
static void numerals(int32_t x, int32_t y, const char *s, char *cache, bool big)
{
        const int32_t h = big ? SPR_DIGIT_BIG_H : SPR_DIGIT_H;

        for (; *s != '\0'; s++, cache++) {
                const bool dot = *s == '.' || *s == ':';
                const int32_t w = dot ? SPR_DIGIT_DOT_W : big ? SPR_DIGIT_BIG_W : SPR_DIGIT_W;
                if (*s != *cache) {
                        *cache = *s;
                        const uint32_t k = dot ? *s == ':' : (*s >= '0' && *s <= '9') ? (uint32_t)(*s - '0') : *s == '-' ? 10 : 11;
                        sprite(x, y, dot ? (big ? spr_digit_big_dot[k] : spr_digit_dot[k])
                            : (big ? spr_digit_big[k] : spr_digit[k]), w, h);
                }
                x += w + 2;
        }
}

/* skin.py has the same routine. bg: the panel it sits on, a grey. */
static void s_button(int32_t w, int32_t h, enum button_style st, uint8_t bg)
{
        const uint8_t edge = ui_button_style[st].edge;

        s_begin(w, h, bg);
        s_rect(1, 0, w - 2, 1, edge);
        s_rect(0, 1, w, h - 3, edge);
        s_rect(1, h - 2, w - 2, 1, edge);
        s_rect(1, h - 1, w - 2, 1, bg + 2);        /* light on the panel below it */
        s_rect(1, 1, w - 2, 1, ui_button_style[st].hi);
        for (int32_t j = 2; j < h - 2; j++) {
                s_rect(1, j, w - 2, 1, ui_button_style[st].body[(j - 2) * 5 / (h - 4)]);
        }
}

static void button(int32_t x, int32_t y, int32_t w, int32_t h, const char *s, enum button_style st, uint8_t bg)
{
        s_button(w, h, st, bg);
        s_text(&SMALL, (w - text_width(&SMALL, s)) / 2, (h - SMALL.cap) / 2, s, ui_button_style[st].ink);
        s_show(x, y);
}

enum { LIGHT_OFF, LIGHT_GREEN, LIGHT_OFF_PANEL, LIGHT_CYAN };

static void light(int32_t x, int32_t y, uint32_t which)
{
        sprite(x, y, spr_light[which], SPR_LIGHT_W, SPR_LIGHT_H);
}

/* What a vertical fader runs in */
static void s_slot(int32_t x, int32_t h, uint8_t bg)
{
        s_rect(x, 0, 3, h, C_G1);
        s_rect(x + 2, 1, 1, h - 1, bg + 3);
        s_rect(x, h - 1, 3, 1, bg + 3);
}

/* ------------------------------------------------------------------ deck */
typedef struct {
        const trackdb_record_t *track;
        const uint8_t *overview, *cols;         /* (level, low) byte pairs */
        uint32_t ncols, nover;
        uint32_t fpb_x256;                      /* frames per beat, 24.8 */
        int32_t strip_lo, strip_hi;             /* 8-column strips drawn in the ring */
        int32_t play_px;
        uint32_t title_w, title_t;
        char time[8], bpm[8], pitch[8];
        int16_t fader, phase;
        int8_t playing, synced, master, focused, vu;
        bool loop_on;                           /* as drawn */
        uint32_t loop_start, loop_end;
        int8_t loop_lit[9];
} deck_ui_t;

static deck_ui_t dui[2];
/* Scroll positions for the next VBlank; see ui_vblank(). */
static struct { uint16_t wave_x[2], cursor_x, cursor_y; } scroll;
static volatile bool scroll_ready;
static bool new_frame;                          /* the next field starts a frame */

/* waveform layer colours (4-bit) */
enum { W_BG = 1, W_GRID, W_BAR, W_LOW, W_MID, W_HIGH, W_EDGE, W_LOOPBG, W_LOOP, W_WHITE, W_CUE, W_INK };
static const uint8_t wave_pal[] = {
        C_HOLE, C_WV_BG, C_WV_GRID, C_WV_BAR, C_WV_LOW, C_WV_MID, C_WV_HIGH, C_WV_EDGE,
        C_WV_LOOP, C_GN, C_G28, C_CY7, C_G1
};

/* A waveform column is three nested bands: everything, middle, high. The more
 * of the sound is above the bass, the taller the bright core. */
typedef struct { uint32_t all, mid, high; } bands_t;

static inline bands_t bands(uint32_t level, uint32_t low, uint32_t half)
{
        const uint32_t full = level * 11 / 10, high = full > low ? full - low : 0;
        bands_t b = { .all = (level * half + 127) / 255, .high = (high * half + 127) / 255 };
        b.mid = high * 6 > level ? b.all * 5 >> 3 : b.all * 3 >> 3;
        if (b.high > b.all) b.high = b.all;
        return b;
}

/* Draw 8 columns (one cell wide) of a deck's waveform into its ring. */
static void wave_strip(uint8_t deck, int32_t strip)
{
        const deck_ui_t *u = &dui[deck];
        const trackdb_record_t *t = u->track;
        static uint8_t col[8][WAVE_ROWS * 8];
        volatile uint32_t *out = (volatile uint32_t *)(WAVE_CHR(deck) +
            (uint32_t)(strip & (WAVE_COLS - 1)) * WAVE_ROWS * 32);

        for (int32_t i = 0; i < 8; i++) {
                const int32_t c = strip * 8 + i;
                const int32_t f0 = c * FRAMES_PER_COL;
                uint8_t bg = W_BG;

                for (uint32_t k = 0; k < t->cue_count; k++) {
                        const trackdb_cue_t *q = &t->cues[k];
                        if (q->type == CUE_TYPE_LOOP && f0 >= (int32_t)q->start_frame &&
                            f0 < (int32_t)(q->start_frame + q->length_frames)) {
                                bg = W_LOOPBG;
                        }
                }
                /* the running loop: green, with solid edges */
                const int32_t ls = (int32_t)(u->loop_start / FRAMES_PER_COL), le = (int32_t)(u->loop_end / FRAMES_PER_COL);
                const bool in_loop = u->loop_on && c >= ls && c < le;
                if (in_loop) bg = W_LOOPBG;
                if (u->fpb_x256 != 0 && c >= 0 && (uint32_t)f0 < t->frames) {
                        /* does a beat fall inside this column? */
                        const int32_t rel = f0 - t->grid_frame;
                        const int64_t fpb = u->fpb_x256;
                        const int64_t n = ((int64_t)(rel + FRAMES_PER_COL - 1) * 256 + (int64_t)64 * fpb * 64) / fpb - 64 * 64;
                        const int32_t beat_at = (int32_t)((n * fpb) >> 8);
                        if (beat_at >= rel && beat_at < rel + FRAMES_PER_COL) {
                                bg = ((n & 3) == 0) ? W_BAR : W_GRID;
                        }
                }
                memset(col[i], bg, sizeof(col[i]));


                if (c >= 0 && (uint32_t)c < u->ncols) {
                        const uint32_t mid = WAVE_H / 2;
                        const bands_t b = bands(u->cols[2 * c], u->cols[2 * c + 1], mid - 3);
                        memset(&col[i][mid - b.all - 1], W_EDGE, 2 * b.all + 2);
                        memset(&col[i][mid - b.all], W_LOW, 2 * b.all);
                        memset(&col[i][mid - b.mid], W_MID, 2 * b.mid);
                        memset(&col[i][mid - b.high], W_HIGH, 2 * b.high);
                }
                if (u->loop_on && (c == ls || c == le)) memset(col[i], W_LOOP, WAVE_H);
                else if (in_loop) {
                        memset(col[i], W_LOOP, 2);
                        memset(&col[i][WAVE_H - 2], W_LOOP, 2);
                }
        }

        /* cue and loop markers: a line, and a numbered flag at the start */
        for (uint32_t k = 0; k < t->cue_count; k++) {
                const trackdb_cue_t *q = &t->cues[k];
                if (q->hotcue < 0) continue;
                const uint8_t mc = q->type == CUE_TYPE_LOOP ? W_LOOP : q->type == CUE_TYPE_GRID ? W_WHITE : W_CUE;
                const int32_t at = (int32_t)(q->start_frame / FRAMES_PER_COL) - strip * 8;
                const int32_t end = at + (int32_t)(q->length_frames / FRAMES_PER_COL);
                const ui_glyph_t *g = glyph(&SMALL, (char)('1' + q->hotcue));
                const int32_t inset = (9 - g->w) / 2;
                for (int32_t i = 0; i < 8; i++) {
                        if (i == at || (q->type == CUE_TYPE_LOOP && i == end)) {
                                memset(col[i], mc, WAVE_H);
                        }
                        const int32_t fx = i - at;
                        if (fx >= 0 && fx < 9) {
                                memset(col[i], mc, fx < 8 ? 10 : 9);
                                for (int32_t j = 0; j < 6 && fx >= inset; j++) {
                                        if (g->row[j] & (0x8000 >> (fx - inset))) col[i][2 + j] = W_INK;
                                }
                        }
                }
        }

        for (uint32_t y = 0; y < WAVE_ROWS * 8; y++) {
                uint32_t w = 0;
                for (uint32_t i = 0; i < 8; i++) w = (w << 4) | col[i][y];
                *out++ = w;
        }
}

static void wave_update(uint8_t deck, uint32_t pos)
{
        deck_ui_t *u = &dui[deck];
        const int32_t left = (int32_t)(pos / FRAMES_PER_COL) - WAVE_W / 2;
        const int32_t lo = left >> 3, hi = (left + WAVE_W - 1) >> 3;

        /* Ring already holds strips [strip_lo, strip_hi]; extend, or restart
         * after a jump. A little is drawn ahead each frame. */
        if (u->strip_lo > u->strip_hi || hi < u->strip_lo - 1 || lo > u->strip_hi + 1) {
                u->strip_lo = lo;
                u->strip_hi = lo - 1;
        }
        /* Going backwards (scrubbing, loops): extend it on the left */
        for (uint32_t n = 0; u->strip_lo > lo && n < 10; n++) {
                wave_strip(deck, --u->strip_lo);
                if (u->strip_hi - u->strip_lo >= WAVE_COLS) u->strip_hi--;
        }
        /* A new waveform fills in over a few frames rather than holding one up */
        for (uint32_t n = 0; u->strip_hi < hi && n < 10; n++) wave_strip(deck, ++u->strip_hi);
        if (u->strip_hi < hi + 8) wave_strip(deck, ++u->strip_hi);
        if (u->strip_hi - u->strip_lo >= WAVE_COLS) u->strip_lo = u->strip_hi - WAVE_COLS + 1;

        /* Move once per frame, not per field: with the two fields at different
         * positions, the edges comb on displays that weave them together. */
        if (!new_frame) return;
        const int32_t sx = (left - deck_x[deck]) & (WAVE_COLS * 8 - 1);
        scroll.wave_x[deck] = (uint16_t)sx;
}

static void overview_draw(uint8_t deck, int32_t from, int32_t to)
{
        const deck_ui_t *u = &dui[deck];
        const trackdb_record_t *t = u->track;
        const int32_t h = UI_OVER_H, mid = h / 2;

        if (from < 0) from = 0;
        if (to > WAVE_W) to = WAVE_W;
        if (from >= to) return;
        s_begin(to - from, h, C_WV_BG);
        for (int32_t px = from; px < to; px++) {
                const uint32_t n = (uint32_t)px * u->nover / WAVE_W;
                bands_t b = { 0, 0, 0 };
                if (u->nover != 0) b = bands(u->overview[2 * n], u->overview[2 * n + 1], (uint32_t)mid - 1);
                if (b.all < 1) b.all = 1;
                const bool played = px < u->play_px;
                s_rect(px - from, mid - (int32_t)b.all, 1, 2 * (int32_t)b.all, played ? C_OV_LOW : C_WV_LOW);
                s_rect(px - from, mid - (int32_t)b.high, 1, 2 * (int32_t)b.high, played ? C_OV_HIGH : C_WV_HIGH);
        }
        for (uint32_t k = 0; k < t->cue_count; k++) {
                const trackdb_cue_t *q = &t->cues[k];
                const int32_t cx = (int32_t)((uint64_t)q->start_frame * WAVE_W / t->frames) - from;
                if (q->type == CUE_TYPE_LOOP) {
                        const int32_t w = (int32_t)((uint64_t)q->length_frames * WAVE_W / t->frames);
                        s_rect(cx, 0, w < 2 ? 2 : w, 2, C_GN);
                } else if (q->hotcue >= 0) {
                        s_rect(cx, 0, 1, h, q->type == CUE_TYPE_GRID ? C_G28 : C_CY7);
                }
        }
        if (u->loop_on) {
                const int32_t lx = (int32_t)((uint64_t)u->loop_start * WAVE_W / t->frames);
                int32_t w = (int32_t)((uint64_t)u->loop_end * WAVE_W / t->frames) - lx;
                if (w < 2) w = 2;
                s_rect(lx - from, 0, w, 3, C_GN);
                s_rect(lx - from, h - 3, w, 3, C_GN);
        }
        const int32_t p = u->play_px - from;
        s_rect(p, 0, 1, h, C_RED);
        s_rect(p - 1, 0, 3, 1, C_RED);
        s_rect(p - 1, h - 1, 3, 1, C_RED);
        s_show(deck_x[deck] + from, UI_OVER_Y);
}

#define PHASE_NONE INT16_MIN                    /* nothing to compare with */

void ui_deck_loaded(uint8_t deck)
{
        deck_ui_t *u = &dui[deck];
        const int8_t vu = u->vu;

        memset(u, 0, sizeof(*u));
        u->vu = vu;                             /* what is lit stays known */
        u->strip_lo = 1;                        /* empty ring */
        u->fader = INT16_MIN;
        u->phase = INT16_MAX;
        u->playing = u->synced = u->master = u->focused = -1;
        u->play_px = -10;
        memset(u->loop_lit, -1, sizeof(u->loop_lit));
        s_begin(UI_COVER_SIZE, UI_COVER_SIZE, WELL);
        s_show(deck_x[deck], UI_COVER_Y);
}

void ui_deck_waveform(uint8_t deck, const uint8_t *wfm)
{
        deck_ui_t *u = &dui[deck];

        /* WFM: 'SDJW', u16 version, u16 frames/col, u32 columns, u16 overview bins */
        u->nover = *(const uint16_t *)(wfm + 12);
        u->overview = wfm + 16;
        u->cols = u->overview + 2 * u->nover;
        u->ncols = *(const uint32_t *)(wfm + 8);
        u->strip_lo = 1;                        /* draw it all again */
        u->strip_hi = 0;
        u->play_px = -10;
}

void ui_deck_cover(uint8_t deck, const uint8_t *cover)
{
        s_begin(UI_COVER_SIZE, UI_COVER_SIZE, WELL);
        if (cover != NULL) {
                const uint16_t *pal = (const uint16_t *)cover;
                for (uint32_t i = 0; i < 128; i++) CRAM[256 * (deck + 1) + 128 + i] = pal[i];
                for (uint32_t i = 0; i < UI_COVER_SIZE * UI_COVER_SIZE; i++) surf[i] = cover[256 + i] + 128;
        } else {
                s_text(&SMALL, (UI_COVER_SIZE - text_width(&SMALL, "NO ART")) / 2, 21, "NO ART", C_G12);
        }
        s_show(deck_x[deck], UI_COVER_Y);
}

/* Coloured by what is stored on them */
static void hotcues_draw(uint8_t deck, const trackdb_record_t *t)
{
        for (int32_t i = 0; i < 8; i++) {
                enum button_style st = B_EMPTY;
                for (uint32_t k = 0; k < t->cue_count; k++) {
                        if (t->cues[k].hotcue == i) {
                                st = t->cues[k].type == CUE_TYPE_LOOP ? B_GREEN
                                    : t->cues[k].type == CUE_TYPE_GRID ? B_OFF : B_CYAN;
                        }
                }
                const char n[2] = { (char)('1' + i), '\0' };
                s_button(UI_HOT_W, UI_HOT_H, st, DECK);
                s_text(&SMALL, 5, (UI_HOT_H - SMALL.cap) / 2, n, ui_button_style[st].ink);
                s_show(deck_x[deck] + i * UI_HOT_STEP, UI_HOT_Y);
        }
}

static void deck_text(uint8_t deck, const trackdb_record_t *t)
{
        deck_ui_t *u = &dui[deck];
        const int32_t x = deck_x[deck] + UI_TEXT_DX, w = UI_TEXT_W;
        char s[48];

        u->track = t;
        u->title_w = (uint32_t)text_width(&BOLD, t->title);
        u->fpb_x256 = t->bpm_16_16 ? (uint32_t)(((uint64_t)2646000 << 24) / t->bpm_16_16) : 0;

        label(&BOLD, x, UI_TITLE_Y, w, t->title, C_G31, DECK);
        label(&TEXT, x, UI_ARTIST_Y, w, t->artist, C_G25, DECK);
        label(&SMALL, x, UI_LABEL_Y, w, t->label[0] ? t->label : t->album, C_G17, DECK);
        if (t->year) snprintf(s, sizeof(s), "%u " DOT " %.24s", t->year, t->genre);
        else snprintf(s, sizeof(s), "%.24s", t->genre);
        label(&SMALL, x, UI_GENRE_Y, w, s, C_G14, DECK);
        label(&TEXT, deck_x[deck] + UI_READ_DX, UI_KEY_Y, 21, t->key < 24 ? key_names[t->key] : "--", C_CY7, DECK);

        hotcues_draw(deck, t);
}

void ui_deck_cues(uint8_t deck)
{
        deck_ui_t *u = &dui[deck];

        if (u->track == NULL) return;
        hotcues_draw(deck, u->track);
        u->strip_lo = 1;                        /* the markers in the waveforms */
        u->strip_hi = 0;
        u->play_px = -10;
}

/* Level meter beside the mixer's knobs */
static void vu_draw(uint8_t deck, int8_t lit)
{
        deck_ui_t *u = &dui[deck];

        while (u->vu != lit) {
                const bool on = u->vu < lit;
                const int32_t i = on ? u->vu++ : --u->vu;
                s_begin(4, 2, !on ? C_G4 : i > 29 ? C_RED : i > 23 ? C_OR7 : C_CY7);
                s_show(ui_vu_x[deck], UI_VU_Y + (UI_VU_SEGS - 1 - i) * 3);
        }
}

static uint32_t deck_level(uint8_t deck, const deck_t *d, uint32_t pos)
{
        const deck_ui_t *u = &dui[deck];
        const uint32_t c = pos / FRAMES_PER_COL;
        if (!d->playing || c >= u->ncols || d->fader_tl >= DECK_TL_OFF) return 0;
        /* 16 TL steps = 6 dB = half */
        return (u->cols[2 * c] * (32 - (d->fader_tl & 15)) / 32) >> (d->fader_tl >> 4);
}

/* How far the deck is ahead of (right) or behind the one that leads, in pixels:
 * the meter is one beat wide. */
static int16_t phase_px(const ui_state_t *s, uint8_t i)
{
        const deck_t *d = s->deck[i], *o = s->deck[i ^ 1];

        if (i == s->master || !d->playing || !o->playing || o->track == NULL || !deck_can_align(d, o)) return PHASE_NONE;
        const int32_t most = UI_PHASE_W / 2 - 3;
        const int32_t px = (int32_t)((int64_t)-deck_beat_error(d, o) * UI_PHASE_W / (int32_t)deck_half_beats(d, 2));
        return (int16_t)(px > most ? most : px < -most ? -most : px);
}

static void phase_draw(uint8_t deck, int32_t off)
{
        const int32_t h = UI_SYNC_H - 3, c = UI_PHASE_W / 2;

        s_begin(UI_PHASE_W, h, WELL);
        s_rect(0, 0, UI_PHASE_W, 1, C_G1);
        if (off != PHASE_NONE) {
                const int32_t x = (off < 0 ? off : 0) + c - 2, w = (off < 0 ? -off : off) + 5;
                s_rect(x, 2, w, 7, C_OR7);
                s_rect(x, 2, w, 1, C_OR_TOP);
                s_rect(x, 8, w, 1, C_OR_LO);
        }
        s_rect(c - UI_PHASE_W / 4, 3, 1, 5, C_G13);
        s_rect(c + UI_PHASE_W / 4, 3, 1, 5, C_G13);
        s_rect(c, 1, 1, 9, C_G31);
        s_show(deck_x[deck] + UI_PHASE_DX, UI_SYNC_Y + 1);
}

static void tempo_draw(uint8_t deck, int32_t pitch_x100)
{
        const int32_t cy = UI_TEMPO_H / 2, p = pitch_x100 * UI_TEMPO_TRAVEL;

        s_begin(UI_TEMPO_W, UI_TEMPO_H, DECK);
        for (int32_t i = -8; i <= 8; i++) {        /* a tick for each per cent */
                const bool major = (i & 3) == 0;
                const uint8_t c = i == 0 ? C_OR7 : major ? C_G14 : C_G10;
                s_rect(major ? 1 : 3, cy + 7 * i, major ? 6 : 4, 1, c);
                s_rect(16, cy + 7 * i, major ? 6 : 4, 1, c);
        }
        s_slot(10, UI_TEMPO_H, DECK);
        s_put(0, cy - 5 + (p + (p < 0 ? -400 : 400)) / 800, spr_cap_v[0], SPR_CAP_V_W, SPR_CAP_V_H);
        s_show(deck_x[deck] + UI_TEMPO_DX, UI_TEMPO_Y);
}

static uint32_t deck_draw(const ui_state_t *s, uint8_t i)
{
        const deck_t *d = s->deck[i];
        deck_ui_t *u = &dui[i];
        const int32_t x = deck_x[i];
        char t[16];

        if (d->track == NULL) return 0;
        if (u->track != d->track) deck_text(i, d->track);

        /* loop buttons: IN waits for OUT in cyan; a running loop is green */
        const uint32_t half = deck_loop_half_beats(d);
        for (uint32_t k = 0; k < 9; k++) {
                const int8_t st = k < 2 ? (d->loop.on ? B_GREEN : k == 0 && deck_held(d) ? B_CYAN : B_OFF)
                    : half == 1u << (k - 2) ? B_GREEN : B_OFF;
                if (st != u->loop_lit[k]) {
                        u->loop_lit[k] = st;
                        button(x + ui_loop_button[k].x, UI_PLAY_Y, ui_loop_button[k].w, UI_PLAY_H, ui_loop_button[k].name,
                            (enum button_style)st, DECK);
                }
        }
        if (u->loop_on != d->loop.on || (u->loop_on && (u->loop_start != d->loop.start || u->loop_end != d->loop.end))) {
                u->loop_on = d->loop.on;
                u->loop_start = d->loop.start;
                u->loop_end = d->loop.end;
                u->strip_lo = 1;                /* draw the waveforms again */
                u->strip_hi = 0;
                u->play_px = -10;
        }

        const uint32_t pos = deck_position(d);
        wave_update(i, pos);

        const int32_t px = (int32_t)((uint64_t)pos * WAVE_W / d->frames);
        if (px != u->play_px) {
                const int32_t old = u->play_px;
                u->play_px = px;
                if (old < 0 || old - px > 40 || px - old > 40) {
                        overview_draw(i, 0, WAVE_W);
                } else {
                        overview_draw(i, (old < px ? old : px) - 2, (old > px ? old : px) + 3);
                }
        }

        /* remaining time at the current speed, tempo, pitch */
        const uint32_t left = (uint32_t)((uint64_t)(d->frames - pos) * 10000 / (uint32_t)(10000 + d->pitch_x100)) / 44100;
        snprintf(t, sizeof(t), "-%02lu:%02lu", left / 60 % 100, left % 60);
        numerals(x + UI_READ_DX, UI_TIME_Y, t, u->time, false);
        const uint32_t bpm = deck_bpm_x100(d);
        snprintf(t, sizeof(t), "%3lu.%02lu", bpm / 100 % 1000, bpm % 100);
        numerals(x + UI_READ_DX, UI_BPM_Y, t, u->bpm, false);
        const int32_t p = d->pitch_x100, pa = p < 0 ? -p : p;
        snprintf(t, sizeof(t), "%s%ld.%02ld%c", p < 0 ? "-" : p ? "+" : "", pa / 100, pa % 100, '%');
        if (changed(u->pitch, sizeof(u->pitch), t)) {
                label_right(&SMALL, x + UI_READ_DX + UI_READ_W - 1, UI_KEY_Y + 2, 27, t, p ? C_G24 : C_G14, DECK);
        }
        if (u->fader != p) tempo_draw(i, u->fader = (int16_t)p);
        const int16_t phase = phase_px(s, i);
        if (u->phase != phase) phase_draw(i, u->phase = phase);

        /* buttons and badge */
        if (u->playing != d->playing) {
                u->playing = d->playing;
                sprite(x, UI_PLAY_Y, spr_play[d->playing ? 1 : 0], SPR_PLAY_W, SPR_PLAY_H);
        }
        if (u->synced != s->synced[i]) {
                u->synced = s->synced[i];
                button(x, UI_SYNC_Y, UI_SYNC_W, UI_SYNC_H, "SYNC", s->synced[i] ? B_CYAN : B_OFF, DECK);
        }
        if (u->master != (s->master == i)) {
                u->master = s->master == i;
                button(x + UI_MST_DX, UI_SYNC_Y, UI_MST_W, UI_SYNC_H, "MASTER", u->master ? B_CYAN : B_OFF, DECK);
        }
        if (u->focused != (s->focus == i)) {
                u->focused = s->focus == i;
                sprite(x + UI_BADGE_DX, UI_BADGE_Y, spr_badge[2 * i + (u->focused ? 1 : 0)], SPR_BADGE_W, SPR_BADGE_H);
        }

        const uint32_t level = deck_level(i, d, pos);
        const int8_t target = (int8_t)(level * UI_VU_SEGS / 255);
        /* fast up, slow down; whole frames, like everything that moves */
        if (new_frame) vu_draw(i, target >= u->vu - 2 ? target : (int8_t)(u->vu - 2));
        return level;
}

/* Titles that don't fit scroll past: rest 2 s, then 15 pixels a second. Only
 * between frames: a move between the two fields of one would tear it. */
static void title_scroll(uint8_t deck, uint32_t tick)
{
        deck_ui_t *u = &dui[deck];

        if (u->track == NULL || u->title_w <= UI_TEXT_W || !new_frame || (tick & 2)) return;
        const int32_t span = (int32_t)u->title_w + 24;
        int32_t off = (int32_t)(u->title_t++ % (uint32_t)(span + 30)) - 30;
        if (off < -1) return;
        if (off < 0) off = 0;
        s_begin(UI_TEXT_W, BOLD.rows, DECK);
        s_text(&BOLD, -off, 0, u->track->title, C_G31);
        s_text(&BOLD, span - off, 0, u->track->title, C_G31);
        s_show(deck_x[deck] + UI_TEXT_DX, UI_TITLE_Y);
}

/* ------------------------------------------------------------------ library */
static void list_row(const ui_state_t *s, uint32_t row, uint32_t idx)
{
        const int32_t w = UI_LIST_W, h = UI_ROW_H, y = UI_LIST_Y + (int32_t)row * UI_ROW_H;
        #define COL(n) (ui_list_col[n] - UI_LIST_X)
        char t[16];
        const bool have = idx < s->db->count, sel = have && idx == s->sel;

        s_begin(w, h, sel ? C_SEL : (row & 1) ? C_G4 : C_G3);
        if (sel) {
                s_rect(0, 0, w, 1, C_SEL_HI);
                s_rect(0, h - 1, w, 1, C_SEL_LO);
        } else {
                for (uint32_t n = 1; n < sizeof(ui_list_col) / sizeof(ui_list_col[0]); n++) s_rect(COL(n) - 5, 0, 1, h, C_G2);
        }
        if (!have) {
                s_show(UI_LIST_X, y);
                return;
        }
        const trackdb_record_t *r = (const trackdb_record_t *)(s->db + 1) + idx;
        const uint8_t tc = sel ? C_G31 : C_G24, dim = sel ? C_G27 : C_G17;

        for (int32_t i = 1; i >= 0; i--) {
                if (s->deck[i]->track == r) {
                        s_rect(COL(0), 2, 9, 10, i ? C_CY7 : C_OR7);
                        s_text(&SMALL, COL(0) + 2, 4, i ? "B" : "A", C_G1);
                }
        }
        snprintf(t, sizeof(t), "%lu", idx + 1);
        s_text_right(&TEXT, COL(1) + 11, 3, t, dim);
        if (s->thumbs != NULL && (r->flags & TRACK_F_HAS_COVER)) {
                const uint8_t *th = s->thumbs + idx * UI_THUMB_BYTES;
                const uint32_t base = PAL_THUMBS + row * 16;
                for (uint32_t i = 0; i < 16; i++) CRAM[base + i] = ((const uint16_t *)th)[i];
                th += 32;
                for (int32_t j = 0; j < UI_THUMB_H; j++) {
                        uint8_t *p = &surf[j * sw + COL(2)];
                        for (int32_t i = 0; i < UI_THUMB_W; i += 2, th++) {
                                *p++ = (uint8_t)(base + (*th >> 4));
                                *p++ = (uint8_t)(base + (*th & 15));
                        }
                }
        }
        const uint32_t bpm = (uint32_t)(((uint64_t)r->bpm_16_16 * 100 + 32768) >> 16);
        snprintf(t, sizeof(t), "%lu.%02lu", bpm / 100, bpm % 100);
        s_text_right(&TEXT, COL(3) + 32, 3, t, tc);
        s_text(&TEXT, COL(4), 3, r->key < 24 ? key_names[r->key] : "-", tc);
        const uint32_t secs = r->frames / r->sample_rate;
        snprintf(t, sizeof(t), "%lu:%02lu", secs / 60, secs % 60);
        s_text_right(&TEXT, COL(5) + 24, 3, t, tc);
        s_text_fit(sel ? &BOLD : &TEXT, COL(6), 3, r->title, tc, COL(7) - COL(6) - 7);
        s_text_fit(&TEXT, COL(7), 3, r->artist, tc, COL(8) - COL(7) - 7);
        s_text_fit(&TEXT, COL(8), 3, r->label, dim, w - COL(8) - 2);
        s_show(UI_LIST_X, y);
        #undef COL
}

#define ALL_ROWS ((1 << UI_LIST_ROWS) - 1)

static void library_draw(const ui_state_t *s)
{
        static uint32_t top, sel = UINT32_MAX;
        const uint32_t new_top = s->top;
        static const trackdb_record_t *on[2];
        static uint8_t dirty = ALL_ROWS;

        if (new_top != top || s->deck[0]->track != on[0] || s->deck[1]->track != on[1]) {
                dirty = ALL_ROWS;
                top = new_top;
                on[0] = s->deck[0]->track;
                on[1] = s->deck[1]->track;
        } else if (s->sel != sel) {
                if (sel - top < UI_LIST_ROWS) dirty |= (uint8_t)(1 << (sel - top));
                if (s->sel - top < UI_LIST_ROWS) dirty |= (uint8_t)(1 << (s->sel - top));
        }
        sel = s->sel;
        if (dirty == ALL_ROWS) {                    /* scroll bar */
                const int32_t n = (int32_t)(s->db->count > UI_LIST_ROWS ? s->db->count : UI_LIST_ROWS);
                const int32_t h = UI_LIST_ROWS * UI_ROW_H, at = (int32_t)top * h / n, len = UI_LIST_ROWS * h / n;
                s_begin(UI_SCROLL_W, h, C_G2);
                s_rect(0, at, UI_SCROLL_W, len, C_G10);
                s_frame(0, at, UI_SCROLL_W, len, C_G15, C_G6);
                s_show(UI_SCROLL_X, UI_LIST_Y);
        }
        /* at most two rows per frame, so the waveforms keep moving */
        for (uint32_t r = 0, n = 0; r < UI_LIST_ROWS && n < 2; r++) {
                if (dirty & (1 << r)) {
                        list_row(s, r, top + r);
                        dirty &= (uint8_t)~(1 << r);
                        n++;
                }
        }
}

/* ------------------------------------------------------------------ the rest */
void ui_notice(const char *s)
{
        s_begin(UI_STATUS_W, SMALL.rows, PANEL);
        s_text(&SMALL, 0, 0, s, C_G18);
        s_show(UI_STATUS_X, UI_STATUS_Y);
}

static void top_bar(const ui_state_t *s, uint32_t tick, uint32_t level)
{
        static char master[8], clock[8];
        static uint8_t cpu = 255, out = 255, leds = 255, lead = 255, sync = 255;
        static uint32_t cd_seen, cd_lit;
        char t[16];

        const uint32_t bpm = deck_bpm_x100(s->deck[s->master]);
        snprintf(t, sizeof(t), "%3lu.%02lu", bpm / 100 % 1000, bpm % 100);
        numerals(UI_MASTER_X, UI_MASTER_Y, t, master, true);
        if (s->master != lead) {
                lead = s->master;
                for (uint32_t i = 0; i < 2; i++) {
                        button(UI_MASTER_X - 4 + (int32_t)i * 36, UI_MASTER_BTN_Y, 34, UI_MASTER_BTN_H, i ? "B" : "A",
                            i == lead ? B_CYAN : B_OFF, PANEL);
                }
        }
        const uint8_t y = s->synced[0] || s->synced[1];
        if (y != sync) {
                sync = y;
                light(UI_SYNC_LIGHT_X, UI_SYNC_LIGHT_Y, y ? LIGHT_CYAN : LIGHT_OFF_PANEL);
        }

        if ((tick & 31) == 0) {
                const smpc_time_t *bcd = smpc_rtc_time_get();   /* packed BCD */
                snprintf(t, sizeof(t), "%02x:%02x", bcd->hours, bcd->minutes);
                if (changed(clock, sizeof(clock), t)) label(&TEXT, UI_CLOCK_X, UI_CLOCK_Y, 30, t, C_G26, WELL);

                const uint8_t w = (uint8_t)(s->cpu_pct * UI_CPU_W / 100);
                if (w != cpu) {
                        cpu = w;
                        s_begin(UI_CPU_W, 5, C_G4);
                        s_rect(0, 0, w, 5, s->cpu_pct > 85 ? C_RED : C_OR_LO);
                        s_show(UI_CPU_X, UI_CPU_Y);
                }
        }
        /* disc light: on while blocks arrive */
        if (deck_cd_stats.polls - deck_cd_stats.empty != cd_seen) {
                cd_seen = deck_cd_stats.polls - deck_cd_stats.empty;
                cd_lit = tick;
        }
        const uint8_t l = (uint8_t)((s->cart_ok ? 1 : 0) | (tick - cd_lit < 8 ? 2 : 0));
        if (l != leds) {
                leds = l;
                for (uint32_t i = 0; i < 2; i++) light(ui_led_x[i], UI_LED_Y, (l & (1 << i)) ? LIGHT_GREEN : LIGHT_OFF);
        }
        const uint8_t o = (uint8_t)(level * UI_OUT_SEGS / 256);
        if (o != out) {
                out = o;
                s_begin(UI_OUT_SEGS * 4 - 1, 7, WELL);
                for (int32_t k = 0; k < UI_OUT_SEGS; k++) {
                        s_rect(k * 4, 0, 3, 7, k >= o ? C_G4 : k > 17 ? C_RED : k > 14 ? C_OR7 : C_CY7);
                }
                s_show(UI_OUT_X, UI_OUT_Y);
        }
}

static int32_t volume_x(uint8_t deck) { return ui_knob_x[1 + deck]; }

static void volume_draw(uint8_t deck, uint8_t v)
{
        const int32_t y = v * UI_VOL_TRAVEL / 140, below = UI_VOL_H - y - 13;

        s_begin(UI_VOL_W, UI_VOL_H, PANEL);
        s_slot(10, UI_VOL_H, PANEL);
        s_rect(11, y + 11, 1, below, C_CY7);
        s_put(0, y, spr_cap_v[0], SPR_CAP_V_W, SPR_CAP_V_H);
        s_show(volume_x(deck), UI_VOL_Y);
}

static void xfade_draw(int32_t v, int32_t max)
{
        s_begin(UI_XFADE_W, UI_XFADE_H, PANEL);
        for (int32_t i = -4; i <= 4; i++) {
                const int32_t n = (i & 3) == 0 ? 4 : 2;
                s_rect(38 + i * 8, 1, 1, n, C_G14);
                s_rect(38 + i * 8, 16 - n, 1, n, C_G14);
        }
        s_rect(0, 7, UI_XFADE_W, 3, C_G1);
        s_rect(1, 9, UI_XFADE_W - 1, 1, C_G9);
        s_put(v * (UI_XFADE_W - SPR_CAP_H_W) / max, 0, spr_cap_h[0], SPR_CAP_H_W, SPR_CAP_H_H);
        s_show(UI_XFADE_X, UI_XFADE_Y);
}

/* The mixer's columns: GAIN and FLT outside, the EQ inside */
static bool knob_outer(uint8_t k) { return k == UI_GAIN || k == UI_FILTER; }
static int32_t knob_x(uint8_t deck, uint8_t k) { return ui_knob_x[knob_outer(k) ? (deck ? 3 : 0) : (deck ? 2 : 1)]; }
static int32_t knob_y(uint8_t k)
{
        return UI_KNOB_Y + UI_KNOB_STEP * (k == UI_GAIN ? 0 : k == UI_FILTER ? 1 : k - UI_HI);
}

static uint32_t knob_frame(int8_t v) { return (uint32_t)(v + 64) * (SPR_KNOB_EQ_N - 1) / 128; }

static void knob_draw(uint8_t deck, uint8_t k, int8_t v)
{
        const uint32_t n = knob_frame(v);
        sprite(knob_x(deck, k), knob_y(k), k == UI_FILTER ? spr_knob_flt[n] : spr_knob_eq[n], SPR_KNOB_EQ_W, SPR_KNOB_EQ_H);
}

static void kill_draw(uint8_t deck, uint8_t k, bool on)
{
        light(knob_x(deck, k) + 18, knob_y(k) + 25, on ? LIGHT_CYAN : LIGHT_OFF_PANEL);
}

/* ------------------------------------------------------------------ effects */
static int32_t fx_knob_x(uint8_t deck, uint8_t k) { return deck_x[deck] + UI_FX_KNOB_DX + k * UI_FX_KNOB_STEP; }

static void fx_name_draw(uint8_t deck, uint8_t type, bool on)
{
        const int32_t w = UI_FX_NAME_W - 24;        /* between the arrows */
        const char *name = fx_name(type);

        s_begin(w, BOLD.rows, WELL);
        s_text(&BOLD, (w - text_width(&BOLD, name)) / 2, 0, name, on ? C_G31 : C_G20);
        s_show(deck_x[deck] + UI_FX_NAME_DX + 12, UI_FX_NAME_Y + 3);
}

static void fx_draw(const ui_state_t *s, uint8_t d)
{
        static struct { uint8_t type, on; int8_t knob[3]; } shown[2] = { { 255, 2, { 127, 127, 127 } }, { 255, 2, { 127, 127, 127 } } };
        const bool type = shown[d].type != s->fx_type[d], on = shown[d].on != s->fx_on[d];

        if (type || on) fx_name_draw(d, s->fx_type[d], s->fx_on[d]);
        if (on) {
                button(deck_x[d] + UI_FX_NAME_DX, UI_FX_ON_Y, UI_FX_NAME_W, UI_FX_ON_H, s->fx_on[d] ? "ON" : "OFF",
                    s->fx_on[d] ? B_ORANGE : B_OFF, PANEL);
        }
        for (uint8_t k = 0; k < 3; k++) {
                if (type) {
                        const char *name = fx_knob_name(s->fx_type[d], k);
                        s_begin(39, SMALL.rows, PANEL);
                        s_text(&SMALL, (39 - text_width(&SMALL, name)) / 2, 0, name, C_G17);
                        s_show(fx_knob_x(d, k) - 8, UI_FX_LABEL_Y);
                }
                if (shown[d].knob[k] != s->fx_knob[d][k]) {
                        shown[d].knob[k] = s->fx_knob[d][k];
                        sprite(fx_knob_x(d, k), UI_FX_KNOB_Y, spr_knob_fx[knob_frame(s->fx_knob[d][k])], SPR_KNOB_FX_W, SPR_KNOB_FX_H);
                }
        }
        shown[d].type = s->fx_type[d];
        shown[d].on = s->fx_on[d];
}

/* ------------------------------------------------------------------ controls */
#define CONTROLS_MAX 144
static ui_control_t controls[CONTROLS_MAX];
static uint32_t ncontrols;

static void control(uint8_t action, uint8_t deck, uint8_t arg, int32_t x, int32_t y, int32_t w, int32_t h,
    const char *name)
{
        assert(ncontrols < CONTROLS_MAX);
        controls[ncontrols++] = (ui_control_t){ action, deck, arg, (int16_t)x, (int16_t)y, (int16_t)w, (int16_t)h, name };
}

static void controls_init(void)
{
        for (uint8_t d = 0; d < 2; d++) {
                const int32_t x = deck_x[d];
                control(UI_FOCUS, d, 0, x + UI_BADGE_DX, UI_BADGE_Y, UI_BADGE_W, UI_BADGE_H - 1, NULL);
                control(UI_WAVE, d, 0, x - 1, UI_WAVE_Y - 1, UI_WAVE_W + 2, UI_WAVE_H + 2, NULL);
                control(UI_SEEK, d, 0, x - 1, UI_OVER_Y - 1, UI_WAVE_W + 2, UI_OVER_H + 2, NULL);
                control(UI_TEMPO, d, 0, x + UI_TEMPO_DX, UI_TEMPO_Y, UI_TEMPO_W, UI_TEMPO_H, NULL);
                control(UI_PLAY, d, 0, x, UI_PLAY_Y, UI_PLAY_W, UI_PLAY_H - 1, NULL);
                control(UI_CUE, d, 0, x + UI_CUE_DX, UI_PLAY_Y, UI_CUE_W, UI_PLAY_H - 1, NULL);
                control(UI_CUE_PLAY, d, 0, x + UI_CUP_DX, UI_PLAY_Y, UI_CUE_W, UI_PLAY_H - 1, NULL);
                control(UI_SYNC, d, 0, x, UI_SYNC_Y, UI_SYNC_W, UI_SYNC_H - 1, NULL);
                control(UI_MASTER, d, 0, x + UI_MST_DX, UI_SYNC_Y, UI_MST_W, UI_SYNC_H - 1, NULL);
                control(UI_MASTER, d, 0, UI_MASTER_X - 4 + d * 36, UI_MASTER_BTN_Y, 34, UI_MASTER_BTN_H - 1, NULL);
                for (uint8_t i = 0; i < 8; i++) {
                        control(UI_HOTCUE, d, i, x + i * UI_HOT_STEP, UI_HOT_Y, UI_HOT_W, UI_HOT_H - 1, NULL);
                }
                for (uint8_t k = 0; k < 9; k++) {
                        control(k == 0 ? UI_LOOP_IN : k == 1 ? UI_LOOP_OUT : UI_LOOP, d, k < 2 ? 0 : (uint8_t)(1 << (k - 2)),
                            x + ui_loop_button[k].x, UI_PLAY_Y, ui_loop_button[k].w, UI_PLAY_H - 1, NULL);
                }
                control(UI_VOLUME, d, 0, volume_x(d), UI_VOL_Y, UI_VOL_W, UI_VOL_H, NULL);
                const int32_t fx = x + UI_FX_NAME_DX, half = UI_FX_NAME_W / 2 + 1;
                control(UI_FX_NAME, d, 0, fx - 1, UI_FX_NAME_Y - 1, half, UI_FX_NAME_H + 2, NULL);
                control(UI_FX_NAME, d, 1, fx - 1 + half, UI_FX_NAME_Y - 1, half, UI_FX_NAME_H + 2, NULL);
                control(UI_FX_ON, d, 0, fx, UI_FX_ON_Y, UI_FX_NAME_W, UI_FX_ON_H - 1, NULL);
                for (uint8_t k = 0; k < 3; k++) {
                        control(UI_FX_KNOB, d, k, fx_knob_x(d, k), UI_FX_KNOB_Y, SPR_KNOB_FX_W, SPR_KNOB_FX_H, NULL);
                }
                for (uint8_t k = 0; k < UI_KNOBS; k++) {
                        control(UI_KNOB, d, k, knob_x(d, k), knob_y(k), SPR_KNOB_EQ_W, SPR_KNOB_EQ_H, NULL);
                        if (k >= UI_HI && k <= UI_LOW) {
                                control(UI_KILL, d, k, knob_x(d, k) - 2, knob_y(k) + 23, 27, 10, NULL);
                        }
                }
        }
        control(UI_XFADE, 0, 0, UI_XFADE_X, UI_XFADE_Y, UI_XFADE_W, UI_XFADE_H, NULL);
        for (uint8_t r = 0; r < UI_LIST_ROWS; r++) {
                control(UI_ROW, 0, r, UI_LIST_X, UI_LIST_Y + r * UI_ROW_H, UI_LIST_W, UI_ROW_H, NULL);
        }
        control(UI_SCROLL, 0, 0, UI_SCROLL_X, UI_LIST_Y, UI_SCROLL_W, UI_LIST_ROWS * UI_ROW_H, NULL);
        for (uint32_t i = 0; i < sizeof(ui_later) / sizeof(ui_later[0]); i++) {
                control(UI_LATER, 0, 0, ui_later[i].x, ui_later[i].y, ui_later[i].w, ui_later[i].h, ui_later[i].name);
        }
}

const ui_control_t *ui_hit(int32_t x, int32_t y)
{
        for (uint32_t i = 0; i < ncontrols; i++) {
                const ui_control_t *c = &controls[i];
                if (x >= c->x && x < c->x + c->w && y >= c->y && y < c->y + c->h) return c;
        }
        return NULL;
}

void ui_update(const ui_state_t *s)
{
        static uint8_t xfade = 255, volume[2] = { 255, 255 };
        static uint32_t tick;

        tick++;
        scroll_ready = false;
        /* What we set now shows from the next field on. TVSTAT bit 1: 1 = the
         * odd field is being scanned, so the next one is even. */
        new_frame = (*(volatile uint16_t *)0x25F80004UL & 2) != 0;
        const uint32_t la = deck_draw(s, 0);
        const uint32_t lb = deck_draw(s, 1);
        top_bar(s, tick, la > lb ? la : lb);
        library_draw(s);

        static int8_t knob[2][UI_KNOBS];
        static bool kill[2][UI_KNOBS];
        for (uint8_t d = 0; d < 2; d++) {
                fx_draw(s, d);
                if (s->volume[d] != volume[d]) volume_draw(d, volume[d] = s->volume[d]);
                for (uint8_t k = 0; k < UI_KNOBS; k++) {
                        if (s->knob[d][k] != knob[d][k]) knob_draw(d, k, knob[d][k] = s->knob[d][k]);
                        if (s->kill[d][k] != kill[d][k]) kill_draw(d, k, kill[d][k] = s->kill[d][k]);
                }
        }
        outline_set(s->hover, s->pressed);
        if (new_frame) {
                scroll.cursor_x = (uint16_t)((512 - s->cursor_x) & 1023);
                scroll.cursor_y = (uint16_t)(512 - s->cursor_y);
                scroll_ready = true;
        }

        if (s->xfade != xfade) xfade_draw(xfade = s->xfade, s->xfade_max);
        for (uint8_t d = 0; d < 2; d++) title_scroll(d, tick);
}

void ui_vblank(void)
{
        /* Not through vdp2_sync(): libyaul copies all registers at the end of
         * its VBlank handler, after the decks' work, when the picture has long
         * started. Writing a layer's scroll position then restarts it half way
         * down the screen. This runs first and writes only what moves. */
        if (scroll_ready) {
                volatile uint16_t * const r = (volatile uint16_t *)0x25F80000UL;
                r[0x80 / 2] = scroll.wave_x[0];         /* SCXIN1 */
                r[0x90 / 2] = scroll.wave_x[1];         /* SCXN2 */
                r[0x94 / 2] = scroll.cursor_x;          /* SCXN3 */
                r[0x96 / 2] = scroll.cursor_y;          /* SCYN3 */
                scroll_ready = false;
        }
}

/* ------------------------------------------------------------------ setup */
void ui_video_init(void)
{
        vdp2_tvmd_display_res_set(VDP2_TVMD_INTERLACE_DOUBLE, VDP2_TVMD_HORZ_HIRESO_B, VDP2_TVMD_VERT_240);
        vdp2_scrn_back_color_set(BACK_COLOR, RGB1555(1, 2, 2, 2));
        vdp2_tvmd_display_set();
}

static const char cursor_art[16][17] = {
        "#               ",
        "##              ",
        "#.#             ",
        "#..#            ",
        "#...#           ",
        "#....#          ",
        "#.....#         ",
        "#......#        ",
        "#.......#       ",
        "#........#      ",
        "#.....#####     ",
        "#..#..#         ",
        "#.# #..#        ",
        "##  #..#        ",
        "#    #..#       ",
        "      ##        "
};

bool ui_init(const void *ui_bin)
{
        const uint16_t *h = ui_bin;             /* 'KUI1', cells, cols, rows, 0 */
        if (memcmp(h, "KUI1", 4) != 0 || h[3] != COLS || h[4] != ROWS) {
                return false;
        }
        const uint32_t ncells = h[2];
        const uint16_t *pal = h + 6, *map = pal + 256;
        const uint32_t *cells = (const uint32_t *)(map + COLS * ROWS);

        vdp2_cram_mode_set(1);                  /* 2048 colours, RGB555 */
        for (uint32_t bank = 0; bank < 3; bank++) {
                for (uint32_t i = 0; i < 256; i++) CRAM[bank * 256 + i] = pal[i];
        }
        for (uint32_t i = 0; i < sizeof(wave_pal); i++) CRAM[PAL_WAVE + i] = pal[wave_pal[i]];

        /* Panel cells: expand the map so every screen cell has its own */
        volatile uint32_t *chr = (volatile uint32_t *)VRAM;
        for (uint32_t i = 0; i < COLS * ROWS; i++) {
                const uint32_t *c = cells + (map[i] < ncells ? map[i] : 0) * 16;
                for (uint32_t k = 0; k < 16; k++) *chr++ = c[k];
        }
        /* Two pages of 64x64 pattern names. Cells under a cover use that
         * deck's palette bank: same UI colours below 128, cover colours above. */
        volatile uint32_t *pnd = (volatile uint32_t *)PND_PANEL;
        for (uint32_t cy = 0; cy < 64; cy++) {
                for (uint32_t cx = 0; cx < 128; cx++) {
                        uint32_t v = 0;
                        if (cx < COLS && cy < ROWS) {
                                uint32_t bank = 0;
                                for (uint32_t d = 0; d < 2; d++) {
                                        const uint32_t x0 = deck_x[d], y0 = UI_COVER_Y;
                                        if (cx * 8 + 7 >= x0 && cx * 8 < x0 + UI_COVER_SIZE && cy * 8 + 7 >= y0 && cy * 8 < y0 + UI_COVER_SIZE) {
                                                bank = d + 1;
                                        }
                                }
                                v = (bank << 20) | ((cy * COLS + cx) * 2);
                        }
                        pnd[(cx >> 6) * 4096 + cy * 64 + (cx & 63)] = v;
                }
        }
        /* Cursor layer: 2x2 cells in the middle of a 1024x1024 map that is
         * otherwise blank; moving the cursor is scrolling the map. Its cells
         * must be in a bank with a free slot at T3, and the panels fill those
         * banks, so the first three panel cells (a corner of the top bar,
         * never redrawn) move to the spare space in B0. */
        for (uint32_t i = 0; i < 3; i++) {
                const uint32_t *c = cells + map[i] * 16;
                for (uint32_t k = 0; k < 16; k++) ((volatile uint32_t *)SPARE_CELLS)[i * 16 + k] = c[k];
                pnd[i] = (SPARE_CELLS - VRAM) / 32 + i * 2;
        }
        for (uint32_t cell = 0; cell < 6; cell++) {
                for (uint32_t y = 0; y < 8; y++) {
                        uint32_t w = 0;
                        for (uint32_t x = 0; x < 8; x++) {
                                const char p = cell < 4 ? cursor_art[(cell >> 1) * 8 + y][(cell & 1) * 8 + x] : ' ';
                                w = (w << 4) | (p == '#' ? 1 : p == '.' ? 2 : 0);
                        }
                        ((volatile uint32_t *)VRAM)[cell * 8 + y] = w;
                }
        }
        CRAM[PAL_CURSOR + 1] = pal[C_G1];
        CRAM[PAL_CURSOR + 2] = pal[C_G31];
        volatile uint32_t *cur = (volatile uint32_t *)PND_CURSOR;
        for (uint32_t i = 0; i < 2 * 4096; i++) {
                const uint32_t cell = i == 0 ? 0 : i == 1 ? 1 : i == 64 ? 2 : i == 65 ? 3 : 4;
                cur[i] = ((PAL_CURSOR / 16) << 16) | cell;
        }
        /* Waveform rings: cells stored column by column */
        for (uint32_t d = 0; d < 2; d++) {
                volatile uint32_t *w = (volatile uint32_t *)WAVE_CHR(d);
                for (uint32_t i = 0; i < WAVE_COLS * WAVE_ROWS * 8; i++) w[i] = 0x11111111;
                volatile uint32_t *p = (volatile uint32_t *)PND_WAVE(d);
                for (uint32_t cy = 0; cy < 64; cy++) {
                        const uint32_t r = (cy + 64 - UI_WAVE_Y / 8) % 64;
                        for (uint32_t cx = 0; cx < 64; cx++) {
                                const uint32_t cell = cx * WAVE_ROWS + (r < WAVE_ROWS ? r : 0);
                                p[cy * 64 + cx] = ((PAL_WAVE / 16) << 16) | ((WAVE_CHR(d) - VRAM) / 32 + cell);
                        }
                }
                dui[d].strip_lo = 1;
        }

        const vdp2_vram_ctl_t ctl = { .coeff_table = VDP2_VRAM_CTL_COEFF_TABLE_VRAM,
                .vram_mode = VDP2_VRAM_CTL_MODE_PART_BANK_BOTH };
        vdp2_vram_control_set(&ctl);

        /* T0-T3 only in hi-res. Pattern names all come from B1. */
        const uint32_t n = VDP2_VRAM_CYCP_NO_ACCESS, cpu = VDP2_VRAM_CYCP_CPU_RW;
        const uint32_t c0 = VDP2_VRAM_CYCP_CHPNDR_NBG0;
        #define BANK(a, b, c, d) { .t0 = (a), .t1 = (b), .t2 = (c), .t3 = (d), .t4 = n, .t5 = n, .t6 = n, .t7 = n }
        const vdp2_vram_cycp_t cycp = { .pt = {
                BANK(c0, c0, cpu, VDP2_VRAM_CYCP_CHPNDR_NBG3),
                BANK(c0, c0, cpu, n),
                BANK(c0, c0, VDP2_VRAM_CYCP_CHPNDR_NBG1, VDP2_VRAM_CYCP_CHPNDR_NBG2),
                BANK(VDP2_VRAM_CYCP_PNDR_NBG0, VDP2_VRAM_CYCP_PNDR_NBG1, VDP2_VRAM_CYCP_PNDR_NBG2, VDP2_VRAM_CYCP_PNDR_NBG3)
        } };
        #undef BANK
        vdp2_vram_cycp_set(&cycp);

        vdp2_scrn_cell_format_t f = {
                .scroll_screen = VDP2_SCRN_NBG0, .ccc = VDP2_SCRN_CCC_PALETTE_256,
                .char_size = VDP2_SCRN_CHAR_SIZE_1X1, .pnd_size = 2, .aux_mode = VDP2_SCRN_AUX_MODE_0,
                .plane_size = VDP2_SCRN_PLANE_SIZE_1X1, .cpd_base = VRAM, .palette_base = (vdp2_cram_t)CRAM
        };
        const vdp2_scrn_normal_map_t panel_map = { .plane_a = PND_PANEL, .plane_b = PND_PANEL + 0x4000,
                .plane_c = PND_PANEL, .plane_d = PND_PANEL + 0x4000 };
        vdp2_scrn_cell_format_set(&f, &panel_map);
        for (uint32_t d = 0; d < 2; d++) {
                const vdp2_scrn_normal_map_t wm = { .plane_a = PND_WAVE(d), .plane_b = PND_WAVE(d),
                        .plane_c = PND_WAVE(d), .plane_d = PND_WAVE(d) };
                f.scroll_screen = d ? VDP2_SCRN_NBG2 : VDP2_SCRN_NBG1;
                f.ccc = VDP2_SCRN_CCC_PALETTE_16;
                f.cpd_base = WAVE_CHR(d);
                f.palette_base = (vdp2_cram_t)(CRAM + PAL_WAVE);
                vdp2_scrn_cell_format_set(&f, &wm);
                vdp2_scrn_scroll_y_set(f.scroll_screen, 0);
        }
        const vdp2_scrn_normal_map_t cm = { .plane_a = PND_CURSOR + 0x4000, .plane_b = PND_CURSOR + 0x4000,
                .plane_c = PND_CURSOR + 0x4000, .plane_d = PND_CURSOR };
        f.scroll_screen = VDP2_SCRN_NBG3;
        f.cpd_base = VRAM;
        f.palette_base = (vdp2_cram_t)(CRAM + PAL_CURSOR);
        vdp2_scrn_cell_format_set(&f, &cm);
        vdp2_scrn_priority_set(VDP2_SCRN_NBG3, 7);
        vdp2_scrn_scroll_x_set(VDP2_SCRN_NBG0, 0);
        vdp2_scrn_scroll_y_set(VDP2_SCRN_NBG0, 0);
        vdp2_scrn_priority_set(VDP2_SCRN_NBG0, 6);
        vdp2_scrn_priority_set(VDP2_SCRN_NBG1, 5);
        vdp2_scrn_priority_set(VDP2_SCRN_NBG2, 4);

        /* Window 0 = the left half. NBG1 (deck A) is blanked outside it, NBG2
         * (deck B) inside, so each waveform shows only in its own deck. */
        vdp2_ioregs_t * const r = vdp2_regs_get();
        r->wpsx0 = 0;
        r->wpsy0 = 0;
        r->wpex0 = 351;
        r->wpey0 = 479;
        r->wctla = (uint16_t)(0x03 << 8);       /* NBG1: window 0, outside */
        r->wctlb = 0x02;                        /* NBG2: window 0, inside */

        vdp2_scrn_display_set(VDP2_SCRN_DISPTP_NBG0 | VDP2_SCRN_DISP_NBG1 | VDP2_SCRN_DISP_NBG2 |
            VDP2_SCRN_DISPTP_NBG3);
        controls_init();
        return true;
}
