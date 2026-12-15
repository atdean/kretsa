/*
 * Kretsa deck: streams an SDA ADPCM track from CD through cart RAM, decodes
 * it on the master SH-2 and plays it on two SCSP slots (left, right) that
 * loop over ring buffers in sound RAM. The SCSP does the pitch (OCT/FNS).
 *
 *   CD --(main loop, cd_block_sectors_read)--> cart ring (2 MB, 1024 blocks)
 *   cart ring --(VBlank-IN: ADPCM decode)--> sound RAM rings (4 x 4096 samples)
 *   sound RAM rings --(SCSP slots, looping)--> DAC
 *
 * The SCSP's CA register says which 4096-sample segment a slot is playing;
 * every VBlank the decoder refills the segments the slot has finished with.
 */
#ifndef KRETSA_DECK_H
#define KRETSA_DECK_H

#include <stdbool.h>
#include <stdint.h>

#include "trackdb.h"

#define DECK_SEG_SAMPLES   4096
#define DECK_SEGS          4
#define DECK_RING_SAMPLES  (DECK_SEG_SAMPLES * DECK_SEGS)
#define DECK_CART_BLOCKS   1024            /* 2 MB of cart = 47 s of audio */
#define DECK_READ_BLOCKS   16              /* CD read size: 32 KB, ~120 ms */

typedef struct deck_stats {
        uint32_t underruns;                /* blocks the decoder found missing */
        uint32_t cd_reads;
        uint32_t cd_errors;
        uint32_t decode_us_max;            /* worst segment decode time */
} deck_stats_t;

typedef struct deck {
        /* track */
        const trackdb_record_t *track;
        uint32_t fad;                      /* first sector of the .ADP file */
        uint32_t blocks;                   /* blocks in the file */
        uint32_t frames;                   /* frames of audio */

        /* hardware */
        uint8_t slot_l, slot_r;            /* SCSP slots */
        uint32_t ram_l, ram_r;             /* sound RAM byte offsets of the rings */
        uint8_t *cart;                     /* cart ring base */

        /* streaming state, shared between main loop and VBlank handler */
        volatile bool active;              /* VBlank handler services the deck */
        volatile bool playing;
        volatile uint32_t fill_block;      /* next block the CD reader will load */
        volatile uint32_t decode_block;    /* block the decoder is in */

        /* decoder (VBlank handler only while active) */
        uint32_t frame;                    /* next frame to decode */
        uint16_t in_block;                 /* frame within decode_block */
        int16_t lp, rp;
        uint8_t li, ri;
        uint8_t write_seg;                 /* next ring segment to fill */
        uint32_t seg_frame[DECK_SEGS];     /* first track frame in each segment */

        int16_t pitch_x100;                /* pitch in 1/100 % (e.g. 120 = +1.20 %) */
        deck_stats_t stats;
} deck_t;

/* Once, from user_init: halt the sound CPU and take over the SCSP. */
void deck_audio_init(void);

void deck_init(deck_t *d, uint8_t slot_l, uint8_t slot_r, uint32_t ram_offset,
    uint8_t *cart);
void deck_load(deck_t *d, const trackdb_record_t *track, uint32_t fad);

/* Main loop: keep the cart ring topped up from CD. Blocks while it reads. */
void deck_stream(deck_t *d);
/* VBlank-IN: refill finished ring segments. */
void deck_service(deck_t *d);

void deck_play(deck_t *d);
void deck_pause(deck_t *d);
void deck_seek(deck_t *d, uint32_t frame);
void deck_pitch_set(deck_t *d, int16_t pitch_x100);

/* Frame now being heard (segment accuracy, ~93 ms). */
uint32_t deck_position(const deck_t *d);
/* Seconds of audio buffered in cart RAM ahead of the decoder, x10. */
uint32_t deck_buffered_x10(const deck_t *d);

#endif
