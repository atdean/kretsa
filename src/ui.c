/*
 * Kretsa UI: see ui.h for the layers. Coordinates match tools/mockup.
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
#define WAVE_ROWS       13                      /* cells: 104 lines, 100 visible */
#define WAVE_CHR(deck)  (VRAM + 0x52800 + (deck) * (WAVE_COLS * WAVE_ROWS * 32))
#define PND_PANEL       (VRAM + 0x60000)
#define PND_WAVE(deck)  (VRAM + 0x68000 + (deck) * 0x4000)
#define PND_CURSOR      (VRAM + 0x70000)        /* then a blank page */
#define SPARE_CELLS     (VRAM + 0x5F800)        /* 2 KB left over in B0 */
#define BACK_COLOR      (VRAM + 0x7FFFE)

#define WAVE_W          230
#define WAVE_H          100
#define WAVE_Y          (UI_DECK_Y + 68)        /* 104: on a cell boundary */
#define FRAMES_PER_COL  441                     /* waveform column = 10 ms */

#define PAL_WAVE        768                     /* CRAM: 0-255 panels, 256/512 covers */
#define PAL_CURSOR      784
#define PAL_THUMBS      128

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

static void s_bevel(int32_t x, int32_t y, int32_t w, int32_t h, uint8_t fill, uint8_t hi, uint8_t lo)
{
        s_rect(x, y, w, h, fill);
        s_rect(x, y, w - 1, 2, hi);
        s_rect(x, y, 1, h - 1, hi);
        s_rect(x + 1, y + h - 2, w - 1, 2, lo);
        s_rect(x + w - 1, y + 1, 1, h - 1, lo);
}

/* The hover outline is drawn over whatever is there, and the pixels under it
 * kept in out_save. Anything redrawn beneath it meanwhile goes to out_save
 * too, so the outline neither flickers nor leaves marks. */
static struct { int32_t x, y, w, h; } box;      /* w = 0: no outline */
static uint8_t out_save[2400];

/* Index into out_save of a point inside the outline's box, -1 if not on it. */
static inline int32_t outline_index(int32_t px, int32_t py)
{
        const int32_t x = px - box.x, y = py - box.y;
        if (y < 2) return y * box.w + x;
        if (y >= box.h - 2) return (y - box.h + 4) * box.w + x;
        if (x < 2) return 4 * box.w + (y - 2) * 4 + x;
        if (x >= box.w - 2) return 4 * box.w + (y - 2) * 4 + x - box.w + 4;
        return -1;
}

static void outline_paint(uint8_t mode, uint8_t c)      /* 0 restore, 1 save and draw, 2 draw */
{
        for (int32_t y = 0; y < box.h; y++) {
                const bool edge = y < 2 || y >= box.h - 2;
                for (int32_t x = 0; x < box.w; x++) {
                        if (!edge && x == 2) x = box.w - 2;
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
        const uint8_t c = pressed ? C_OR : C_WHITE;

        if (ctl == shown && pressed == shown_pressed) return;
        if (ctl == shown) {
                if (shown != NULL) outline_paint(2, c);
        } else {
                if (shown != NULL) outline_paint(0, 0);
                box.w = 0;
                if (ctl != NULL) {
                        box.x = ctl->x; box.y = ctl->y; box.w = ctl->w; box.h = ctl->h;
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
typedef struct { const ui_glyph_t *glyph; uint8_t rows, space; bool upper; } font_t;
static const font_t CAPS = { font_caps, 7, 3, true };
static const font_t TEXT = { font_text, 8, 3, false };
static const font_t BIG  = { font_big, 14, 4, false };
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
                        const uint8_t bits = g->row[j];
                        for (int32_t i = 0; i < g->w; i++) {
                                if ((bits & (0x80 >> i)) && x + i >= 0 && x + i < sw) {
                                        surf[(y + j) * sw + x + i] = c;
                                }
                        }
                }
                x += g->w + 1;
                if (x >= sw) return;
        }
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

/* Seven-segment readout; redraws only the digits that changed. */
static void seg_text(int32_t x, int32_t y, int32_t w, const char *s, char *cache)
{
        static const char digits[] = "0123456789- ";
        /* bit 0 a, 1 b, 2 c, 3 d, 4 e, 5 f, 6 g */
        static const uint8_t segs[] = { 0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F, 0x40, 0 };
        const int32_t h = 15, t = 2, mid = 6;

        for (; *s != '\0'; s++, cache++) {
                const bool punct = (*s == '.' || *s == ':');
                const int32_t step = punct ? 4 : w + 2;
                if (*s != *cache) {
                        *cache = *s;
                        s_begin(step, h, C_LCD_BG);
                        if (*s == '.') {
                                s_rect(0, h - t, t, t, C_LCD_ON);
                        } else if (*s == ':') {
                                s_rect(0, mid - 3, t, t, C_LCD_ON);
                                s_rect(0, mid + t + 1, t, t, C_LCD_ON);
                        } else {
                                const char *p = strchr(digits, *s);
                                const uint8_t m = (p != NULL) ? segs[p - digits] : 0;
                                #define SEGC(b) ((m & (1 << (b))) ? C_LCD_ON : C_LCD_OFF)
                                s_rect(t, 0, w - 2 * t, t, SEGC(0));
                                s_rect(t, mid, w - 2 * t, t, SEGC(6));
                                s_rect(t, h - t, w - 2 * t, t, SEGC(3));
                                s_rect(0, t, t, mid - t, SEGC(5));
                                s_rect(w - t, t, t, mid - t, SEGC(1));
                                s_rect(0, mid + t, t, h - mid - 2 * t, SEGC(4));
                                s_rect(w - t, mid + t, t, h - mid - 2 * t, SEGC(2));
                                #undef SEGC
                        }
                        s_show(x, y);
                }
                x += step;
        }
}

/* ------------------------------------------------------------------ widgets */
enum button_style { B_OFF, B_ON, B_GREEN, B_BLUE, B_DARK };
static const uint8_t button_colors[][4] = {     /* fill, light, shade, text */
        [B_OFF]   = { C_CH3,  C_CH4,   C_SHADOW,  C_TDIM },
        [B_ON]    = { C_OR,   C_WHITE, C_OR_MID,  C_SHADOW },
        [B_GREEN] = { C_GRN,  C_WHITE, C_GRN_DIM, C_SHADOW },
        [B_BLUE]  = { C_BLUE, C_WHITE, C_HDR_LO,  C_SHADOW },
        [B_DARK]  = { C_CH1,  C_CH3,   C_SHADOW,  C_TDIM },
};

static void button(int32_t x, int32_t y, int32_t w, int32_t h, const char *s, enum button_style st)
{
        const uint8_t *c = button_colors[st];
        s_begin(w, h, 0);
        s_bevel(0, 0, w, h, c[0], c[1], c[2]);
        s_text(&CAPS, (w + 1 - text_width(&CAPS, s)) / 2, (h - 7) / 2, s, c[3]);
        s_show(x, y);
}

static void led(uint32_t i, bool on)
{
        s_begin(4, 4, on ? C_GRN : C_GRN_DIM);
        s_show(ui_led_x[i], UI_TOP_Y + 12);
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
        int16_t fader;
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
enum { W_BG = 1, W_GRID, W_BAR, W_DEEP, W_MID, W_BRIGHT, W_CORE, W_LOOPBG, W_LOOP, W_WHITE, W_BLUE, W_INK };
static const uint8_t wave_pal[] = {
        C_VOID, C_WBG, C_GRID, C_GRID_BAR, C_W_DEEP, C_W_MID, C_W_BRIGHT, C_W_CORE,
        C_LOOPBG, C_LOOP, C_WHITE, C_BLUE, C_SHADOW
};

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
                        const uint32_t lv = u->cols[2 * c], lo = u->cols[2 * c + 1];
                        const uint32_t h = (lv * 48 + 127) / 255;
                        const uint32_t hl = (lo * 38 + 127) / 255;
                        const uint8_t cc = (lo * 5 > lv * 4) ? W_DEEP : (lo * 20 > lv * 11) ? W_MID : W_BRIGHT;
                        memset(&col[i][WAVE_H / 2 - h], cc, 2 * h);
                        if (hl > 1) memset(&col[i][WAVE_H / 2 - hl], W_CORE, 2 * hl);
                }
                if (u->loop_on && (c == ls || c == le)) memset(col[i], W_LOOP, WAVE_H);
                else if (in_loop) {
                        memset(col[i], W_LOOP, 3);
                        memset(&col[i][WAVE_H - 3], W_LOOP, 3);
                }
        }

        /* cue and loop markers: a line, and a numbered flag at the start */
        for (uint32_t k = 0; k < t->cue_count; k++) {
                const trackdb_cue_t *q = &t->cues[k];
                if (q->hotcue < 0) continue;
                const uint8_t mc = q->type == CUE_TYPE_LOOP ? W_LOOP : q->type == CUE_TYPE_GRID ? W_WHITE : W_BLUE;
                const int32_t at = (int32_t)(q->start_frame / FRAMES_PER_COL) - strip * 8;
                const int32_t end = at + (int32_t)(q->length_frames / FRAMES_PER_COL);
                const ui_glyph_t *g = glyph(&CAPS, (char)('1' + q->hotcue));
                for (int32_t i = 0; i < 8; i++) {
                        if (i == at || (q->type == CUE_TYPE_LOOP && i == end)) {
                                memset(col[i], mc, WAVE_H);
                        }
                        const int32_t fx = i - at;
                        if (fx >= 0 && fx < 8) {
                                memset(col[i], mc, 11);
                                for (int32_t j = 0; j < 7 && fx >= 2; j++) {
                                        if (g->row[j] & (0x80 >> (fx - 2))) col[i][2 + j] = W_INK;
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
        const int32_t sx = (left - (deck_x[deck] + 5)) & (WAVE_COLS * 8 - 1);
        scroll.wave_x[deck] = (uint16_t)sx;
}

static void overview_draw(uint8_t deck, int32_t from, int32_t to)
{
        const deck_ui_t *u = &dui[deck];
        const trackdb_record_t *t = u->track;

        if (from < 0) from = 0;
        if (to > WAVE_W) to = WAVE_W;
        if (from >= to) return;
        s_begin(to - from, 20, C_WBG);
        for (int32_t px = from; px < to; px++) {
                const uint32_t b = (uint32_t)px * u->nover / WAVE_W;
                const uint32_t lv = u->nover ? u->overview[2 * b] : 0, lo = u->nover ? u->overview[2 * b + 1] : 0;
                int32_t h = (int32_t)((lv * 9 + 127) / 255);
                const bool bright = lo * 20 < lv * 11;
                if (h < 1) h = 1;
                s_rect(px - from, 10 - h, 1, 2 * h, px < u->play_px
                    ? (bright ? C_O_PLAY_HI : C_O_PLAY) : (bright ? C_W_BRIGHT : C_W_MID));
        }
        for (uint32_t k = 0; k < t->cue_count; k++) {
                const trackdb_cue_t *q = &t->cues[k];
                const int32_t cx = (int32_t)((uint64_t)q->start_frame * WAVE_W / t->frames) - from;
                if (q->type == CUE_TYPE_LOOP) {
                        int32_t w = (int32_t)((uint64_t)q->length_frames * WAVE_W / t->frames);
                        s_rect(cx, 0, w < 2 ? 2 : w, 2, C_LOOP);
                } else if (q->hotcue >= 0) {
                        s_rect(cx, 0, 1, 20, q->type == CUE_TYPE_GRID ? C_WHITE : C_BLUE);
                }
        }
        if (u->loop_on) {
                const int32_t lx = (int32_t)((uint64_t)u->loop_start * WAVE_W / t->frames);
                int32_t w = (int32_t)((uint64_t)u->loop_end * WAVE_W / t->frames) - lx;
                if (w < 2) w = 2;
                s_rect(lx - from, 0, w, 4, C_LOOP);
                s_rect(lx - from, 16, w, 4, C_LOOP);
        }
        const int32_t p = u->play_px - from;
        s_rect(p - 1, 0, 1, 20, C_RED);
        s_rect(p + 1, 0, 1, 20, C_RED);
        s_rect(p, 0, 1, 2, C_RED);
        s_rect(p, 18, 1, 2, C_RED);
        s_show(deck_x[deck] + 5 + from, UI_DECK_Y + 174);
}

void ui_deck_loaded(uint8_t deck)
{
        deck_ui_t *u = &dui[deck];
        const int8_t vu = u->vu;

        memset(u, 0, sizeof(*u));
        u->vu = vu;                             /* what is lit stays known */
        u->strip_lo = 1;                        /* empty ring */
        u->fader = -1;
        u->playing = u->synced = u->master = u->focused = -1;
        u->play_px = -10;
        memset(u->loop_lit, -1, sizeof(u->loop_lit));
        s_begin(64, 56, C_CH0);
        s_show(deck_x[deck] + 5, UI_DECK_Y + 5);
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
        if (cover != NULL) {
                const uint16_t *pal = (const uint16_t *)cover;
                for (uint32_t i = 0; i < 128; i++) CRAM[256 * (deck + 1) + 128 + i] = pal[i];
                s_begin(64, 56, 0);
                for (uint32_t i = 0; i < 64 * 56; i++) surf[i] = cover[256 + i] + 128;
        } else {
                s_begin(64, 56, C_CH0);
                s_text(&CAPS, 15, 25, "NO ART", C_TDIM);
        }
        s_show(deck_x[deck] + 5, UI_DECK_Y + 5);
}
/* Coloured by what is stored on them */
static void hotcues_draw(uint8_t deck, const trackdb_record_t *t)
{
        for (int32_t i = 0; i < 8; i++) {
                enum button_style st = B_DARK;
                for (uint32_t k = 0; k < t->cue_count; k++) {
                        if (t->cues[k].hotcue == i) {
                                st = t->cues[k].type == CUE_TYPE_LOOP ? B_GREEN
                                    : t->cues[k].type == CUE_TYPE_GRID ? B_OFF : B_BLUE;
                        }
                }
                const char n[2] = { (char)('1' + i), '\0' };
                button(deck_x[deck] + 93 + i * 18, UI_DECK_Y + 200, 17, 18, n, st);
        }
}

static void deck_text(uint8_t deck, const trackdb_record_t *t)
{
        deck_ui_t *u = &dui[deck];
        const int32_t x = deck_x[deck], y = UI_DECK_Y;
        char s[48];

        u->track = t;
        u->title_w = (uint32_t)text_width(&BIG, t->title);
        u->fpb_x256 = t->bpm_16_16 ? (uint32_t)(((uint64_t)2646000 << 24) / t->bpm_16_16) : 0;

        label(&BIG, x + 76, y + 6, 80, t->title, C_TBRIGHT, C_CH2);
        label(&TEXT, x + 76, y + 25, 80, t->artist, C_TEXT, C_CH2);
        label(&CAPS, x + 76, y + 38, 80, t->label[0] ? t->label : t->album, C_TDIM, C_CH2);
        if (t->year) snprintf(s, sizeof(s), "%u " DOT " %.24s", t->year, t->genre);
        else snprintf(s, sizeof(s), "%.24s", t->genre);
        label(&CAPS, x + 76, y + 50, 80, s, C_CH5, C_CH2);
        label(&TEXT, x + 164, y + 46, 24, t->key < 24 ? key_names[t->key] : "--", C_LCD_ON, C_LCD_BG);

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

/* Level meter beside the channel fader: 37 segments of 4 lines, two bars. */
static void vu_draw(uint8_t deck, int8_t lit)
{
        deck_ui_t *u = &dui[deck];
        const int32_t x = UI_MIXER_X + 70 + (deck ? 1 : -9), y = UI_DECK_Y + 20;

        while (u->vu != lit) {
                const bool on = u->vu < lit;
                const int32_t i = on ? u->vu++ : --u->vu;
                const uint8_t c = !on ? C_CH0 : i > 31 ? C_RED : i > 24 ? C_YEL : C_GRN;
                s_begin(9, 2, C_CH2);
                s_rect(0, 0, 4, 2, c);
                s_rect(5, 0, 4, 2, c);
                s_show(x, y + 147 - 4 * i);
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

static uint32_t deck_draw(const ui_state_t *s, uint8_t i, uint32_t tick)
{
        const deck_t *d = s->deck[i];
        deck_ui_t *u = &dui[i];
        const int32_t x = deck_x[i], y = UI_DECK_Y;
        char t[16];

        if (d->track == NULL) return 0;
        if (u->track != d->track) deck_text(i, d->track);

        /* loop buttons: IN waits for OUT in blue; a running loop is green */
        const uint32_t half = deck_loop_half_beats(d);
        for (uint32_t k = 0; k < 9; k++) {
                const int8_t st = k < 2 ? (d->loop.on ? B_GREEN : k == 0 && deck_held(d) ? B_BLUE : B_DARK)
                    : half == 1u << (k - 2) ? B_GREEN : B_DARK;
                if (st != u->loop_lit[k]) {
                        u->loop_lit[k] = st;
                        button(x + ui_loop_button[k].x, y + 221, ui_loop_button[k].w, 18, ui_loop_button[k].name,
                            (enum button_style)st);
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
        seg_text(x + 164, y + 7, 7, t, u->time);
        const uint32_t bpm = deck_bpm_x100(d);
        snprintf(t, sizeof(t), "%3lu.%02lu", bpm / 100 % 1000, bpm % 100);
        seg_text(x + 164, y + 26, 7, t, u->bpm);
        const int32_t p = d->pitch_x100, pa = p < 0 ? -p : p;
        snprintf(t, sizeof(t), "%s%ld.%02ld%c", p < 0 ? "-" : p ? "+" : "", pa / 100, pa % 100, '%');
        if (changed(u->pitch, sizeof(u->pitch), t)) {
                label_right(&CAPS, x + 233, y + 47, 42, t, p ? C_LCD_ON : C_OR_MID, C_LCD_BG);
        }
        if (u->fader != p) {
                u->fader = (int16_t)p;
                s_begin(15, 120, C_CH2);
                s_rect(0, 55, 15, 2, C_OR_MID);
                for (int32_t ty = 3; ty < 117; ty += 8) {
                        s_rect(1, ty, 2, 2, C_CH4);
                        s_rect(12, ty, 2, 2, C_CH4);
                }
                s_rect(6, 0, 3, 120, C_SHADOW);
                const int32_t cy = 55 + p * 110 / 1600;
                s_bevel(2, cy, 11, 10, C_CH5, C_WHITE, C_CH3);
                s_rect(3, cy + 4, 9, 2, C_SHADOW);
                s_show(x + 241, y + 68);
        }

        /* buttons and badge */
        if (u->playing != d->playing) {
                u->playing = d->playing;
                s_begin(26, 39, 0);
                s_bevel(0, 0, 26, 39, d->playing ? C_GRN : C_CH3, d->playing ? C_WHITE : C_CH4,
                    d->playing ? C_GRN_DIM : C_SHADOW);
                for (int32_t k = 0; k < 12; k++) {
                        s_rect(10, 13 + k, (k < 11 - k ? k : 11 - k) * 7 / 6 + 1, 1, d->playing ? C_SHADOW : C_TDIM);
                }
                s_show(x + 31, y + 200);
        }
        if (u->synced != s->synced[i]) {
                u->synced = s->synced[i];
                button(x + 60, y + 200, 30, 18, "SYNC", s->synced[i] ? B_ON : B_OFF);
        }
        if (u->master != (s->master == i)) {
                u->master = s->master == i;
                button(x + 60, y + 221, 30, 18, "MST", u->master ? B_ON : B_OFF);
        }
        if (u->focused != (s->focus == i)) {
                u->focused = s->focus == i;
                const uint8_t accent = i ? C_BLUE : C_OR;
                s_begin(17, 20, 0);
                if (u->focused) s_bevel(0, 0, 17, 20, accent, C_WHITE, C_SHADOW);
                else s_bevel(0, 0, 17, 20, C_CH1, C_CH3, C_SHADOW);
                s_text(&BIG, 6, 4, i ? "B" : "A", u->focused ? C_SHADOW : accent);
                s_show(x + 240, y + 3);
        }

        /* titles that don't fit scroll past: rest 2 s, then 15 pixels a second */
        if (u->title_w > 80 && (tick & 3) == 0) {
                const int32_t span = (int32_t)u->title_w + 24;
                int32_t off = (int32_t)(u->title_t++ % (uint32_t)(span + 30)) - 30;
                if (off >= -1) {
                        if (off < 0) off = 0;
                        s_begin(80, 14, C_CH2);
                        s_text(&BIG, -off, 0, u->track->title, C_TBRIGHT);
                        s_text(&BIG, span - off, 0, u->track->title, C_TBRIGHT);
                        s_show(x + 76, y + 6);
                }
        }

        const uint32_t level = deck_level(i, d, pos);
        const int8_t target = (int8_t)(level * 37 / 255);
        /* fast up, slow down */
        vu_draw(i, target >= u->vu ? target : (int8_t)(u->vu - 1));
        return level;
}

/* ------------------------------------------------------------------ library */
static void list_row(const ui_state_t *s, uint32_t row, uint32_t idx)
{
        const int32_t w = UI_LIST_W, y = UI_LIST_Y + (int32_t)row * 14;
        #define COL(n) (ui_list_col[n] - UI_LIST_X)
        char t[16];

        if (idx >= s->db->count) {
                s_begin(w, 14, (row & 1) ? C_STRIPE : C_CH0);
                s_show(UI_LIST_X, y);
                return;
        }
        const trackdb_record_t *r = (const trackdb_record_t *)(s->db + 1) + idx;
        const bool sel = idx == s->sel;
        const uint8_t tc = sel ? C_TBRIGHT : C_TEXT;

        s_begin(w, 14, sel ? C_SEL : (row & 1) ? C_STRIPE : C_CH0);
        if (sel) s_rect(0, 0, 3, 14, C_OR);
        for (int32_t i = 1; i >= 0; i--) {
                if (s->deck[i]->track == r) {
                        s_rect(COL(0), 2, 9, 10, i ? C_BLUE : C_OR);
                        s_text(&CAPS, COL(0) + 2, 4, i ? "B" : "A", C_SHADOW);
                }
        }
        snprintf(t, sizeof(t), "%02lu", idx + 1);
        s_text(&CAPS, COL(1), 4, t, C_TDIM);
        if (s->thumbs != NULL && (r->flags & TRACK_F_HAS_COVER)) {
                const uint8_t *th = s->thumbs + idx * UI_THUMB_BYTES;
                for (uint32_t i = 0; i < 8; i++) {
                        CRAM[PAL_THUMBS + row * 8 + i] = ((const uint16_t *)th)[i];
                }
                for (int32_t j = 0; j < 12; j++) {
                        for (int32_t i = 0; i < 14; i++) {
                                surf[(j + 1) * sw + COL(2) + i] = (uint8_t)(PAL_THUMBS + row * 8 + th[16 + j * 14 + i]);
                        }
                }
        }
        s_text_fit(&TEXT, COL(3), 3, r->title, tc, 126);
        s_text_fit(&TEXT, COL(4), 3, r->artist, tc, 106);
        const uint32_t bpm = (uint32_t)(((uint64_t)r->bpm_16_16 * 100 + 32768) >> 16);
        snprintf(t, sizeof(t), "%lu.%02lu", bpm / 100, bpm % 100);
        s_text(&CAPS, COL(5), 4, t, tc);
        s_text(&TEXT, COL(6), 3, r->key < 24 ? key_names[r->key] : "-", tc);
        const uint32_t secs = r->frames / r->sample_rate;
        snprintf(t, sizeof(t), "%lu:%02lu", secs / 60, secs % 60);
        s_text(&CAPS, COL(7), 4, t, tc);
        s_text_fit(&TEXT, COL(8), 3, r->label, sel ? C_TEXT : C_TDIM, 114);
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
                s_begin(6, UI_LIST_ROWS * 14, C_CH1);
                s_bevel(0, (int32_t)top * UI_LIST_ROWS * 14 / n, 6, UI_LIST_ROWS * UI_LIST_ROWS * 14 / n, C_CH4, C_CH5, C_CH3);
                s_show(677, UI_LIST_Y);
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
        s_begin(560, 7, C_CH1);
        s_text(&CAPS, 0, 0, s, C_TDIM);
        s_show(23, 465);
}

static void top_bar(const ui_state_t *s, uint32_t tick, uint32_t level)
{
        static char master[8], clock[8];
        static uint8_t cpu = 255, out = 255, leds = 255;
        static uint32_t cd_seen, cd_lit;
        char t[16];

        const uint32_t bpm = deck_bpm_x100(s->deck[s->master]);
        snprintf(t, sizeof(t), "%3lu.%02lu", bpm / 100 % 1000, bpm % 100);
        seg_text(UI_MASTER_X + 4, UI_TOP_Y + 7, 8, t, master);

        if ((tick & 31) == 0) {
                const smpc_time_t *bcd = smpc_rtc_time_get();   /* packed BCD */
                snprintf(t, sizeof(t), "%02x%c%02x", bcd->hours, (tick & 32) ? ':' : ' ', bcd->minutes);
                t[2] = ':';
                seg_text(UI_CLOCK_X + 4, UI_TOP_Y + 7, 8, t, clock);

                const uint8_t w = (uint8_t)(s->cpu_pct * 42 / 100);
                if (w != cpu) {
                        cpu = w;
                        s_begin(42, 6, C_CH0);
                        s_rect(0, 0, w, 6, s->cpu_pct > 85 ? C_RED : C_OR_MID);
                        s_show(UI_METER_X + 20, UI_TOP_Y + 12);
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
                led(0, l & 1);
                led(1, l & 2);
                led(2, false);
        }
        const uint8_t o = (uint8_t)(level * 12 / 256);
        if (o != out) {
                out = o;
                s_begin(47, 10, C_CH1);
                for (int32_t k = 0; k < 12; k++) {
                        const uint8_t c = k >= o ? C_CH0 : k > 9 ? C_RED : k > 7 ? C_YEL : C_GRN;
                        s_rect(k * 4, 0, 3, 4, c);
                        s_rect(k * 4, 6, 3, 4, c);
                }
                s_show(UI_METER_X + 94, UI_TOP_Y + 8);
        }
}

static void volume_draw(uint8_t deck, uint8_t v)
{
        s_begin(13, 150, C_CH2);
        for (int32_t ty = 3; ty < 147; ty += 8) {
                s_rect(0, ty, 2, 2, C_CH4);
                s_rect(11, ty, 2, 2, C_CH4);
        }
        s_rect(5, 0, 3, 150, C_SHADOW);
        s_bevel(1, v, 11, 10, C_CH5, C_WHITE, C_CH3);
        s_rect(2, v + 4, 9, 2, C_SHADOW);
        s_show(UI_MIXER_X + (deck ? 81 : 46), UI_DECK_Y + 20);
}

static int32_t knob_x(uint8_t deck) { return UI_MIXER_X + (deck ? 128 : 12); }      /* centres */
static int32_t knob_y(uint8_t k) { return UI_DECK_Y + 33 + k * 30; }

static void knob_draw(uint8_t deck, uint8_t k, int8_t v)
{
        const uint8_t *f = ui_knob[(v + 64) * (UI_KNOB_FRAMES - 1) / 128];
        s_begin(UI_KNOB_W, UI_KNOB_H, 0);
        for (uint32_t i = 0; i < UI_KNOB_W * UI_KNOB_H; i++) surf[i] = (deck && f[i] == C_OR) ? C_BLUE : f[i];
        s_show(knob_x(deck) - 11, knob_y(k) - 12);
}

static void kill_draw(uint8_t deck, uint8_t k, bool on)
{
        s_begin(4, 4, deck ? (on ? C_BLUE : C_BLUE_DIM) : (on ? C_OR : C_OR_OFF));
        s_show(UI_MIXER_X + (deck ? 113 : 24), knob_y(k) + 4);
}

/* ------------------------------------------------------------------ effects */
static int32_t fx_knob_x(uint8_t deck, uint8_t k) { return deck_x[deck] + 104 + k * 46; }       /* centres */

static void fx_name_draw(uint8_t deck, uint8_t type, bool on)
{
        const char *name = fx_name(type);
        s_begin(54, 14, C_LCD_BG);
        s_text(&BIG, (54 - text_width(&BIG, name)) / 2, 0, name, on ? C_LCD_ON : C_OR_MID);
        for (int32_t i = 0; i < 3; i++) {                /* arrows: the effect before, the next */
                s_rect(i, 6 - i, 1, 2 * i + 1, C_OR_MID);
                s_rect(53 - i, 6 - i, 1, 2 * i + 1, C_OR_MID);
        }
        s_show(deck_x[deck] + 36, UI_FX_Y + 9);
}

static void fx_knob_draw(uint8_t deck, uint8_t k, int8_t v)
{
        const uint8_t *f = ui_knob_up[(v + 64) * (UI_KNOB_FRAMES - 1) / 128];
        s_begin(UI_KNOB_W, UI_KNOB_H, 0);
        for (uint32_t i = 0; i < UI_KNOB_W * UI_KNOB_H; i++) surf[i] = (deck && f[i] == C_OR) ? C_BLUE : f[i];
        s_show(fx_knob_x(deck, k) - 11, UI_FX_Y + 3);
}

static void fx_draw(const ui_state_t *s, uint8_t d)
{
        static struct { uint8_t type, on; int8_t knob[3]; } shown[2] = { { 255, 2, { 127, 127, 127 } }, { 255, 2, { 127, 127, 127 } } };
        const bool type = shown[d].type != s->fx_type[d], on = shown[d].on != s->fx_on[d];

        if (type || on) fx_name_draw(d, s->fx_type[d], s->fx_on[d]);
        if (on) button(deck_x[d] + 232, UI_FX_Y + 7, 25, 18, "ON", s->fx_on[d] ? (d ? B_BLUE : B_ON) : B_OFF);
        for (uint8_t k = 0; k < 3; k++) {
                if (type) label(&CAPS, fx_knob_x(d, k) + 12, UI_FX_Y + 13, 23, fx_knob_name(s->fx_type[d], k), C_TDIM, C_CH2);
                if (shown[d].knob[k] != s->fx_knob[d][k]) fx_knob_draw(d, k, shown[d].knob[k] = s->fx_knob[d][k]);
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
                const int32_t x = deck_x[d], y = UI_DECK_Y;
                control(UI_FOCUS, d, 0, x + 240, y + 3, 17, 20, NULL);
                control(UI_WAVE, d, 0, x + 5, y + 68, 230, 100, NULL);
                control(UI_SEEK, d, 0, x + 4, y + 172, 232, 24, NULL);
                control(UI_TEMPO, d, 0, x + 241, y + 68, 15, 120, NULL);
                control(UI_CUE, d, 0, x + 4, y + 200, 24, 18, NULL);
                control(UI_CUE_PLAY, d, 0, x + 4, y + 221, 24, 18, NULL);
                control(UI_PLAY, d, 0, x + 31, y + 200, 26, 39, NULL);
                control(UI_SYNC, d, 0, x + 60, y + 200, 30, 18, NULL);
                control(UI_MASTER, d, 0, x + 60, y + 221, 30, 18, NULL);
                for (uint8_t i = 0; i < 8; i++) control(UI_HOTCUE, d, i, x + 93 + i * 18, y + 200, 17, 18, NULL);
                for (uint8_t k = 0; k < 9; k++) {
                        control(k == 0 ? UI_LOOP_IN : k == 1 ? UI_LOOP_OUT : UI_LOOP, d, k < 2 ? 0 : (uint8_t)(1 << (k - 2)),
                            x + ui_loop_button[k].x, y + 221, ui_loop_button[k].w, 18, NULL);
                }
                control(UI_VOLUME, d, 0, UI_MIXER_X + (d ? 81 : 46), y + 20, 13, 150, NULL);
                control(UI_FX_NAME, d, 0, x + 34, UI_FX_Y + 5, 29, 22, NULL);
                control(UI_FX_NAME, d, 1, x + 63, UI_FX_Y + 5, 30, 22, NULL);
                for (uint8_t k = 0; k < 3; k++) control(UI_FX_KNOB, d, k, fx_knob_x(d, k) - 11, UI_FX_Y + 3, 23, 26, NULL);
                control(UI_FX_ON, d, 0, x + 232, UI_FX_Y + 7, 25, 18, NULL);
                for (uint8_t k = 0; k < UI_KNOBS; k++) {
                        control(UI_KNOB, d, k, knob_x(d) - 11, knob_y(k) - 12, 23, 25, NULL);
                        if (k >= UI_HI && k <= UI_LOW) {
                                control(UI_KILL, d, k, UI_MIXER_X + (d ? 95 : 23), knob_y(k) - 9, 22, 20, NULL);
                        }
                }
        }
        control(UI_XFADE, 0, 0, UI_MIXER_X + 34, UI_DECK_Y + 220, 73, 12, NULL);
        for (uint8_t r = 0; r < UI_LIST_ROWS; r++) {
                control(UI_ROW, 0, r, UI_LIST_X, UI_LIST_Y + r * 14, UI_LIST_W, 14, NULL);
        }
        control(UI_SCROLL, 0, 0, 677, UI_LIST_Y, 6, UI_LIST_ROWS * 14, NULL);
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
        const uint32_t la = deck_draw(s, 0, tick);
        const uint32_t lb = deck_draw(s, 1, tick);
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

        if (s->xfade != xfade) {
                xfade = s->xfade;
                s_begin(73, 12, C_CH2);
                s_rect(0, 5, 72, 2, C_SHADOW);
                for (int32_t k = 0; k <= 72; k += 9) {
                        s_rect(k, 0, 1, 2, C_CH4);
                        s_rect(k, 10, 1, 2, C_CH4);
                }
                const int32_t cx = xfade * 62 / s->xfade_max;
                s_bevel(cx, 0, 10, 12, C_CH5, C_WHITE, C_CH3);
                s_rect(cx + 4, 2, 2, 8, C_SHADOW);
                s_show(UI_MIXER_X + 34, UI_DECK_Y + 220);
        }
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
                                        const uint32_t x0 = deck_x[d] + 5u, y0 = UI_DECK_Y + 5;
                                        if (cx * 8 + 7 >= x0 && cx * 8 < x0 + 64 && cy * 8 + 7 >= y0 && cy * 8 < y0 + 56) {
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
         * banks, so the first three panel cells (a corner of the rack ear,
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
        CRAM[PAL_CURSOR + 1] = pal[C_SHADOW];
        CRAM[PAL_CURSOR + 2] = pal[C_WHITE];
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
                        const uint32_t r = (cy + 64 - WAVE_Y / 8) % 64;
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
