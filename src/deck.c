/*
 * Kretsa deck: see deck.h for the data flow.
 */
#include <yaul.h>

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "deck.h"
#include "dsp.h"

#define BLOCK_BYTES        2048
#define BLOCK_HEADER       8
#define FRAMES_PER_BLOCK   (BLOCK_BYTES - BLOCK_HEADER)

#define SOUND_RAM(off)     ((volatile int16_t *)(0x25A00000UL + (off)))

/* DIPAN: bit 4 picks the side that is attenuated, bits 3:0 by how much
 * (0xF = off). Verified by recording Mednafen's output. */
#define PAN_HARD_LEFT      0x1F
#define PAN_HARD_RIGHT     0x0F

static const int16_t ima_step[89] = {
        7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
        50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230,
        253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
        1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327,
        3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442,
        11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794,
        32767
};

static const int8_t ima_adjust[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };

static void apply_level(deck_t *d);
static void deck_service(deck_t *d);
static void stream_service(deck_t *const decks[], uint32_t count);
static void deck_stream(deck_t *d, uint32_t blocks);
static void cd_job_cancel(void);
static void launch(deck_t *d);
static void beat_now(const deck_t *d, dsp_beat_t *b);
static void file_remove(const cd_file_t *f);

static volatile uint8_t cd_lock;           /* main program is using the CD block */
static void ima_table_init(void);

/* libyaul's VBlank code uses level 1 (DMA queue) and level 2 (VDP2 registers,
 * and it clears that level's callback), and level 0 only for VDP1 command
 * lists. Kretsa doesn't draw with VDP1 yet, so audio takes level 0; when it
 * does, VDP1 lists must go up by CPU or share the level with the queue. */
#define AUDIO_DMA_LEVEL  0
static void dma_end(void *work);



/* ------------------------------------------------------------------ SCSP */

void deck_audio_init(void)
{
        ima_table_init();
        scsp_init();
        /* The BIOS leaves slots in whatever state its jingle ended: mute and key
         * off all of them, or they click when a deck sets its level. */
        for (uint8_t slot = 0; slot < SCSP_SLOT_COUNT; slot++) {
                scsp_slot_word_set(slot, SCSP_SLOT_WORD_PAN, 0);
                scsp_slot_word_set(slot, SCSP_SLOT_WORD_EG2, 0x001F);   /* fastest release */
                scsp_slot_word_set(slot, SCSP_SLOT_WORD_KYONEX, 0);
        }
        scsp_slot_kyonex_execute();

        dsp_init();
        /* 512 KB sound RAM (4 Mbit parts), 16-bit DAC, full master volume */
        scsp_mvol_set(scsp_mvol_pack(true, false, 0x0F));
        scu_dma_level_end_set(AUDIO_DMA_LEVEL, dma_end, NULL);
}

static uint16_t pitch_word(int16_t pitch_x100)
{
        /* Playback rate = 2^OCT * (1 + FNS/1024). Up: OCT 0 (0.098 % steps).
         * Down: OCT -1 (0.049 % steps). */
        int32_t oct, fns;

        if (pitch_x100 >= 0) {
                oct = 0;
                fns = ((int32_t)pitch_x100 * 1024 + 5000) / 10000;
        } else {
                oct = -1;
                fns = 1024 + ((int32_t)pitch_x100 * 2048 - 5000) / 10000;
        }
        if (fns > 1023) fns = 1023;
        if (fns < 0) fns = 0;
        return (uint16_t)(((oct & 0xF) << 11) | (fns & 0x3FF));
}

/* Track frames played per VBlank at this OCT/FNS, 16.16 (44100 / 59.94 Hz). */
static uint32_t frames_per_vblank(uint16_t pw)
{
        const uint32_t inc = (uint32_t)(((uint64_t)48217129 * (1024 + (pw & 0x3FF))) >> 10);
        return (pw & 0x7800) ? inc >> 1 : inc;        /* OCT is 0 or -1 */
}

/* Through the EQ: no direct sound, full send to one DSP input. With
 * DECK_DIRECT (the engine's self-tests compare exact samples), past it. */
static void slot_setup(uint8_t slot, uint32_t sa, uint8_t pan, uint8_t input)
{
        scsp_slot_word_set(slot, SCSP_SLOT_WORD_KYONEX,
            (1 << 5) |                         /* LPCTL: normal loop */
            ((sa >> 16) & 0x0F));              /* 16-bit PCM from sound RAM */
        scsp_slot_word_set(slot, SCSP_SLOT_WORD_SA, sa & 0xFFFF);
        scsp_slot_word_set(slot, SCSP_SLOT_WORD_LSA, 0);
        scsp_slot_word_set(slot, SCSP_SLOT_WORD_LEA, DECK_RING_SAMPLES);
        scsp_slot_word_set(slot, SCSP_SLOT_WORD_EG1, 0x001F);        /* AR max, no decay */
        scsp_slot_word_set(slot, SCSP_SLOT_WORD_EG2, (0xF << 10) | 0x1F); /* KRS off, RR max */
        scsp_slot_word_set(slot, SCSP_SLOT_WORD_TL, 0x0000);         /* TL 0: full level */
        scsp_slot_word_set(slot, SCSP_SLOT_WORD_MDL, 0x0000);
        scsp_slot_word_set(slot, SCSP_SLOT_WORD_OCT_FNS, pitch_word(0));
        scsp_slot_word_set(slot, SCSP_SLOT_WORD_LFO, 0x0000);
#ifdef DECK_DIRECT
        (void)input;
        scsp_slot_word_set(slot, SCSP_SLOT_WORD_ISEL, 0x0000);
        scsp_slot_word_set(slot, SCSP_SLOT_WORD_PAN, (7 << 13) | ((uint16_t)pan << 8));
#else
        (void)pan;
        scsp_slot_word_set(slot, SCSP_SLOT_WORD_ISEL, (uint16_t)(input << 3) | 7);
        scsp_slot_word_set(slot, SCSP_SLOT_WORD_PAN, dsp_return_word(slot));
#endif
}

static void slots_off(deck_t *d)
{
        for (uint32_t b = 0; b < 2; b++) {
                scsp_slot_kyonb_set(d->slot[b][0], false);
                scsp_slot_kyonb_set(d->slot[b][1], false);
        }
        scsp_slot_kyonex_execute();
}

static void rate_to_bank(const deck_t *d)
{
        scsp_slot_word_set(d->slot[d->bank][0], SCSP_SLOT_WORD_OCT_FNS, d->rate_word);
        scsp_slot_word_set(d->slot[d->bank][1], SCSP_SLOT_WORD_OCT_FNS, d->rate_word);
}

/* Apply pitch + bend to the hardware and the position clock. */
static void set_rate(deck_t *d)
{
        const uint16_t pw = pitch_word((int16_t)(d->pitch_x100 + d->bend_x100));
        if (pw == d->rate_word) {
                return;
        }
        d->rate_word = pw;
        d->pos_inc = frames_per_vblank(pw);
        /* Between a track change and its start, the old track is still heard:
         * leave its speed alone. deck_start() sets up the new bank. */
        if (!d->swapping) rate_to_bank(d);
}
/* ------------------------------------------------------------------ decoder */

static uint8_t *cue_block(const deck_t *d, uint32_t k, uint32_t block)
{
        return d->cart + (DECK_CART_BLOCKS + k * DECK_CUE_BLOCKS + block - d->cues[k].first) * BLOCK_BYTES;
}

static inline const uint8_t *cart_block(const deck_t *d, uint32_t block)
{
        if (d->cue >= 0 && block >= d->cues[d->cue].first && block < d->cues[d->cue].end) {
                return cue_block(d, (uint32_t)d->cue, block);
        }
        return d->cart + ((block + d->origin) % DECK_CART_BLOCKS) * BLOCK_BYTES;
}

/* ------------------------------------------------------------------ DMA
 * The decoder writes to work RAM and SCU DMA copies the result to sound RAM;
 * transfers are chained from the end interrupt. Measured in Mednafen with
 * src/bench.c, per 8 KB: 2.0 ms this way (the CPU is halted meanwhile, as the
 * source is work RAM), 2.4-2.9 ms by CPU writes. From the cart it would also
 * take 2.0 ms but leave the CPU running: an option if time gets tight. */

#define DMA_QUEUE        64
#define DMA_CHUNK        0x8000             /* level 0 moves up to 1 MB at once */

typedef struct { uint32_t dst; uint32_t src; uint32_t len; } dma_xfer_t;

static volatile dma_xfer_t dma_q[DMA_QUEUE];
static volatile uint8_t dma_head, dma_tail;     /* head: next push, tail: next start */
static volatile bool dma_busy;

static void dma_kick(void)
{
        if (dma_busy || dma_tail == dma_head) {
                return;
        }
        const dma_xfer_t x = dma_q[dma_tail];
        dma_tail = (dma_tail + 1) % DMA_QUEUE;

        /* Not scu_dma_config_set(): it waits on a software flag that only an
         * interrupt clears, and we may be running with interrupts masked. */
        volatile uint32_t * const r = (volatile uint32_t *)(0x25FE0000UL + AUDIO_DMA_LEVEL * 0x20);
        r[4] = 0;                                 /* DnEN: stop */
        r[0] = CPU_CACHE_THROUGH | x.src;         /* DnR */
        r[1] = x.dst;                             /* DnW */
        r[2] = x.len;                             /* DnC */
        r[3] = 0x00000101;                        /* DnAD: read +4, write +2 (B-bus) */
        r[5] = 0x00010100 | 7;                    /* DnMD: direct, start on DnEN */
        dma_busy = true;
        r[4] = 0x00000101;                        /* DnEN: go */
}

static void dma_end(void *work __unused)
{
        dma_busy = false;
        dma_kick();
}

static void dma_push(uint32_t sound_ram, const void *data, uint32_t len)
{
        uint32_t src = (uint32_t)data;
        const uint8_t mask = cpu_intc_mask_get();
        cpu_intc_mask_set(15);
        while (len > 0) {
                const uint32_t n = (len < DMA_CHUNK) ? len : DMA_CHUNK;
                dma_q[dma_head].dst = 0x25A00000UL + sound_ram;
                dma_q[dma_head].src = src;
                dma_q[dma_head].len = n;
                dma_head = (dma_head + 1) % DMA_QUEUE;
                sound_ram += n; src += n; len -= n;
        }
        cpu_intc_mask_set(mask);
}

/* Main context only: wait for every queued transfer to land. */
static void dma_drain(void)
{
        const uint8_t mask = cpu_intc_mask_get();
        cpu_intc_mask_set(15);
        dma_kick();
        cpu_intc_mask_set(mask);
        while (dma_busy || dma_tail != dma_head) { }
}

/* ------------------------------------------------------------------ decode */

/* Table-driven IMA: per (step index, code), the signed delta and the next
 * row's byte offset, side by side. The "state" a channel carries is its row
 * offset (idx * 128), so one add finds the entry and there is nothing to
 * unpack. (Deltas reach +-61436, so they can't share a word with the index.)
 * 11 KB, but music stays within a few rows, which fit the 4 KB cache. */
typedef struct { int32_t delta; uint32_t next; } ima_entry_t;
static ima_entry_t ima_tab[89 * 16];
#define IMA_ROW (16 * sizeof(ima_entry_t))

static void ima_table_init(void)
{
        for (int32_t idx = 0; idx < 89; idx++) {
                const int32_t step = ima_step[idx];
                for (uint32_t code = 0; code < 16; code++) {
                        int32_t vp = step >> 3;
                        if (code & 4) vp += step;
                        if (code & 2) vp += step >> 1;
                        if (code & 1) vp += step >> 2;
                        int32_t next = idx + ima_adjust[code & 7];
                        if (next < 0) next = 0; else if (next > 88) next = 88;
                        ima_tab[idx * 16 + code].delta = (code & 8) ? -vp : vp;
                        ima_tab[idx * 16 + code].next = (uint32_t)next * IMA_ROW;
                }
        }
}

/* code8 = code * sizeof(ima_entry_t) */
static inline __always_inline void ima_frame(int32_t *pred, uint32_t *state, uint32_t code8)
{
        const ima_entry_t *e = (const ima_entry_t *)((const uint8_t *)ima_tab + *state + code8);
        int32_t v = *pred + e->delta;

        if ((int16_t)v != v) v = (v < 0) ? -32768 : 32767;
        *pred = v;
        *state = e->next;
}
/* Decode up to n frames into l/r (NULL = discard). Pads with silence at the
 * end of the track or when the CD reader hasn't delivered the next block. */
static void decode(deck_t *d, int16_t *l, int16_t *r, uint32_t n)
{
        while (n > 0) {
                uint32_t count = 0;

                if (d->frame < d->frames) {
                        if (d->in_block == 0 && d->decode_block < d->fill_block) {
                                const uint8_t *h = cart_block(d, d->decode_block);
                                d->lp = (int16_t)((h[0] << 8) | h[1]);
                                d->li = h[2];
                                d->ri = h[3];
                                d->rp = (int16_t)((h[4] << 8) | h[5]);
                                if (d->li > 88) d->li = 88;
                                if (d->ri > 88) d->ri = 88;
                        }
                        if (d->decode_block < d->fill_block) {
                                count = FRAMES_PER_BLOCK - d->in_block;
                                if (count > n) count = n;
                                if (count > d->frames - d->frame) count = d->frames - d->frame;
                        } else {
                                d->stats.underruns++;
                        }
                }

                if (count == 0) {                      /* silence: end or underrun */
                        if (l != NULL) {
                                memset(l, 0, n * sizeof(*l));
                                memset(r, 0, n * sizeof(*r));
                        }
                        return;
                }

                const uint8_t *p = cart_block(d, d->decode_block) + BLOCK_HEADER + d->in_block;
                int32_t lp = d->lp, rp = d->rp;
                uint32_t li = (uint32_t)d->li * IMA_ROW, ri = (uint32_t)d->ri * IMA_ROW;

                #define FRAME(byte_) do {                                        \
                        const uint32_t byte__ = (byte_);                         \
                        ima_frame(&lp, &li, (byte__ >> 1) & 0x78);               \
                        ima_frame(&rp, &ri, (byte__ << 3) & 0x78);               \
                        if (l != NULL) { *l++ = (int16_t)lp; *r++ = (int16_t)rp; } \
                } while (0)
                uint32_t i = 0;
                /* Byte steps to a 4-byte boundary (after a seek), then one
                 * A-bus longword per 4 frames. */
                for (; i < count && ((uintptr_t)p & 3) != 0; i++) FRAME(*p++);
                for (; i + 4 <= count; i += 4, p += 4) {
                        const uint32_t w = *(const uint32_t *)p;
                        FRAME(w >> 24);
                        FRAME((w >> 16) & 0xFF);
                        FRAME((w >> 8) & 0xFF);
                        FRAME(w & 0xFF);
                }
                for (; i < count; i++) FRAME(*p++);
                #undef FRAME
                d->lp = (int16_t)lp; d->rp = (int16_t)rp;
                d->li = (uint8_t)(li / IMA_ROW); d->ri = (uint8_t)(ri / IMA_ROW);

                d->in_block += count;
                d->frame += count;
                n -= count;
                if (d->in_block == FRAMES_PER_BLOCK) {
                        d->in_block = 0;
                        d->decode_block = d->decode_block + 1;
                }
        }
}

/* Point the decoder at an exact frame that is in the cart. */
static void decoder_at(deck_t *d, uint32_t frame)
{
        d->decode_block = frame / FRAMES_PER_BLOCK;
        d->in_block = 0;
        d->frame = d->decode_block * FRAMES_PER_BLOCK;
        decode(d, NULL, NULL, frame - d->frame);
}

/* At the loop's end: back to its start. ADPCM can only be entered at a block's
 * beginning, so the first time decodes up to the start and keeps the state. */
static void loop_back(deck_t *d)
{
        if (d->loop.saved) {
                d->decode_block = d->loop.start / FRAMES_PER_BLOCK;
                d->frame = d->loop.start;
                d->in_block = d->loop.in_block;
                d->lp = d->loop.lp; d->rp = d->loop.rp;
                d->li = d->loop.li; d->ri = d->loop.ri;
                return;
        }
        decoder_at(d, d->loop.start);
        d->loop.in_block = d->in_block;
        d->loop.lp = d->lp; d->loop.rp = d->rp;
        d->loop.li = d->li; d->loop.ri = d->ri;
        d->loop.saved = true;
}

static void fill_segment(deck_t *d, uint8_t seg)
{
        /* One staging buffer per ring segment: a transfer still in flight
         * never shares its source with the segment being decoded. */
        int16_t *l = d->stage[seg][0];
        int16_t *r = d->stage[seg][1];
        const uint32_t at = seg * DECK_SEG_SAMPLES * sizeof(int16_t);
        const uint32_t ram_l = d->ram[d->bank][0], ram_r = d->ram[d->bank][1];

        const uint16_t t0 = cpu_frt_count_get();
        d->seg_wrap[seg] = false;
        for (uint32_t done = 0; done < DECK_SEG_SAMPLES; ) {
                uint32_t n = DECK_SEG_SAMPLES - done;
                if (d->loop.on) {
                        if (d->frame == d->loop.end) {
                                loop_back(d);
                                d->seg_wrap[seg] = true;
                        }
                        if (d->frame < d->loop.end && n > d->loop.end - d->frame) n = d->loop.end - d->frame;
                }
                if (done == 0) d->seg_frame[seg] = d->frame;
                decode(d, l + done, r + done, n);
                done += n;
        }
        const uint16_t ticks = (uint16_t)(cpu_frt_count_get() - t0);

        dma_push(ram_l + at, l, DECK_SEG_SAMPLES * sizeof(int16_t));
        dma_push(ram_r + at, r, DECK_SEG_SAMPLES * sizeof(int16_t));
        if (seg == 0) {
                /* Guard sample past the loop end, in case LEA is inclusive */
                SOUND_RAM(ram_l)[DECK_RING_SAMPLES] = l[0];
                SOUND_RAM(ram_r)[DECK_RING_SAMPLES] = r[0];
        }
        const uint32_t us = (uint32_t)ticks * 1000 / CPU_FRT_NTSC_352_128_COUNT_1MS;
        d->stats.decode_us = us;
        if (us > d->stats.decode_us_max) d->stats.decode_us_max = us;
}
/* ------------------------------------------------------------------ API */

void deck_init(deck_t *d, uint8_t first_slot, uint32_t ram_offset, uint8_t *cart)
{
        memset(d, 0, sizeof(*d));
        d->cart = cart;
        d->hold_block = DECK_NO_HOLD;
        d->cue = -1;
        /* 64 KB of high work RAM (SCU DMA can't read low work RAM) */
        d->stage = memalign(16, DECK_SEGS * sizeof(*d->stage));
        assert(d->stage != NULL);

        for (uint32_t k = 0; k < 4; k++) {
                const uint32_t bank = k >> 1, side = k & 1;
                d->slot[bank][side] = (uint8_t)(first_slot + k);
                d->ram[bank][side] = ram_offset + k * DECK_RING_STRIDE;
                for (uint32_t i = 0; i <= DECK_RING_SAMPLES; i++) {
                        SOUND_RAM(d->ram[bank][side])[i] = 0;
                }
                slot_setup(d->slot[bank][side], d->ram[bank][side], side ? PAN_HARD_RIGHT : PAN_HARD_LEFT,
                    (uint8_t)(first_slot / 2 + side));
        }
        d->rate_word = 0xFFFF;             /* not a real value; 0 is, for normal speed */
        set_rate(d);
        apply_level(d);
}
/* Background CD reads, one at a time. Every VBlank, stream_service() starts
 * one or collects the sectors that arrived, so the decks stay fed whatever the
 * main program is busy with. CD commands cost ~20 us each; the data itself
 * moves by DMA. Code that uses the CD block from the main program holds
 * cd_lock. A job that is cancelled or times out is simply picked again later:
 * progress is kept by whoever wanted the data. */
enum job_kind {
        JOB_STREAM,                        /* more of the track a deck is playing */
        JOB_NEXT,                          /* start of the track being loaded */
        JOB_FILE,                          /* a whole file to memory */
        JOB_CUE                            /* the start of a hot cue */
};

static struct {
        bool busy;
        enum job_kind kind;
        deck_t *deck;                      /* all but JOB_FILE */
        cd_file_t *file;                   /* JOB_FILE */
        uint32_t cue;                      /* JOB_CUE */
        uint32_t block;                    /* next block to receive */
        uint32_t left;                     /* blocks still to come */
        uint32_t copying;                  /* blocks the DMAC is copying now */
        uint32_t size, t_start, t_first;
        uint32_t empty_at;                 /* VBlank of the last empty poll */
        uint32_t heard_at;                 /* VBlank of the last sector (or the start) */
} cd_job;

deck_cd_stats_t deck_cd_stats;

#define FILES_MAX 4
static cd_file_t *cd_files[FILES_MAX];     /* waiting, oldest first; NULL = end */

bool deck_held(const deck_t *d)
{
        const uint32_t h = d->hold_block;
        return h != DECK_NO_HOLD && d->decode_block < h + DECK_LOOP_BLOCKS;
}

static uint32_t stream_span(const deck_t *d, uint32_t max)
{
        const uint32_t fb = d->fill_block;
        /* Keep what was just played (a loop may start there), and all of a loop */
        uint32_t keep = d->decode_block > DECK_KEEP_BLOCKS ? d->decode_block - DECK_KEEP_BLOCKS : 0;
        if (d->loop.on && d->loop.start / FRAMES_PER_BLOCK < keep) keep = d->loop.start / FRAMES_PER_BLOCK;
        if (deck_held(d) && d->hold_block < keep) keep = d->hold_block;
        const uint32_t limit = keep + DECK_CART_BLOCKS - 1;
        if (d->track == NULL || d->next.track != NULL || fb >= d->blocks || fb >= limit) {
                return 0;                  /* (a deck being loaded needs no more of the old track) */
        }
        uint32_t n = max;
        if (n > d->blocks - fb) n = d->blocks - fb;
        if (n > limit - fb) n = limit - fb;
        return n;
}

static uint8_t *cart_slot(const deck_t *d, uint32_t block, uint32_t origin)
{
        return d->cart + ((block + origin) % DECK_CART_BLOCKS) * BLOCK_BYTES;
}

/* Blocks from this one to the end of the cart ring's memory */
static uint32_t ring_run(uint32_t block, uint32_t origin)
{
        return DECK_CART_BLOCKS - (block + origin) % DECK_CART_BLOCKS;
}
/* Blocking read, used to prime a seek (with cd_lock held). Cancels any
 * background read, since it resets the CD block's buffer; that deck's read
 * is simply redone later. */
static void deck_stream(deck_t *d, uint32_t blocks)
{
        cd_job_cancel();
        uint32_t n = stream_span(d, blocks);
        while (n > 0) {
                const uint32_t run = ring_run(d->fill_block, d->origin);
                const uint32_t k = (n < run) ? n : run;
                d->stats.cd_reads++;
                if (cd_block_sectors_read(d->fad + d->fill_block, cart_slot(d, d->fill_block, d->origin),
                    k * BLOCK_BYTES) != 0) {
                        d->stats.cd_errors++;
                        return;
                }
                d->fill_block = d->fill_block + k;
                n -= k;
        }
}

static void cd_job_start(enum job_kind kind, deck_t *d, cd_file_t *f, uint32_t fad, uint32_t block, uint32_t n)
{
        if (cd_block_cmd_selector_reset(0, 0) != 0 ||
            cd_block_cmd_cd_dev_connection_set(0) != 0 ||
            cd_block_cmd_disk_play(0, fad + block, n) != 0) {
                deck_cd_stats.errors++;
                return;
        }
        if (kind == JOB_STREAM) d->stats.cd_reads++;
        cd_job.busy = true;
        cd_job.kind = kind;
        cd_job.deck = d;
        cd_job.file = f;
        cd_job.block = block;
        cd_job.left = n;
        cd_job.size = n;
        cd_job.t_start = deck_vblanks;
        cd_job.t_first = 0;
        cd_job.heard_at = deck_vblanks;
        cd_job.copying = 0;
}
#define CD_HIRQ       (*(volatile uint16_t *)0x25890008UL)
#define CD_HIRQ_DRDY  0x0002
#define CD_DATA32     0x25818000UL         /* CD block data port, 32-bit */
#define CD_DMAC_CH    0

static bool cd_copy_running(void)
{
        /* SH7604 CHCR0: bit 0 DE (enabled), bit 1 TE (transfer ended) */
        const uint32_t chcr = *(volatile uint32_t *)0xFFFFFF8CUL;
        return (chcr & 3) == 1;
}

static void file_remove(const cd_file_t *f)
{
        uint32_t k = 0;
        for (uint32_t i = 0; i < FILES_MAX; i++) {
                if (cd_files[i] != NULL && cd_files[i] != f) cd_files[k++] = cd_files[i];
        }
        while (k < FILES_MAX) cd_files[k++] = NULL;
}

/* Collect a finished sector copy, if any. Returns false while it runs. */
static bool cd_copy_finish(void)
{
        if (cd_job.copying == 0) {
                return true;
        }
        if (cd_copy_running()) {
                return false;
        }
        cd_block_cmd_data_transfer_end();
        cd_job.block += cd_job.copying;
        cd_job.left -= cd_job.copying;
        cd_job.copying = 0;
        switch (cd_job.kind) {
        case JOB_STREAM: cd_job.deck->fill_block = cd_job.block; break;
        case JOB_NEXT:   cd_job.deck->next.got = cd_job.block; break;
        case JOB_CUE:    cd_job.deck->cues[cd_job.cue].got = cd_job.block; break;
        case JOB_FILE:
                cd_job.file->got = cd_job.block;
                if (cd_job.block >= cd_job.file->blocks) {
                        cd_job.file->done = true;
                        file_remove(cd_job.file);
                }
                break;
        }
        if (cd_job.left == 0) {
                deck_cd_stats.jobs++;
                deck_cd_stats.blocks += cd_job.size;
                deck_cd_stats.seek_v += cd_job.t_first - cd_job.t_start;
                deck_cd_stats.xfer_v += deck_vblanks - cd_job.t_first;
        }
        return true;
}

static void cd_job_cancel(void)
{
        if (cd_job.busy) {
                while (!cd_copy_finish()) { }
                cd_job.busy = false;
        }
}

static void cd_job_poll(void)
{
        if (!cd_copy_finish()) {
                return;
        }
        if (cd_job.left == 0) {
                cd_job.busy = false;
                return;
        }
        /* Nothing arrived last time: ask again next VBlank, not every pass */
        if (cd_job.empty_at == deck_vblanks) {
                return;
        }
        uint32_t ready = cd_block_cmd_sector_number_get(0);
        deck_cd_stats.polls++;
        if (ready == 0) {
                deck_cd_stats.empty++;
                cd_job.empty_at = deck_vblanks;
                /* The drive can drop a play command (disc busy, read error):
                 * give up on a silent one and let the next VBlank retry. */
                if (deck_vblanks - cd_job.heard_at > CD_TIMEOUT_VBLANKS) {
                        deck_cd_stats.errors++;
                        cd_job.busy = false;
                }
                return;
        }
        cd_job.heard_at = deck_vblanks;
        if (cd_job.t_first == 0) cd_job.t_first = deck_vblanks;
        if (ready > cd_job.left) ready = cd_job.left;
        if (ready > CD_COPY_SECTORS) ready = CD_COPY_SECTORS;

        uint8_t *dst;
        if (cd_job.kind == JOB_FILE) {
                dst = cd_job.file->dst + cd_job.block * BLOCK_BYTES;
        } else if (cd_job.kind == JOB_CUE) {
                dst = cue_block(cd_job.deck, cd_job.cue, cd_job.block);
        } else {
                const uint32_t origin = cd_job.kind == JOB_NEXT ? cd_job.deck->next.origin : cd_job.deck->origin;
                const uint32_t run = ring_run(cd_job.block, origin);
                if (ready > run) ready = run;
                dst = cart_slot(cd_job.deck, cd_job.block, origin);
        }

        CD_HIRQ = (uint16_t)~CD_HIRQ_DRDY;
        if (cd_block_cmd_sector_data_get_delete(0, 0, ready) != 0) {
                deck_cd_stats.errors++;
                cd_job.busy = false;
                return;
        }
        for (uint32_t i = 0; (CD_HIRQ & CD_HIRQ_DRDY) == 0; i++) {
                if (i > 100000) {
                        deck_cd_stats.errors++;
                        cd_block_cmd_data_transfer_end();
                        cd_job.busy = false;
                        return;
                }
        }
        /* CD block -> cart by SH-2 DMA in the background (both are on the
         * A-bus, which SCU DMA can't do). Cycle-steal, so the CPU runs on. */
        const cpu_dmac_cfg_t cfg = {
                .channel  = CD_DMAC_CH,
                .src_mode = CPU_DMAC_SOURCE_FIXED,
                .src      = CD_DATA32,
                .dst_mode = CPU_DMAC_DESTINATION_INCREMENT,
                .dst      = (uint32_t)dst,
                .len      = ready * BLOCK_BYTES,
                .stride   = CPU_DMAC_STRIDE_4_BYTES,
                .bus_mode = CPU_DMAC_BUS_MODE_CYCLE_STEAL
        };
        cpu_dmac_channel_config_set(&cfg);
        /* An NMI halts the DMAC until its flag is cleared, and changing to a
         * 352/704-dot mode raises one (the SMPC switches the clock). */
        cpu_dmac_enable();
        cpu_dmac_channel_start(CD_DMAC_CH);
        cd_job.copying = ready;
}

volatile uint32_t deck_vblanks;

/* VBlank-IN. The SCSP reports the play position of one slot at a time (MSLC
 * selects, CA reads), and CA only follows a new MSLC after the next sample.
 * Reading straight after switching returns the OTHER deck's position, so each
 * VBlank handles one deck and then selects the next: the value has a whole
 * frame to settle. With two decks each is checked every 33 ms, or 50 when the
 * effects want a turn; a segment lasts 93 ms (86 ms at +8 %). */
void decks_service(deck_t *const decks[], uint32_t count)
{
        static uint8_t monitored, other = 0xFF;    /* other: a slot of the effects, this time */
        static uint32_t checked[2];
        const uint16_t t0 = cpu_frt_count_get();
        deck_t * const d = decks[monitored];

        deck_vblanks++;
        for (uint32_t i = 0; i < count; i++) {
                if (decks[i]->launch_set && (int32_t)(deck_vblanks - decks[i]->launch_at) >= 0) {
                        launch(decks[i]);
                } else if (decks[i]->playing) {
                        const uint32_t f = decks[i]->pos_frac + decks[i]->pos_inc;
                        const uint32_t from = decks[i]->pos;
                        uint32_t to = from + (f >> 16);
                        if (decks[i]->loop.on && from < decks[i]->loop.end && to >= decks[i]->loop.end) {
                                to -= decks[i]->loop.end - decks[i]->loop.start;
                        }
                        decks[i]->pos_frac = f & 0xFFFF;
                        decks[i]->pos = to;
                }
        }
        if (other != 0xFF) {
                dsp_monitor(scsp_ca_get());
        } else if (d->feeding && deck_vblanks - d->start_vblank >= 2) {
                const uint8_t seg = scsp_ca_get() & (DECK_SEGS - 1);
                if (seg != d->play_seg) {
                        /* It entered this segment since it was last checked:
                         * hold the running clock to that. */
                        const uint32_t lo = d->seg_frame[seg];
                        uint32_t since = deck_vblanks - checked[monitored];
                        if (since > 4) since = 4;
                        const int32_t most = (int32_t)((d->pos_inc >> 8) * since >> 8) + 64;
                        int32_t in = (int32_t)(d->pos - lo);
                        if (d->loop.on) {          /* one of them may have wrapped */
                                const int32_t len = (int32_t)(d->loop.end - d->loop.start);
                                if (in > len / 2) in -= len;
                                else if (in < -len / 2) in += len;
                        }
                        if (in < 0 || in > most) {
                                uint32_t p = lo + (uint32_t)(in < 0 ? 0 : most);
                                if (d->loop.on && lo < d->loop.end && p >= d->loop.end) p -= d->loop.end - d->loop.start;
                                d->pos = p;
                        }
                        d->play_seg = seg;
                }
                deck_service(d);
        }
        if (other == 0xFF) checked[monitored] = deck_vblanks;
        dsp_beat_t beat[2] = { 0 };
        for (uint32_t i = 0; i < count && i < 2; i++) beat_now(decks[i], &beat[i]);
        dsp_service(beat);
        /* after both decks, the effects */
        const bool turn = other == 0xFF && monitored == count - 1;
        if (other == 0xFF) monitored = (uint8_t)((monitored + 1) % count);
        other = turn ? dsp_monitor_slot() : 0xFF;
        scsp_mslc_set(other != 0xFF ? other : decks[monitored]->slot[decks[monitored]->bank][0]);
        dma_kick();
        const uint16_t t1 = cpu_frt_count_get();
        stream_service(decks, count);
        const uint16_t t2 = cpu_frt_count_get();
        deck_cd_stats.irq_audio += (uint16_t)(t1 - t0);
        deck_cd_stats.irq_cd += (uint16_t)(t2 - t1);
        if (cd_job.copying != 0) deck_cd_stats.copy_v++;
        if (dma_busy) deck_cd_stats.dma_v++;
}
static void deck_service(deck_t *d)
{
        while (d->write_seg != d->play_seg) {
                fill_segment(d, d->write_seg);
                d->write_seg = (d->write_seg + 1) & (DECK_SEGS - 1);
        }
}
/* ------------------------------------------------------------------ transport
 * Each deck has two banks of slots and rings. A start or a jump decodes into
 * the idle bank while the other one plays on; the VBlank handler then swaps
 * them with a single key-on at the chosen VBlank. No gap, and no waiting. */

#define FETCH_LEAD    26460                /* 0.6 s */
#define LAUNCH_LEAD   6                    /* VBlanks to allow for decoding and copying three segments */

static void silence(deck_t *d)
{
        d->feeding = false;
        d->playing = false;
        slots_off(d);
}

/* The first block that is, and stays, in the cart */
static uint32_t oldest_block(const deck_t *d)
{
        const bool reading = cd_job.busy && cd_job.kind == JOB_STREAM && cd_job.deck == d;
        const uint32_t end = d->fill_block + (reading ? cd_job.left : 0); /* a running read will overwrite up to here */
        const uint32_t oldest = (end >= DECK_CART_BLOCKS) ? end - DECK_CART_BLOCKS + 1 : 0;
        return oldest > d->floor_block ? oldest : d->floor_block;
}

/* Is there enough of the track around this frame in the cart to start there? */
static bool in_cart(const deck_t *d, uint32_t frame)
{
        const uint32_t block = frame / FRAMES_PER_BLOCK;
        uint32_t need = block + DECK_START_BLOCKS;
        if (need > d->blocks) need = d->blocks;
        return block >= oldest_block(d) && need <= d->fill_block;
}

/* Blocking CD read: empty the cart ring and refill it from this frame on. */
static void fetch(deck_t *d, uint32_t frame)
{
        cd_job_cancel();                   /* before fill_block moves: finishing sets it */
        d->loop.on = false;                /* its audio goes too */
        d->hold_block = DECK_NO_HOLD;
        d->fill_block = d->decode_block = d->floor_block = frame / FRAMES_PER_BLOCK;
        deck_stream(d, DECK_FETCH_BLOCKS);
}

/* Beats since the grid's start, 16.16: the low half is the phase. */
static int64_t beats_at(const deck_t *d, int64_t frame)
{
        return (frame - d->track->grid_frame) * d->track->bpm_16_16 / (60 * 44100);
}

/* For the effects: where the deck is, in beats. */
static void beat_now(const deck_t *d, dsp_beat_t *b)
{
        if (d->track == NULL || d->track->bpm_16_16 == 0) return;
        b->playing = d->playing;
        b->beat = (int32_t)beats_at(d, d->pos);
        b->per_vblank = (int32_t)(((uint64_t)d->pos_inc * d->track->bpm_16_16 / (60 * 44100)) >> 16);
        b->bpm_x100 = deck_bpm_x100(d);
}

static bool has_grid(const deck_t *d)
{
        return d->track != NULL && (d->track->flags & TRACK_F_TRAKTOR_GRID) && d->track->bpm_16_16 != 0;
}

uint32_t deck_half_beats(const deck_t *d, uint32_t n)
{
        if (d->track == NULL || d->track->bpm_16_16 == 0) return 0;
        const uint32_t bpm = d->track->bpm_16_16;
        return (uint32_t)((((uint64_t)n * 30 * 44100 << 16) + bpm / 2) / bpm);
}

uint32_t deck_nearest_beat(const deck_t *d, uint32_t frame)
{
        if (!has_grid(d)) return frame;
        const int64_t beat = (beats_at(d, frame) + 0x8000) >> 16;
        const int64_t bpm = d->track->bpm_16_16;
        for (int64_t n = beat; ; n++) {            /* (the first beat may be before the track) */
                const int64_t at = d->track->grid_frame + ((n * 60 * 44100) << 16) / bpm;
                if (at >= 0) return (uint32_t)at;
        }
}

uint32_t deck_loop_half_beats(const deck_t *d)
{
        const uint32_t half = deck_half_beats(d, 1);
        if (!d->loop.on || half == 0) return 0;
        const uint32_t len = d->loop.end - d->loop.start;
        const uint32_t n = (len + half / 2) / half;
        const int32_t off = (int32_t)(len - deck_half_beats(d, n));
        return (off < 64 && off > -64) ? n : 0;
}

/* How finely the beat is known with this deck's loop: 1 = whole beats; 2 = its
 * loop turns on a half beat, so only to the half; 0 = the loop isn't in beats. */
static uint32_t beat_parts(const deck_t *d)
{
        if (!d->loop.on) return 1;
        const uint32_t n = deck_loop_half_beats(d);
        return n == 0 ? 0 : (n & 1) ? 2 : 1;
}

/* Frames from `frame` to the nearest point on d's grid with the same beat
 * phase as ref has at ref_pos. Within half a beat either way. */
static int32_t beat_offset(const deck_t *d, int64_t frame, const deck_t *ref, int64_t ref_pos)
{
        int32_t phase = (int16_t)(uint16_t)(beats_at(ref, ref_pos) - beats_at(d, frame));
        if (beat_parts(d) == 2 || beat_parts(ref) == 2) phase = (int16_t)(uint16_t)(phase * 2) / 2;
        return (int32_t)((int64_t)phase * (60 * 44100) / d->track->bpm_16_16);
}

/* A frame past the loop's end, moved back by whole loops */
static uint32_t loop_fold(const deck_t *d, uint32_t frame)
{
        if (!d->loop.on || frame < d->loop.end) return frame;
        return d->loop.start + (frame - d->loop.start) % (d->loop.end - d->loop.start);
}

/* A jump out of the loop ends it. Just before it is fine: it plays into it. */
static void loop_check(deck_t *d, uint32_t frame)
{
        if (frame + 44100 / 2 < d->loop.start || frame >= d->loop.end) d->loop.on = false;
}

static bool loop_fits(const deck_t *d, uint32_t start, uint32_t end)
{
        return end <= d->frames && end >= start + DECK_LOOP_MIN &&
            end - start <= DECK_LOOP_BLOCKS * FRAMES_PER_BLOCK && start / FRAMES_PER_BLOCK >= oldest_block(d);
}

/* Interrupts masked, or the deck not feeding */
static void loop_arm(deck_t *d, uint32_t start, uint32_t end)
{
        d->loop.start = start;
        d->loop.end = end;
        d->loop.saved = false;
        d->loop.on = true;
        d->hold_block = DECK_NO_HOLD;
}

/* With join, `frame` is ignored: carry on exactly where the deck will be by
 * then, to replace audio that was decoded before a loop changed. */
static bool start_at(deck_t *d, uint32_t frame, const deck_t *ref, bool join, uint32_t loop)
{
        if (d->track == NULL) {
                return false;
        }
        if (frame >= d->frames) frame = d->frames ? d->frames - 1 : 0;
        if (ref != NULL && (!ref->playing || !has_grid(ref) || !has_grid(d))) ref = NULL;

        while (d->launch_set) { }          /* one at a time */
        if (!join) loop_check(d, frame);
        cd_lock++;
        d->feeding = false;                /* the old bank has over 180 ms left */

        uint32_t at = 0, f = frame;
        for (uint32_t tries = 0; tries < 3; tries++) {
                f = frame;
                if (ref != NULL) {
                        /* where will ref be at the moment we key on? */
                        const uint8_t mask = cpu_intc_mask_get();
                        cpu_intc_mask_set(15);
                        at = deck_vblanks + LAUNCH_LEAD;
                        const uint64_t ref_pos = ((uint64_t)ref->pos << 16) + ref->pos_frac +
                            (uint64_t)ref->pos_inc * LAUNCH_LEAD;
                        cpu_intc_mask_set(mask);
                        int32_t to = (int32_t)frame + beat_offset(d, frame, ref, (int64_t)(ref_pos >> 16));
                        if (to < 0) to += (int32_t)(((uint64_t)(60 * 44100) << 16) / d->track->bpm_16_16);
                        f = (uint32_t)to;
                        if (f >= d->frames) f = frame;
                        f = loop_fold(d, f);
                } else if (join) {
                        const uint8_t mask = cpu_intc_mask_get();
                        cpu_intc_mask_set(15);
                        at = deck_vblanks + LAUNCH_LEAD;
                        f = d->pos + ((d->pos_frac + d->pos_inc * LAUNCH_LEAD) >> 16);
                        cpu_intc_mask_set(mask);
                        f = loop_fold(d, f);
                        if (f >= d->frames) f = d->frames - 1;
                }
                if (in_cart(d, f)) break;
                silence(d);                /* this takes longer than the old bank lasts */
                /* From a beat earlier: with ref, the target moves while we read;
                 * and the beat before may be where a loop is wanted. */
                const uint32_t lead = ref != NULL ? 44100 : FETCH_LEAD;
                fetch(d, f > lead ? f - lead : 0);
                if (join) frame = f, join = false;
        }
        const bool loops = loop != 0 && loop_fits(d, frame, frame + loop);
        if (loops) {
                loop_arm(d, frame, frame + loop);
                f = loop_fold(d, f);
        }
        decoder_at(d, f);
        dma_drain();                       /* nothing in flight for the old bank */
        d->bank ^= 1;
        for (uint8_t s = 0; s < DECK_SEGS - 1; s++) {
                fill_segment(d, s);
        }
        dma_drain();                       /* the first segments must be in place */
        d->swapping = false;
        rate_to_bank(d);
        apply_level(d);
        cd_lock--;

        const uint8_t mask = cpu_intc_mask_get();
        cpu_intc_mask_set(15);
        d->launch_at = ((ref != NULL || join) && (int32_t)(at - deck_vblanks) > 0) ? at : deck_vblanks + 1;
        d->launch_frame = f;
        d->launch_set = true;
        cpu_intc_mask_set(mask);
        return loops;
}

void deck_start(deck_t *d, uint32_t frame, const deck_t *ref)
{
        start_at(d, frame, ref, false, 0);
}

bool deck_start_loop(deck_t *d, uint32_t frame, uint32_t length, const deck_t *ref)
{
        return start_at(d, frame, ref, false, length);
}

/* VBlank handler, first thing: make a prepared bank the one that plays. */
static void launch(deck_t *d)
{
        scsp_slot_kyonb_set(d->slot[d->bank ^ 1][0], false);
        scsp_slot_kyonb_set(d->slot[d->bank ^ 1][1], false);
        scsp_slot_kyonb_set(d->slot[d->bank][0], true);
        scsp_slot_kyonb_set(d->slot[d->bank][1], true);
        scsp_slot_kyonex_execute();
        d->pos = d->launch_frame;
        d->pos_frac = 0;
        d->write_seg = DECK_SEGS - 1;
        d->play_seg = 0;
        d->start_vblank = deck_vblanks;
        d->playing = true;
        d->feeding = true;
        d->launch_set = false;
}

/* Main program: let a start in progress happen before changing anything. */
static void settle(const deck_t *d)
{
        while (d->launch_set) { }
}
void deck_play(deck_t *d)
{
        settle(d);
        if (!d->playing) {
                deck_start(d, deck_position(d), NULL);
        }
}

void deck_seek(deck_t *d, uint32_t frame)
{
        settle(d);
        if (d->playing) {
                deck_start(d, frame, NULL);
                return;
        }
        if (d->track == NULL) {
                return;
        }
        if (frame >= d->frames) frame = d->frames ? d->frames - 1 : 0;
        loop_check(d, frame);
        cd_lock++;
        if (!in_cart(d, frame)) fetch(d, frame > FETCH_LEAD ? frame - FETCH_LEAD : 0);
        decoder_at(d, frame);
        d->pos = frame;
        d->pos_frac = 0;
        cd_lock--;
}

void deck_pause(deck_t *d)
{
        settle(d);
        if (d->playing) {
                const uint32_t pos = deck_position(d);
                silence(d);
                deck_seek(d, pos);
        }
}

/* ------------------------------------------------------------------ loops
 * The decoder does the looping (fill_segment), so it is exact and needs no CD.
 * But it works up to 370 ms ahead of what is heard: when a loop is set, changed
 * or ended and what is already decoded is no longer right, the deck carries on
 * in its other bank from the frame it will have reached. */

/* Interrupts masked: has the decoder already gone back to a loop's start? */
static bool wrapped(const deck_t *d)
{
        for (uint32_t s = 0; s < DECK_SEGS; s++) {
                if (d->seg_wrap[s]) return true;
        }
        return false;
}

bool deck_loop_set(deck_t *d, uint32_t start, uint32_t end)
{
        if (d->track == NULL || d->next.track != NULL) {
                return false;
        }
        settle(d);
        const uint8_t mask = cpu_intc_mask_get();
        cpu_intc_mask_set(15);
        if (!loop_fits(d, start, end)) {
                cpu_intc_mask_set(mask);
                return false;
        }
        const bool redo = wrapped(d) || d->frame > end || d->pos >= end;
        loop_arm(d, start, end);
        cpu_intc_mask_set(mask);

        if (d->playing) {
                if (redo) start_at(d, 0, NULL, true, 0);
        } else if (d->pos >= end) {
                deck_seek(d, loop_fold(d, d->pos));
        }
        return true;
}

void deck_loop_off(deck_t *d)
{
        settle(d);
        const uint8_t mask = cpu_intc_mask_get();
        cpu_intc_mask_set(15);
        const bool redo = d->loop.on && wrapped(d);
        d->loop.on = false;
        cpu_intc_mask_set(mask);
        if (d->playing && redo) start_at(d, 0, NULL, true, 0);
}

void deck_loop_hold(deck_t *d, uint32_t frame)
{
        d->hold_block = frame / FRAMES_PER_BLOCK;
}

/* ------------------------------------------------------------------ loading
 * The new track's first blocks go into the part of the cart ring the old one
 * has already played, so the old one can go on meanwhile. "origin" says where
 * in the ring a track's block 0 lives. */

static void next_begin(deck_t *d, const trackdb_record_t *track, uint32_t fad, uint32_t first)
{
        cd_lock++;
        /* Top-ups can wait; don't make the user wait for one to finish */
        if (cd_job.busy && (cd_job.kind != JOB_STREAM || cd_job.deck == d ||
            cd_job.deck->fill_block - cd_job.deck->decode_block > DECK_URGENT_BLOCKS)) {
                cd_job_cancel();
        }
        uint32_t keep = d->decode_block > 16 ? d->decode_block - 16 : 0; /* what is in sound RAM, and some */
        if (d->loop.on && d->loop.start / FRAMES_PER_BLOCK < keep) keep = d->loop.start / FRAMES_PER_BLOCK;
        d->hold_block = DECK_NO_HOLD;
        if (d->floor_block < keep) d->floor_block = keep;
        /* with a full ring, the space behind is also the far end ahead */
        if (d->fill_block > keep + DECK_CART_BLOCKS - DECK_FETCH_BLOCKS) {
                d->fill_block = keep + DECK_CART_BLOCKS - DECK_FETCH_BLOCKS;
        }
        d->next.fad = fad;
        d->next.first = first;
        d->next.got = first;
        d->next.need = track->blocks < first + DECK_FETCH_BLOCKS ? track->blocks : first + DECK_FETCH_BLOCKS;
        d->next.origin = (keep + d->origin + 2 * DECK_CART_BLOCKS - DECK_FETCH_BLOCKS
            - first % DECK_CART_BLOCKS) % DECK_CART_BLOCKS;
        d->next.track = track;
        cd_lock--;
}

void deck_load_begin(deck_t *d, const trackdb_record_t *track, uint32_t fad)
{
        next_begin(d, track, fad, 0);
}

/* A jump may land half a beat either side, and a loop may start there. */
bool deck_has(const deck_t *d, uint32_t frame)
{
        const uint32_t last = d->frames ? d->frames - 1 : 0;
        const uint32_t to = frame + FETCH_LEAD;
        return in_cart(d, frame > FETCH_LEAD ? frame - FETCH_LEAD : 0) && in_cart(d, to < last ? to : last);
}

void deck_jump_begin(deck_t *d, uint32_t frame)
{
        next_begin(d, d->track, d->fad, (frame > FETCH_LEAD ? frame - FETCH_LEAD : 0) / FRAMES_PER_BLOCK);
}

/* Which part of the track to store for each hot cue: from half a beat before
 * it, as a jump may land there to be on the beat. */
static uint32_t cue_first(const deck_t *d, uint32_t frame)
{
        uint32_t before = deck_half_beats(d, 1) + 512;

        if (before > FETCH_LEAD) before = FETCH_LEAD;
        return (frame > before ? frame - before : 0) / FRAMES_PER_BLOCK;
}

static void cue_plan(deck_t *d, const trackdb_cue_t *q)
{
        const uint32_t first = cue_first(d, q->start_frame), end = first + DECK_CUE_BLOCKS;

        d->cues[q->hotcue].first = first;
        d->cues[q->hotcue].got = first;
        d->cues[q->hotcue].end = end < d->blocks ? end : d->blocks;
}

static void cues_plan(deck_t *d)
{
        memset(d->cues, 0, sizeof(d->cues));
        d->cue = -1;
        d->cues_stale = 0;
        for (uint32_t i = 0; i < d->track->cue_count; i++) {
                const trackdb_cue_t *q = &d->track->cues[i];
                if (q->hotcue < 0 || q->hotcue >= DECK_CUES || q->start_frame >= d->frames) continue;
                cue_plan(d, q);
        }
}

void deck_cue_changed(deck_t *d, uint32_t k)
{
        d->cues_stale |= (uint8_t)(1u << k);
        deck_cues_update(d);
}

void deck_cues_update(deck_t *d)
{
        if (d->cues_stale == 0 || d->track == NULL) return;
        cd_lock++;
        for (uint32_t k = 0; k < DECK_CUES; k++) {
                if (!(d->cues_stale & (1u << k))) continue;
                /* The deck may be playing from the old one: wait until that's behind it */
                if (d->cue == (int8_t)k) {
                        if (oldest_block(d) < d->cues[k].end) continue;
                        d->cue = -1;
                }
                if (cd_job.busy && cd_job.kind == JOB_CUE && cd_job.deck == d && cd_job.cue == k) cd_job_cancel();
                d->cues[k].first = d->cues[k].got = d->cues[k].end = 0;
                for (uint32_t i = 0; i < d->track->cue_count; i++) {
                        const trackdb_cue_t *q = &d->track->cues[i];
                        if (q->hotcue == (int8_t)k && q->start_frame < d->frames) cue_plan(d, q);
                }
                d->cues_stale &= (uint8_t)~(1u << k);
        }
        cd_lock--;
}

void deck_scrub(deck_t *d, uint32_t frame)
{
        settle(d);
        if (d->playing) return;
        d->pos = frame < d->frames ? frame : d->frames - 1;
        d->pos_frac = 0;
}

bool deck_cue_enter(deck_t *d, uint32_t frame)
{
        const uint32_t half = deck_half_beats(d, 1);

        for (uint32_t i = 0; i < d->track->cue_count; i++) {
                const trackdb_cue_t *q = &d->track->cues[i];
                if (q->start_frame != frame || q->hotcue < 0 || q->hotcue >= DECK_CUES) continue;
                const uint32_t k = (uint32_t)q->hotcue, end = d->cues[k].end;
                if (d->cues_stale & (1u << k)) continue;
                /* all there, and enough of it wherever the beat puts us? */
                if (d->cues[k].got < end || end == 0) continue;
                if (end < d->blocks && (frame + half) / FRAMES_PER_BLOCK + DECK_START_BLOCKS > end) continue;

                settle(d);
                cd_lock++;
                /* What follows the stored part is needed soon */
                if (cd_job.busy && (cd_job.kind != JOB_STREAM || cd_job.deck == d ||
                    cd_job.deck->fill_block - cd_job.deck->decode_block > DECK_URGENT_BLOCKS)) {
                        cd_job_cancel();
                }
                d->feeding = false;        /* what is heard now has 180 ms left in sound RAM */
                d->loop.on = false;
                d->hold_block = DECK_NO_HOLD;
                d->cue = (int8_t)k;
                d->decode_block = d->floor_block = d->cues[k].first;
                d->fill_block = end;
                cd_lock--;
                return true;
        }
        return false;
}

void deck_load_cancel(deck_t *d)
{
        cd_lock++;
        if (cd_job.busy && cd_job.kind == JOB_NEXT && cd_job.deck == d) cd_job_cancel();
        d->next.track = NULL;
        cd_lock--;
}

bool deck_load_ready(const deck_t *d)
{
        return d->next.track != NULL && d->next.got >= d->next.need;
}

void deck_load_commit(deck_t *d)
{
        settle(d);
        cd_lock++;
        if (cd_job.busy && cd_job.deck == d) cd_job_cancel();
        d->feeding = false;                /* the old track's last 180 ms are in sound RAM */
        d->swapping = true;
        d->loop.on = false;
        d->hold_block = DECK_NO_HOLD;
        const bool new_track = d->track != d->next.track || d->next.first == 0;
        d->track = d->next.track;
        d->fad = d->next.fad;
        d->origin = d->next.origin;
        d->blocks = d->track->blocks;
        d->frames = d->track->frames;
        d->fill_block = d->next.got;
        d->decode_block = d->floor_block = d->next.first;
        d->next.track = NULL;
        if (new_track) cues_plan(d);
        d->bend_x100 = 0;
        set_rate(d);
        cd_lock--;
}

void cd_file_request(cd_file_t *f, uint32_t fad, void *dst, uint32_t bytes)
{
        cd_lock++;
        cd_file_cancel(f);
        f->fad = fad;
        f->dst = dst;
        f->blocks = (bytes + BLOCK_BYTES - 1) / BLOCK_BYTES;
        f->got = 0;
        f->done = false;
        for (uint32_t i = 0; i < FILES_MAX; i++) {
                if (cd_files[i] == NULL) {
                        cd_files[i] = f;
                        break;
                }
        }
        cd_lock--;
}

void cd_file_cancel(cd_file_t *f)
{
        cd_lock++;
        if (cd_job.busy && cd_job.kind == JOB_FILE && cd_job.file == f) cd_job_cancel();
        file_remove(f);
        cd_lock--;
}
void deck_pitch_set(deck_t *d, int16_t pitch_x100)
{
        d->pitch_x100 = pitch_x100;
        set_rate(d);
}

void deck_bend_set(deck_t *d, int16_t bend_x100)
{
        d->bend_x100 = bend_x100;
        set_rate(d);
}
static void apply_level(deck_t *d)
{
        int32_t tl = DECK_TL_OFF;

        if (d->fader_tl < DECK_TL_OFF) {
                /* autogain is dB in 8.8; one TL step is 0.375 dB = 96/256 */
                const int32_t gain = (d->track != NULL) ? d->track->gain_db_8_8 : 0;
                tl = DECK_HEADROOM_TL - gain / 96 - d->trim_tl + d->fader_tl;
                if (tl < 0) tl = 0;
                if (tl > DECK_TL_OFF) tl = DECK_TL_OFF;
        }
        if (!d->swapping) {                /* see set_rate() */
                scsp_slot_word_set(d->slot[d->bank][0], SCSP_SLOT_WORD_TL, (uint16_t)tl);
                scsp_slot_word_set(d->slot[d->bank][1], SCSP_SLOT_WORD_TL, (uint16_t)tl);
        }
}

void deck_trim_set(deck_t *d, int8_t tl)
{
        d->trim_tl = tl;
        apply_level(d);
}

void deck_fader_set(deck_t *d, uint8_t tl)
{
        d->fader_tl = tl;
        apply_level(d);
}

uint32_t deck_bpm_x100(const deck_t *d)
{
        if (d->track == NULL) {
                return 0;
        }
        return (uint32_t)(((uint64_t)d->track->bpm_16_16 * (uint32_t)(10000 + d->pitch_x100) / 100 + 32768) >> 16);
}

bool deck_match_tempo(deck_t *d, const deck_t *master)
{
        if (d->track == NULL || master->track == NULL || d->track->bpm_16_16 == 0) {
                return false;
        }
        /* bpm_d * (1 + p_d) = bpm_m * (1 + p_m), in 1/100 % */
        const int64_t target = (int64_t)master->track->bpm_16_16 * (10000 + master->pitch_x100);
        const int32_t p = (int32_t)((target + d->track->bpm_16_16 / 2) / d->track->bpm_16_16) - 10000;
        if (p > DECK_PITCH_MAX || p < -DECK_PITCH_MAX) {
                return false;
        }
        if (p != d->pitch_x100) deck_pitch_set(d, (int16_t)p);
        return true;
}

bool deck_can_align(const deck_t *d, const deck_t *master)
{
        return has_grid(d) && has_grid(master);
}

int32_t deck_beat_error(const deck_t *d, const deck_t *master)
{
        if (!d->playing || !master->playing || d->launch_set || master->launch_set || !deck_can_align(d, master) ||
            beat_parts(d) == 0 || beat_parts(master) == 0) {
                return 0;
        }
        const uint8_t mask = cpu_intc_mask_get();
        cpu_intc_mask_set(15);
        const int64_t pd = d->pos, pm = master->pos;       /* both as of the last VBlank */
        cpu_intc_mask_set(mask);
        return beat_offset(d, pd, master, pm);
}

void deck_follow(deck_t *d, const deck_t *master)
{
        /* The SCSP's pitch steps (0.05-0.1 %) are too coarse to hold a tempo, so
         * steer: the bend closes the gap in about a second, and as it crosses a
         * step it alternates between the two nearest speeds, which averages out
         * to exactly the right one. */
        int32_t bend = deck_beat_error(d, master) / 4;
        if (bend > 100) bend = 100;
        if (bend < -100) bend = -100;
        if (bend != d->bend_x100) deck_bend_set(d, (int16_t)bend);
}
static void stream_service(deck_t *const decks[], uint32_t count)
{
        if (cd_lock != 0) {
                return;
        }
        if (cd_job.busy) {
                cd_job_poll();
                if (cd_job.busy) {
                        return;
                }
        }
        deck_t *pick = NULL;
        uint32_t least = DECK_CART_BLOCKS - DECK_KEEP_BLOCKS - DECK_READ_BLOCKS;  /* full enough: let it drain a bit */

        for (uint32_t i = 0; i < count; i++) {
                const uint32_t buffered = decks[i]->fill_block - decks[i]->decode_block;
                if (stream_span(decks[i], 1) > 0 && buffered < least) {
                        least = buffered;
                        pick = decks[i];
                }
        }
        /* In order: a playing deck about to run dry, a track being loaded, any
         * deck that is low, files (waveforms, covers), topping up. */
        if (pick == NULL || !pick->playing || least >= DECK_URGENT_BLOCKS) {
                for (uint32_t i = 0; i < count; i++) {
                        deck_t * const d = decks[i];
                        if (d->next.track != NULL) {
                                /* Once it is all in, start nothing: the deck switches over
                                 * next frame and will want the drive to itself. */
                                if (d->next.got < d->next.need) {
                                        cd_job_start(JOB_NEXT, d, NULL, d->next.fad, d->next.got, d->next.need - d->next.got);
                                }
                                return;
                        }
                }
                /* a file may go first if the decks can easily wait for it */
                if (cd_files[0] != NULL && (pick == NULL || least >= DECK_URGENT_BLOCKS + (cd_files[0]->blocks - cd_files[0]->got) / 2)) {
                        cd_file_t * const f = cd_files[0];
                        cd_job_start(JOB_FILE, NULL, f, f->fad, f->got, f->blocks - f->got);
                        return;
                }
        }
        /* Hot cues, once both decks can wait */
        if (pick == NULL || least >= DECK_LOW_BLOCKS) {
                for (uint32_t i = 0; i < count; i++) {
                        deck_t * const d = decks[i];
                        for (uint32_t k = 0; k < DECK_CUES && d->track != NULL; k++) {
                                if (d->cues[k].got < d->cues[k].end) {
                                        cd_job.cue = k;
                                        cd_job_start(JOB_CUE, d, NULL, d->fad, d->cues[k].got, d->cues[k].end - d->cues[k].got);
                                        return;
                                }
                        }
                }
        }
        if (pick != NULL) {
                /* While any deck is low, take turns quickly; long reads (fewer
                 * seeks) are for topping up. */
                cd_job_start(JOB_STREAM, pick, NULL, pick->fad, pick->fill_block,
                    stream_span(pick, least < DECK_LOW_BLOCKS ? DECK_PRIME_BLOCKS : DECK_READ_BLOCKS));
        }
}
uint32_t deck_position(const deck_t *d)
{
        const uint32_t pos = d->pos;
        return (pos < d->frames) ? pos : d->frames;
}

uint32_t deck_buffered_x10(const deck_t *d)
{
        const uint32_t blocks = d->fill_block - d->decode_block;
        return blocks * FRAMES_PER_BLOCK * 10 / 44100;
}

bool deck_cd_read(uint32_t fad, void *dst, uint32_t bytes)
{
        cd_lock++;
        cd_job_cancel();
        const bool ok = cd_block_sectors_read(fad, dst, bytes) == 0;
        cd_lock--;
        return ok;
}
