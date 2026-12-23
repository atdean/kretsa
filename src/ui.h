/*
 * Kretsa UI: 704x480 interlaced, all on VDP2.
 *
 *   NBG0  the panels. 8x8 256-colour cells, every cell with its own pixels in
 *         VRAM, so it works as a framebuffer. Static art comes from UI.BIN
 *         (tools/mockup/build_ui.py); live parts are redrawn when they change.
 *   NBG1  deck A's waveform, NBG2 deck B's: 512-pixel rings, hardware
 *         scrolled behind transparent holes in NBG0.
 *   NBG3  the mouse cursor, on top of everything.
 */
#ifndef KRETSA_UI_H
#define KRETSA_UI_H

#include <stdbool.h>
#include <stdint.h>

#include "deck.h"
#include "trackdb.h"

#define UI_COVER_BYTES 2560     /* Tnnn.CVP */
#define UI_THUMB_BYTES 188      /* per track in THUMBS.BIN */
#define UI_LIST_ROWS   8
#define UI_CAP         11       /* a vertical fader's cap: it travels its control's height less this */

/* What a control does. The UI only knows where they are; main.c acts. */
enum ui_action {
        UI_LATER,                       /* not implemented: name says what */
        UI_FOCUS, UI_PLAY, UI_CUE, UI_CUE_PLAY, UI_SYNC, UI_MASTER,
        UI_HOTCUE,                      /* arg = 0-7 */
        UI_LOOP_IN, UI_LOOP_OUT,
        UI_WAVE,                        /* the waveform under the playhead */
        UI_LOOP,                        /* arg = length in half beats */
        UI_SEEK, UI_TEMPO, UI_VOLUME, UI_XFADE,
        UI_KNOB,                        /* arg = enum ui_knob */
        UI_KILL,                        /* arg = UI_HI .. UI_LOW */
        UI_FX_NAME,                     /* arg = 0: the effect before, 1: the next */
        UI_FX_KNOB,                     /* arg = 0-2 */
        UI_FX_ON,
        UI_ROW,                         /* arg = 0-7, visible row */
        UI_SCROLL
};

enum ui_knob { UI_GAIN, UI_HI, UI_MID, UI_LOW, UI_FILTER, UI_KNOBS };

typedef struct {
        uint8_t action, deck, arg;
        int16_t x, y, w, h;
        const char *name;
} ui_control_t;

/* Control under a point, or NULL. */
const ui_control_t *ui_hit(int32_t x, int32_t y);

typedef struct {
        deck_t *deck[2];
        bool synced[2];
        uint8_t master;                 /* deck the other one follows */
        uint8_t focus;                  /* deck the pad controls */
        uint8_t xfade, xfade_max;
        uint8_t volume[2];              /* channel faders, down from the top: 0-140 */
        int8_t knob[2][UI_KNOBS];       /* -64 .. +64 */
        bool kill[2][UI_KNOBS];         /* HI, MID, LOW */
        uint8_t fx_type[2];             /* see dsp.h */
        bool fx_on[2];
        int8_t fx_knob[2][3];           /* -64 .. +64 */
        int16_t cursor_x, cursor_y;
        const ui_control_t *hover;      /* outlined; NULL = none */
        bool pressed;                   /* ... in orange while held down */
        const trackdb_header_t *db;
        const uint8_t *thumbs;          /* NULL = none */
        uint32_t sel, top;              /* selected track, first one listed */
        uint8_t cpu_pct;
        bool cart_ok;
} ui_state_t;

/* user_init: video mode. */
void ui_video_init(void);
/* Unpack UI.BIN into VRAM and switch the layers on. False if not a UI.BIN. */
bool ui_init(const void *ui_bin);
/* Message in the status bar. */
void ui_notice(const char *s);
/* The deck has a new track. Its waveform and cover follow when they are read;
 * the waveform file stays in use, the cover is copied (NULL = there is none). */
void ui_deck_loaded(uint8_t deck);
void ui_deck_waveform(uint8_t deck, const uint8_t *wfm);
void ui_deck_cover(uint8_t deck, const uint8_t *cover);
/* The track's hot cues have changed. */
void ui_deck_cues(uint8_t deck);
/* Once per frame: draw whatever changed. */
void ui_update(const ui_state_t *s);
/* First thing in the VBlank handler: move the layers. No vdp2_sync() needed
 * (or wanted) once the UI runs. */
void ui_vblank(void);

#endif
