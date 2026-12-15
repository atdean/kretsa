/*
 * Kretsa EQ, filter and effects, on the SCSP's DSP. The programs and tables
 * come from tools/dsp/eq.py and fx.py, which also explain and simulate them.
 *
 * The decks' slots send to DSP inputs 0-3 (A left, A right, B left, B right),
 * after the faders. The EQ'd sound comes back on effect outputs 0-3, what the
 * effects add to it on 4-11 (even = left, odd = right; 4, 5, 8, 9 are deck
 * A's). The effect-return fields of slots 0-11 set their level and pan.
 */
#ifndef KRETSA_DSP_H
#define KRETSA_DSP_H

#include <stdbool.h>
#include <stdint.h>

/* Sound RAM from here to the end is the DSP's: 128 KB of delay memory, then
 * the control signals. */
#define DSP_SOUND_RAM 0x50000

/* After scsp_init(), before any slot plays. */
void dsp_init(void);

/* Level and pan word of an effect output's slot. */
uint16_t dsp_return_word(uint8_t slot);

/* Knobs, -64 (killed, low-pass) .. 0 .. +64 (+6 dB, high-pass). They take
 * effect gradually, from dsp_service(), so kills and jumps don't click. */
enum dsp_knob { DSP_LOW, DSP_MID, DSP_HI, DSP_FILTER, DSP_KNOBS };
void dsp_set(uint8_t deck, enum dsp_knob knob, int8_t value);

/* ------------------------------------------------------------------ effects
 * One per deck. A change of type takes a third of a second: the old one fades
 * out and the delay memory is cleared. Off: what adds to the sound (echo,
 * reverb) rings out, the rest fades to the dry sound. */
#define FX_KNOBS 3

uint8_t fx_count(void);
const char *fx_name(uint8_t type);
const char *fx_knob_name(uint8_t type, uint8_t knob);
int8_t fx_knob_start(uint8_t type, uint8_t knob);
/* What a knob that moves in steps stands for ("1/2 beat"), else NULL. */
const char *fx_step_name(uint8_t type, uint8_t knob, int8_t value);

void fx_select(uint8_t deck, uint8_t type);
void fx_switch(uint8_t deck, bool on);
void fx_knob(uint8_t deck, uint8_t knob, int8_t value);

/* Where each deck is in its track, for the effects' timing. */
typedef struct {
        bool playing;
        int32_t beat;                      /* now; 16.16, may wrap */
        int32_t per_vblank;                /* 16.16 */
        uint32_t bpm_x100;                 /* without nudges and sync steering; 0 = unknown */
} dsp_beat_t;

/* Now and then the effects need a turn with the SCSP's slot monitor: which slot
 * to select for the next VBlank (0xFF = none), and the CA that came of it. */
uint8_t dsp_monitor_slot(void);
void dsp_monitor(uint8_t ca);

/* Once per VBlank. */
void dsp_service(const dsp_beat_t beat[2]);

#endif
