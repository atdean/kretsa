/*
 * Kretsa EQ and filter, on the SCSP's DSP. The program and its tables come
 * from tools/dsp/eq.py, which also explains and simulates them.
 *
 * The decks' slots send to DSP inputs 0-3 (A left, A right, B left, B right);
 * the results come back on effect outputs 0-3, whose level and pan are set by
 * the effect-return fields of slots 0-3.
 */
#ifndef KRETSA_DSP_H
#define KRETSA_DSP_H

#include <stdint.h>

/* After scsp_init(), before any slot plays. */
void dsp_init(void);

/* Knobs, -64 (killed, low-pass) .. 0 .. +64 (+6 dB, high-pass). They take
 * effect gradually, from dsp_service(), so kills and jumps don't click. */
enum dsp_knob { DSP_LOW, DSP_MID, DSP_HI, DSP_FILTER, DSP_KNOBS };
void dsp_set(uint8_t deck, enum dsp_knob knob, int8_t value);

/* Once per VBlank. */
void dsp_service(void);

#endif
