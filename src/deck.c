/*
 * Kretsa deck: see deck.h for the data flow.
 */
#include <yaul.h>

#include <string.h>

#include "deck.h"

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

/* ------------------------------------------------------------------ SCSP */

void deck_audio_init(void)
{
        scsp_init();
        /* 512 KB sound RAM (4 Mbit parts), 16-bit DAC, full master volume */
        scsp_mvol_set(scsp_mvol_pack(true, false, 0x0F));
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

static void slot_setup(uint8_t slot, uint32_t sa, uint8_t pan)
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
        scsp_slot_word_set(slot, SCSP_SLOT_WORD_ISEL, 0x0000);       /* no DSP send yet */
        scsp_slot_word_set(slot, SCSP_SLOT_WORD_PAN, (7 << 13) | ((uint16_t)pan << 8));
}

static void slots_key(deck_t *d, bool on)
{
        scsp_slot_kyonb_set(d->slot_l, on);
        scsp_slot_kyonb_set(d->slot_r, on);
        scsp_slot_kyonex_execute();
}

static uint8_t playing_segment(const deck_t *d)
{
        scsp_mslc_set(d->slot_l);
        return scsp_ca_get() & (DECK_SEGS - 1);
}

/* ------------------------------------------------------------------ decoder */

static inline const uint8_t *cart_block(const deck_t *d, uint32_t block)
{
        return d->cart + (block % DECK_CART_BLOCKS) * BLOCK_BYTES;
}

/* Decode up to n frames into l/r (NULL = discard). Pads with silence at the
 * end of the track or when the CD reader hasn't delivered the next block. */
static void decode(deck_t *d, volatile int16_t *l, volatile int16_t *r, uint32_t n)
{
        while (n > 0) {
                uint32_t count = 0;

                if (d->frame < d->frames) {
                        if (d->in_block == 0) {
                                if (d->decode_block >= d->fill_block) {
                                        d->stats.underruns++;
                                } else {
                                        const uint8_t *h = cart_block(d, d->decode_block);
                                        d->lp = (int16_t)((h[0] << 8) | h[1]);
                                        d->li = h[2];
                                        d->ri = h[3];
                                        d->rp = (int16_t)((h[4] << 8) | h[5]);
                                        if (d->li > 88) d->li = 88;
                                        if (d->ri > 88) d->ri = 88;
                                }
                        }
                        if (d->in_block != 0 || d->decode_block < d->fill_block) {
                                count = FRAMES_PER_BLOCK - d->in_block;
                                if (count > n) count = n;
                                if (count > d->frames - d->frame) count = d->frames - d->frame;
                        }
                }

                if (count == 0) {                      /* silence: end or underrun */
                        if (l != NULL) {
                                for (; n > 0; n--) { *l++ = 0; *r++ = 0; }
                        }
                        return;
                }

                const uint8_t *p = cart_block(d, d->decode_block) + BLOCK_HEADER + d->in_block;
                int32_t lp = d->lp, rp = d->rp;
                int32_t li = d->li, ri = d->ri;

                for (uint32_t i = 0; i < count; i++) {
                        const uint32_t byte = *p++;
                        uint32_t code;
                        int32_t step, vp;

                        code = byte >> 4;
                        step = ima_step[li];
                        vp = step >> 3;
                        if (code & 4) vp += step;
                        if (code & 2) vp += step >> 1;
                        if (code & 1) vp += step >> 2;
                        if (code & 8) { lp -= vp; if (lp < -32768) lp = -32768; }
                        else          { lp += vp; if (lp > 32767) lp = 32767; }
                        li += ima_adjust[code & 7];
                        if (li < 0) li = 0; else if (li > 88) li = 88;

                        code = byte & 15;
                        step = ima_step[ri];
                        vp = step >> 3;
                        if (code & 4) vp += step;
                        if (code & 2) vp += step >> 1;
                        if (code & 1) vp += step >> 2;
                        if (code & 8) { rp -= vp; if (rp < -32768) rp = -32768; }
                        else          { rp += vp; if (rp > 32767) rp = 32767; }
                        ri += ima_adjust[code & 7];
                        if (ri < 0) ri = 0; else if (ri > 88) ri = 88;

                        if (l != NULL) {
                                *l++ = (int16_t)lp;
                                *r++ = (int16_t)rp;
                        }
                }
                d->lp = (int16_t)lp; d->rp = (int16_t)rp;
                d->li = (uint8_t)li; d->ri = (uint8_t)ri;

                d->in_block += count;
                d->frame += count;
                n -= count;
                if (d->in_block == FRAMES_PER_BLOCK) {
                        d->in_block = 0;
                        d->decode_block = d->decode_block + 1;
                }
        }
}

static void fill_segment(deck_t *d, uint8_t seg)
{
        volatile int16_t *l = SOUND_RAM(d->ram_l) + seg * DECK_SEG_SAMPLES;
        volatile int16_t *r = SOUND_RAM(d->ram_r) + seg * DECK_SEG_SAMPLES;

        const uint16_t t0 = cpu_frt_count_get();
        d->seg_frame[seg] = d->frame;
        decode(d, l, r, DECK_SEG_SAMPLES);
        if (seg == 0) {
                /* Guard sample past the loop end, in case LEA is inclusive */
                SOUND_RAM(d->ram_l)[DECK_RING_SAMPLES] = l[0];
                SOUND_RAM(d->ram_r)[DECK_RING_SAMPLES] = r[0];
        }
        const uint16_t ticks = (uint16_t)(cpu_frt_count_get() - t0);
        const uint32_t us = (uint32_t)ticks * 1000 / CPU_FRT_NTSC_320_128_COUNT_1MS;
        if (us > d->stats.decode_us_max) d->stats.decode_us_max = us;
}

/* ------------------------------------------------------------------ API */

void deck_init(deck_t *d, uint8_t slot_l, uint8_t slot_r, uint32_t ram_offset, uint8_t *cart)
{
        memset(d, 0, sizeof(*d));
        d->slot_l = slot_l;
        d->slot_r = slot_r;
        d->ram_l = ram_offset;
        d->ram_r = ram_offset + 0x10000;
        d->cart = cart;

        for (uint32_t i = 0; i <= DECK_RING_SAMPLES; i++) {
                SOUND_RAM(d->ram_l)[i] = 0;
                SOUND_RAM(d->ram_r)[i] = 0;
        }
        slot_setup(slot_l, d->ram_l, PAN_HARD_LEFT);
        slot_setup(slot_r, d->ram_r, PAN_HARD_RIGHT);
}

void deck_load(deck_t *d, const trackdb_record_t *track, uint32_t fad)
{
        deck_pause(d);
        d->track = track;
        d->fad = fad;
        d->blocks = track->blocks;
        d->frames = track->frames;
        d->fill_block = 0;
        d->decode_block = 0;
        deck_seek(d, 0);
}

void deck_stream(deck_t *d)
{
        if (d->track == NULL) {
                return;
        }
        const uint32_t fb = d->fill_block;
        const uint32_t limit = d->decode_block + DECK_CART_BLOCKS - 1; /* keep the block in use */
        if (fb >= d->blocks || fb >= limit) {
                return;
        }
        uint32_t n = DECK_READ_BLOCKS;
        if (n > d->blocks - fb) n = d->blocks - fb;
        if (n > limit - fb) n = limit - fb;
        if (n > DECK_CART_BLOCKS - (fb % DECK_CART_BLOCKS)) n = DECK_CART_BLOCKS - (fb % DECK_CART_BLOCKS);

        uint8_t *dst = d->cart + (fb % DECK_CART_BLOCKS) * BLOCK_BYTES;
        d->stats.cd_reads++;
        if (cd_block_sectors_read(d->fad + fb, dst, n * BLOCK_BYTES) != 0) {
                d->stats.cd_errors++;
                return;
        }
        d->fill_block = fb + n;
}

void deck_service(deck_t *d)
{
        if (!d->active) {
                return;
        }
        const uint8_t play = playing_segment(d);
        while (d->write_seg != play) {
                fill_segment(d, d->write_seg);
                d->write_seg = (d->write_seg + 1) & (DECK_SEGS - 1);
        }
}

static void start(deck_t *d)
{
        /* Prime three segments, start both slots together at segment 0 */
        for (uint8_t s = 0; s < DECK_SEGS - 1; s++) {
                fill_segment(d, s);
        }
        d->write_seg = DECK_SEGS - 1;
        const uint16_t pw = pitch_word(d->pitch_x100);
        scsp_slot_word_set(d->slot_l, SCSP_SLOT_WORD_OCT_FNS, pw);
        scsp_slot_word_set(d->slot_r, SCSP_SLOT_WORD_OCT_FNS, pw);
        slots_key(d, true);
        d->active = true;
}

void deck_play(deck_t *d)
{
        if (d->track == NULL || d->playing) {
                return;
        }
        d->playing = true;
        start(d);
}

void deck_pause(deck_t *d)
{
        if (!d->playing) {
                return;
        }
        const uint32_t pos = deck_position(d);
        d->active = false;
        slots_key(d, false);
        d->playing = false;
        deck_seek(d, pos);
}

void deck_seek(deck_t *d, uint32_t frame)
{
        const bool was_playing = d->playing;

        if (was_playing) {
                d->active = false;
                slots_key(d, false);
        }
        if (frame >= d->frames) {
                frame = d->frames ? d->frames - 1 : 0;
        }
        const uint32_t block = frame / FRAMES_PER_BLOCK;

        /* Still in the cart ring? Then no CD access: instant. */
        const uint32_t oldest = (d->fill_block >= DECK_CART_BLOCKS) ? d->fill_block - DECK_CART_BLOCKS + 1 : 0;
        if (block < oldest || block >= d->fill_block) {
                d->fill_block = block;
                d->decode_block = block;
                deck_stream(d);                    /* blocking: first 16 blocks */
        }
        d->decode_block = block;
        d->in_block = 0;
        d->frame = block * FRAMES_PER_BLOCK;
        decode(d, NULL, NULL, frame - d->frame);   /* run up to the exact frame */

        if (was_playing) {
                start(d);
        }
}

void deck_pitch_set(deck_t *d, int16_t pitch_x100)
{
        d->pitch_x100 = pitch_x100;
        const uint16_t pw = pitch_word(pitch_x100);
        scsp_slot_word_set(d->slot_l, SCSP_SLOT_WORD_OCT_FNS, pw);
        scsp_slot_word_set(d->slot_r, SCSP_SLOT_WORD_OCT_FNS, pw);
}

uint32_t deck_position(const deck_t *d)
{
        if (!d->active) {
                return d->frame;
        }
        return d->seg_frame[playing_segment(d)];
}

uint32_t deck_buffered_x10(const deck_t *d)
{
        const uint32_t blocks = d->fill_block - d->decode_block;
        return blocks * FRAMES_PER_BLOCK * 10 / 44100;
}
