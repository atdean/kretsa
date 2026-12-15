/*
 * Kretsa EQ and filter: see dsp.h.
 */
#include <yaul.h>

#include "dsp.h"
#include "dsp_eq.h"

#define DSP_COEF   ((volatile uint16_t *)0x25B00700UL)     /* 64, value in bits 15-3 */
#define DSP_MPRO   ((volatile uint16_t *)0x25B00800UL)     /* 128 steps of 4 words */
#define DSP_TEMP   ((volatile uint16_t *)0x25B00C00UL)     /* 128 longwords */

#define STEP_PER_VBLANK 12                 /* knob units: end to end in 11 VBlanks */

static volatile int8_t target[2][DSP_KNOBS];
static int8_t now[2][DSP_KNOBS];

static inline void coef_set(uint32_t i, int32_t v)
{
        if (v > 4095) v = 4095;
        if (v < -4096) v = -4096;
        DSP_COEF[i] = (uint16_t)(v << 3);
}

static void deck_coefs(uint32_t deck)
{
        const int8_t *k = now[deck];
        const uint32_t c = DSP_DECK_COEF + 16 * deck;
        const int32_t l = dsp_gain[k[DSP_LOW] + DSP_KNOB];
        const int32_t m = dsp_gain[k[DSP_MID] + DSP_KNOB];
        const int32_t h = dsp_gain[k[DSP_HI] + DSP_KNOB];

        coef_set(c + 0, l / 4);
        coef_set(c + 1, l / 2);
        coef_set(c + 2, (m - h) / 4);
        coef_set(c + 3, (m + h) / 2);
        for (uint32_t i = 0; i < 5; i++) {
                coef_set(c + 4 + i, dsp_filter[k[DSP_FILTER] + DSP_KNOB][i]);
        }
}

void dsp_init(void)
{
        for (uint32_t i = 0; i < 128 * 4; i++) DSP_MPRO[i] = 0;
        for (uint32_t i = 0; i < 128 * 2; i++) DSP_TEMP[i] = 0;
        for (uint32_t i = 0; i < 64; i++) DSP_COEF[i] = 0;
        for (uint32_t i = 0; i < DSP_FIXED; i++) coef_set(i, dsp_coef[i]);
        deck_coefs(0);
        deck_coefs(1);
        for (uint32_t s = 0; s < DSP_STEPS; s++) {
                for (uint32_t w = 0; w < 4; w++) DSP_MPRO[s * 4 + w] = dsp_program[s][w];
        }
}

void dsp_set(uint8_t deck, enum dsp_knob knob, int8_t value)
{
        target[deck][knob] = value;
}

void dsp_service(void)
{
        for (uint32_t d = 0; d < 2; d++) {
                bool moved = false;
                for (uint32_t k = 0; k < DSP_KNOBS; k++) {
                        const int32_t to = target[d][k], from = now[d][k];
                        if (to != from) {
                                int32_t by = to - from;
                                if (by > STEP_PER_VBLANK) by = STEP_PER_VBLANK;
                                if (by < -STEP_PER_VBLANK) by = -STEP_PER_VBLANK;
                                now[d][k] = (int8_t)(from + by);
                                moved = true;
                        }
                }
                if (moved) deck_coefs(d);
        }
}
