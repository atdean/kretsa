/*
 * Kretsa UI: 704x480 interlaced, all on VDP2.
 *
 *   NBG0  the panels. 8x8 256-colour cells, every cell with its own pixels in
 *         VRAM, so it works as a framebuffer. Static art comes from UI.BIN
 *         (tools/mockup/build_ui.py); live parts are redrawn when they change.
 *   NBG1  deck A's waveform, NBG2 deck B's: 512-pixel rings, hardware
 *         scrolled behind transparent holes in NBG0.
 */
#ifndef KRETSA_UI_H
#define KRETSA_UI_H

#include <stdbool.h>
#include <stdint.h>

#include "deck.h"
#include "trackdb.h"

#define UI_COVER_BYTES 3840     /* Tnnn.CVP */
#define UI_THUMB_BYTES 192      /* per track in THUMBS.BIN */
#define UI_LIST_ROWS   7

typedef struct {
        deck_t *deck[2];
        bool synced[2];
        uint8_t master;                 /* deck the other one follows */
        uint8_t focus;                  /* deck the pad controls */
        uint8_t xfade, xfade_max;
        const trackdb_header_t *db;
        const uint8_t *thumbs;          /* NULL = none */
        uint32_t sel;                   /* selected library row */
        uint8_t cpu_pct;
        bool cart_ok;
} ui_state_t;

/* user_init: video mode. */
void ui_video_init(void);
/* Unpack UI.BIN into VRAM and switch the layers on. False if not a UI.BIN. */
bool ui_init(const void *ui_bin);
/* Message in the status bar. */
void ui_notice(const char *s);
/* A track was loaded: its waveform file (stays in use) and cover, or NULL. */
void ui_deck_loaded(uint8_t deck, const uint8_t *wfm, const uint8_t *cover);
/* Once per frame: draw whatever changed. The caller does vdp2_sync(). */
void ui_update(const ui_state_t *s);

#endif
