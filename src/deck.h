/*
 * Kretsa deck: streams an SDA ADPCM track from CD through cart RAM, decodes
 * it on the master SH-2 and plays it on two SCSP slots (left, right) that
 * loop over ring buffers in sound RAM. The SCSP does the pitch (OCT/FNS).
 *
 *   CD --(VBlank-IN + SH-2 DMA, background reads)--> cart ring (1.5 MB, 768 blocks)
 *   cart ring --(VBlank-IN: ADPCM decode)--> work RAM --(SCU DMA)-->
 *       sound RAM rings (4 x 4096 samples)
 *   sound RAM rings --(SCSP slots, looping)--> DAC
 *
 * The SCSP's CA register says which 4096-sample segment a slot is playing;
 * the VBlank handler refills the segments the slot has finished with, one
 * deck per VBlank (see decks_service).
 */
#ifndef KRETSA_DECK_H
#define KRETSA_DECK_H

#include <stdbool.h>
#include <stdint.h>

#include "trackdb.h"

#define DECK_SEG_SAMPLES   4096
#define DECK_SEGS          4
#define DECK_RING_SAMPLES  (DECK_SEG_SAMPLES * DECK_SEGS)
#define DECK_CART_BLOCKS   768             /* cart ring: 1.5 MB = 35 s of audio */
#define DECK_CUES          8               /* and the start of each hot cue, ... */
#define DECK_CUE_BLOCKS    32              /* ... 64 KB = 1.5 s */
#define DECK_PRIME_BLOCKS  48              /* background read while a deck is low: 96 KB, 2.2 s */
#define DECK_LOW_BLOCKS    108             /* 5 s */
#define DECK_URGENT_BLOCKS 28              /* 1.3 s: a playing deck this low goes before anything */
#define DECK_READ_BLOCKS   64              /* background read: 128 KB, 3 s of audio, few seeks */
#define CD_TIMEOUT_VBLANKS 90              /* 1.5 s without a sector: start the read again */
#define CD_COPY_SECTORS    16              /* most sectors copied per main-loop pass */
#define DECK_KEEP_BLOCKS   48              /* played blocks that stay in the cart: 2.2 s */
#define DECK_LOOP_BLOCKS   560             /* longest loop: 25 s */
#define DECK_LOOP_MIN      4096            /* shortest loop, in frames: 93 ms */
#define DECK_START_BLOCKS  12              /* blocks that must be there to start (0.5 s) */
#define DECK_FETCH_BLOCKS  40              /* blocking read after a cold seek: 80 KB, 1.8 s */
#define DECK_RING_STRIDE   0x9000          /* sound RAM per ring: 32 KB, a guard sample, slack */
#define DECK_PITCH_MAX     800             /* +-8 % */
#define DECK_CART_BYTES    ((DECK_CART_BLOCKS + DECK_CUES * DECK_CUE_BLOCKS) * 2048)

typedef struct deck_stats {
        uint32_t underruns;                /* blocks the decoder found missing */
        uint32_t cd_reads;
        uint32_t cd_errors;
        uint32_t decode_us_max;            /* worst segment decode time */
        uint32_t decode_us;                /* latest segment decode time */
} deck_stats_t;

typedef struct deck {
        /* track */
        const trackdb_record_t *track;
        uint32_t fad;                      /* first sector of the .ADP file */
        uint32_t blocks;                   /* blocks in the file */
        uint32_t frames;                   /* frames of audio */

        /* hardware */
        uint8_t slot[2][2];                /* SCSP slots: [bank][left/right] */
        uint32_t ram[2][2];                /* sound RAM byte offsets of their rings */
        volatile uint8_t bank;             /* the bank being heard (or prepared) */
        uint16_t rate_word;                /* OCT/FNS in the slots now */
        uint8_t *cart;                     /* cart ring base */
        uint32_t origin;                   /* ring slot of the track's block 0 */
        uint32_t floor_block;              /* older blocks than this are gone from the ring */
        int16_t (*stage)[2][DECK_SEG_SAMPLES]; /* decoded segments awaiting DMA */

        /* streaming state, shared between main program and VBlank handler */
        volatile bool playing;             /* audible; the position clock runs */
        volatile bool feeding;             /* VBlank handler refills the ring */
        volatile uint32_t fill_block;      /* next block the CD reader will load */
        volatile uint32_t decode_block;    /* block the decoder is in */

        /* decoder (VBlank handler only while active) */
        uint32_t frame;                    /* next frame to decode */
        uint16_t in_block;                 /* frame within decode_block */
        int16_t lp, rp;
        uint8_t li, ri;
        uint8_t write_seg;                 /* next ring segment to fill */
        volatile uint8_t play_seg;         /* segment being heard, from SCSP CA */
        volatile uint32_t start_vblank;
        volatile uint32_t pos;             /* frame being heard, advanced every VBlank */
        uint32_t pos_frac, pos_inc;        /* 16.16 */
        volatile bool launch_set;          /* a prepared start is waiting for its VBlank */
        uint32_t launch_at, launch_frame;
        uint32_t seg_frame[DECK_SEGS];     /* first track frame in each segment */

        /* Loop: the decoder goes from end - 1 straight to start. The cart keeps
         * everything from start (or from hold_block) on. */
        struct {
                volatile bool on;
                uint32_t start, end;
                bool saved;                /* the decoder's state at start, once it has been there: */
                uint16_t in_block;
                int16_t lp, rp;
                uint8_t li, ri;
        } loop;
        volatile uint32_t hold_block;      /* a loop may start here soon; DECK_NO_HOLD = none */
        /* The start of each hot cue, read once the track is loaded. `cue` is the
         * one last jumped to: its blocks come from there, not from the ring. */
        struct { uint32_t first, end; volatile uint32_t got; } cues[DECK_CUES];
        int8_t cue;                        /* -1 = none */
        uint8_t cues_stale;                /* bit k: cue k changed, its store isn't yet */
        bool seg_wrap[DECK_SEGS];          /* the loop wraps inside this segment */

        /* the track being loaded, next to the one still playing */
        struct {
                const trackdb_record_t *volatile track;   /* NULL = none */
                uint32_t fad, origin, need, first;        /* blocks first to need - 1 */
                volatile uint32_t got;
        } next;
        bool swapping;                     /* new track set up, old one still heard */

        int16_t pitch_x100;                /* pitch in 1/100 % (e.g. 120 = +1.20 %) */
        int16_t bend_x100;                 /* temporary extra: platter nudge, beat lock */
        int8_t trim_tl;                    /* GAIN knob: louder, in the same steps */
        uint8_t fader_tl;                  /* extra attenuation from the mixer, 0.375 dB steps */
        deck_stats_t stats;
} deck_t;

#define DECK_NO_HOLD       UINT32_MAX

/* Level: TL = headroom + autogain + fader. 16 steps = 6 dB of headroom so two
 * decks at full level don't clip the SCSP mix. 255 = off. */
#define DECK_HEADROOM_TL   16
#define DECK_TL_OFF        255

/* Once, from user_init: halt the sound CPU and take over the SCSP. */
void deck_audio_init(void);

/* Takes four SCSP slots and 4 * DECK_RING_STRIDE bytes of sound RAM. */
void deck_init(deck_t *d, uint8_t first_slot, uint32_t ram_offset, uint8_t *cart);
/* Change tracks without stopping the music: begin reads the new track's start
 * in the background while the old one plays on; once ready, commit makes it
 * the deck's track. Follow with deck_start() (takes over without a gap) if the
 * deck was playing, else deck_seek(). */
void deck_load_begin(deck_t *d, const trackdb_record_t *track, uint32_t fad);
bool deck_load_ready(const deck_t *d);
/* The same for a far jump in the deck's own track: is the audio around this
 * frame in the cart? If not, read it in the background, then commit. */
bool deck_has(const deck_t *d, uint32_t frame);
void deck_jump_begin(deck_t *d, uint32_t frame);
void deck_load_cancel(deck_t *d);
/* Or, if the frame is a hot cue whose start is stored already: move the deck's
 * buffer there. Follow with deck_start() or deck_seek(), at once. */
bool deck_cue_enter(deck_t *d, uint32_t frame);
void deck_load_commit(deck_t *d);
/* The track's hot cue k was set, moved or removed: store its start anew. */
void deck_cue_changed(deck_t *d, uint32_t k);
/* Once per frame. */
void deck_cues_update(deck_t *d);
/* Show a stopped deck at another place, without preparing to play there: that
 * takes a deck_seek() (or jump) when it has arrived. */
void deck_scrub(deck_t *d, uint32_t frame);

/* Read a file in the background, after anything the decks need. dst must have
 * room for whole 2 KB sectors. */
typedef struct cd_file {
        uint32_t fad, blocks;
        uint8_t *dst;
        volatile uint32_t got;
        volatile bool done;
} cd_file_t;
void cd_file_request(cd_file_t *f, uint32_t fad, void *dst, uint32_t bytes);
void cd_file_cancel(cd_file_t *f);

/* VBlank-IN: refill finished ring segments of all decks, then move CD reads
 * along. Runs whatever the main program is doing. */
void decks_service(deck_t *const decks[], uint32_t count);

void deck_play(deck_t *d);                 /* from where it is */
void deck_pause(deck_t *d);
void deck_seek(deck_t *d, uint32_t frame); /* keeps playing if it was */
/* Play from a frame, gapless if already playing. With ref (a playing deck),
 * shift the point by up to half a beat so the two decks' beats coincide; ref
 * may be d itself: it keeps the beat it had. Blocks for half a second if the
 * audio isn't in the cart (see deck_has).
 * Returns once it is prepared; it happens up to a tenth of a second later. */
void deck_start(deck_t *d, uint32_t frame, const deck_t *ref);
/* The same, looping from that frame on. False if the loop isn't possible (see
 * deck_loop_set): then it plays without. */
bool deck_start_loop(deck_t *d, uint32_t frame, uint32_t length, const deck_t *ref);
/* Loop from start up to end; a deck already past the end moves back by whole
 * loops, so it stays in time. Replaces any loop. False (nothing changes) if it
 * is too short or long, or its start is no longer in the cart. Jumping out of
 * a loop ends it. */
bool deck_loop_set(deck_t *d, uint32_t start, uint32_t end);
void deck_loop_off(deck_t *d);             /* plays on past the end */
/* A loop is going to start at this frame: keep it in the cart. Lapses when the
 * deck is further on than the longest loop. */
void deck_loop_hold(deck_t *d, uint32_t frame);
bool deck_held(const deck_t *d);
/* The running loop's length in half beats; 0 = none, or not a whole number. */
uint32_t deck_loop_half_beats(const deck_t *d);
/* Nearest beat to a frame; the frame itself if the track has no beatgrid. */
uint32_t deck_nearest_beat(const deck_t *d, uint32_t frame);
/* Frames in this many half beats, 0 if the tempo isn't known. */
uint32_t deck_half_beats(const deck_t *d, uint32_t n);
void deck_pitch_set(deck_t *d, int16_t pitch_x100);
/* Extra speed on top of the pitch, in 1/100 %: the platter nudge. */
void deck_bend_set(deck_t *d, int16_t bend_x100);
/* GAIN knob, 0.375 dB per step; more than +16 eats the headroom. */
void deck_trim_set(deck_t *d, int8_t tl);
/* Mixer attenuation for this deck (crossfader, channel fader). */
void deck_fader_set(deck_t *d, uint8_t tl);
/* Blocking read for the main program; safe while decks are streaming. */
bool deck_cd_read(uint32_t fad, void *dst, uint32_t bytes);
/* Beat sync. Match: set d's pitch to master's tempo; false (and no change) if
 * that is beyond +-8 %. Can align: both tracks have a beatgrid. Error: frames d
 * must gain (or lose) to be on the beat. Follow: once per frame, hold it there. */
bool deck_match_tempo(deck_t *d, const deck_t *master);
bool deck_can_align(const deck_t *d, const deck_t *master);
int32_t deck_beat_error(const deck_t *d, const deck_t *master);
void deck_follow(deck_t *d, const deck_t *master);
/* Effective tempo in 1/100 BPM. */
uint32_t deck_bpm_x100(const deck_t *d);

/* Background CD reads: totals, times in VBlanks. Per job: seek = until the
 * first sector arrives, xfer = from then until the last one is in the cart. */
typedef struct {
        uint32_t jobs, blocks, seek_v, xfer_v, polls, empty, errors;
        uint32_t irq_audio, irq_cd;        /* FRT ticks spent in the VBlank handler */
        uint32_t copy_v, dma_v;            /* VBlanks with a CD copy / sound DMA running */
} deck_cd_stats_t;
extern deck_cd_stats_t deck_cd_stats;
extern volatile uint32_t deck_vblanks;

/* Frame now being heard (within about a VBlank, 17 ms). */
uint32_t deck_position(const deck_t *d);
/* Seconds of audio buffered in cart RAM ahead of the decoder, x10. */
uint32_t deck_buffered_x10(const deck_t *d);

#endif
