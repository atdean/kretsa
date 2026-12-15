/*
 * Kretsa EQ, filter and effects: see dsp.h.
 */
#include <yaul.h>

#include "dsp.h"
#include "dsp_gen.h"

#define DSP_COEF   ((volatile uint16_t *)0x25B00700UL)     /* 64, value in bits 15-3 */
#define DSP_MADRS  ((volatile uint16_t *)0x25B00780UL)     /* 32 delay memory addresses */
#define DSP_MPRO   ((volatile uint16_t *)0x25B00800UL)     /* 128 steps of 4 words */
#define DSP_TEMP   ((volatile uint16_t *)0x25B00C00UL)     /* 128 longwords */
#define SOUND(a)   ((volatile uint16_t *)(0x25A00000UL + (a)))

#define STEP_PER_VBLANK 12                 /* knob units: end to end in 11 VBlanks */

static volatile int8_t target[2][DSP_KNOBS];
static int8_t now[2][DSP_KNOBS];

/* ------------------------------------------------------------------ effects: state
 * fx_select() and the others only leave wishes; the rest belongs to the VBlank
 * handler. */
enum { FX_RUN, FX_FADE, FX_WIPE };
#define FADE_VBLANKS   20                  /* coefficients and controls are at 0 by then */
#define WIPE_VBLANKS   8                   /* all of a deck's delay memory */
#define COEF_STEP      341                 /* most a coefficient moves per VBlank: 1/12 */
#define DECK_MEMORY    0x8000U             /* words */

static struct {
        volatile uint8_t want;
        volatile bool on;
        volatile int8_t knob[FX_KNOBS];

        uint8_t type, state, timer;
        int16_t coef[FX_COEFS_MAX];
        uint16_t echo;                     /* delay in samples */
        int16_t amount;                    /* gate and pan: depth, 1.15 */
        int32_t cut;                       /* filter: place in its range, 0.16 */
        int32_t beat;                      /* where the control signals are up to, 16.16 */
        bool locked;                       /* ... and that agrees with the deck */
        int16_t recent[16];                /* the last control values */
} fx[2];

/* Control signals: four slots (two per deck) loop over rings in sound RAM at
 * 1/256 speed, 172 values a second. We write a little ahead of them. */
#define CTRL_SLOT      16
#define CTRL_RAM(k)    (DSP_SOUND_RAM + 0x20000 + (uint32_t)(k) * 0x4000)
#define CTRL_LEN       8190U               /* plus one for interpolation */
#define CTRL_PER_VBL   188348              /* 44100 / 59.94 / 256, 16.16 */
#define CTRL_LEAD      8                   /* 46 ms */
static uint32_t ctrl_pos, ctrl_frac;       /* playing now */
static uint32_t ctrl_next;                 /* to write next; ahead of ctrl_pos, may be >= CTRL_LEN */

static inline void coef_set(uint32_t i, int32_t v)
{
        DSP_COEF[i] = (uint16_t)(clamp(v, -4096, 4095) << 3);
}

/* Is the FILTER effect using the FLT knob's filter? */
static bool filter_fx(uint32_t deck)
{
        return fx[deck].type == FX_FILTER && fx[deck].state != FX_WIPE && (fx[deck].on || fx[deck].coef[1] != 0);
}

/* ------------------------------------------------------------------ EQ */
static void deck_coefs(uint32_t deck)
{
        const int8_t *k = now[deck];
        const uint32_t c = DSP_DECK_COEF + DSP_DECK_COEFS * deck;
        const int32_t l = dsp_gain[k[DSP_LOW] + DSP_KNOB];
        const int32_t m = dsp_gain[k[DSP_MID] + DSP_KNOB];
        const int32_t h = (dsp_gain[k[DSP_HI] + DSP_KNOB] * DSP_HI_LIFT) >> 11;
        const int16_t *f = dsp_filter[k[DSP_FILTER] + DSP_KNOB];

        coef_set(c + 0, l);
        coef_set(c + 1, (m - h) / 2);
        coef_set(c + 2, -h / 2);
        coef_set(c + 3, h / 2);
        /* The last three set how much of the deck itself comes through. Some
         * effects turn it down as they come in, so the deck stays as loud. */
        const fx_type_t *t = &fx_types[fx[deck].type];
        const int32_t dry = 4096 - ((fx[deck].coef[t->duck_by] * t->duck) >> 12);
        if (!filter_fx(deck)) {
                for (uint32_t i = 0; i < 6; i++) coef_set(c + 4 + i, i < 3 ? f[i] : (f[i] * dry) >> 12);
                return;
        }
        /* The FILTER effect takes over the FLT knob's filter as its first half,
         * and replaces the sound altogether. */
        const int32_t fc = fx[deck].recent[ctrl_pos & 15] >> 3;
        coef_set(c + 4, fc);
        coef_set(c + 5, -fc);
        coef_set(c + 6, -((fc * FX_FILTER_Q1) >> 12));
        for (uint32_t i = 3; i < 6; i++) {
                /* centred, the three add up to the input whatever the frequency */
                coef_set(c + 4 + i, (dsp_filter[DSP_KNOB][i] * dry) >> 12);
        }
        coef_set(DSP_FX_COEF + DSP_FX_COEFS * deck,
            4096 - ((fc * fx_filter_q[fx[deck].knob[2] + DSP_KNOB]) >> 12));
}

/* ------------------------------------------------------------------ programs */
static uint8_t loaded[2];                  /* program of each deck */

static void step_write(uint32_t s, const uint16_t w[4], const uint16_t carry[2])
{
        volatile uint16_t *p = &DSP_MPRO[s * 4];
        p[0] = w[0] | carry[0];
        p[1] = w[1];
        p[2] = w[2] | carry[1];
        p[3] = w[3];
}

/* Each part's first step also stores the last result of the part before. */
static void program_load(uint32_t deck, uint8_t program)
{
        static const uint16_t none[2];
        loaded[deck] = program;
        const uint32_t first = DSP_EQ_STEPS + DSP_FX_STEPS * deck;
        for (uint32_t s = 1; s < DSP_FX_STEPS; s++) {
                step_write(first + s, fx_program[program][deck].word[s], none);
        }
        step_write(DSP_EQ_STEPS, fx_program[loaded[0]][0].word[0], dsp_eq_carry);
        step_write(DSP_EQ_STEPS + DSP_FX_STEPS, fx_program[loaded[1]][1].word[0], fx_program[loaded[0]][0].carry);
        step_write(0, dsp_eq_program[0], fx_program[loaded[1]][1].carry);
}

uint16_t dsp_return_word(uint8_t slot)
{
        return slot < 12 ? (7 << 5) | ((slot & 1) ? 0x0F : 0x1F) : 0;      /* hard right, hard left */
}

/* Silence what the effect adds, while its program is being replaced. */
static void fx_mute(uint32_t deck, bool mute)
{
#ifdef DECK_DIRECT
        (void)deck; (void)mute;            /* those slots' words are in use */
#else
        static const uint8_t slots[4] = { 4, 5, 8, 9 };
        for (uint32_t i = 0; i < 4; i++) {
                const uint8_t slot = (uint8_t)(slots[i] + 2 * deck);
                scsp_slot_word_set(slot, SCSP_SLOT_WORD_PAN, mute ? 0 : dsp_return_word(slot));
        }
#endif
}

static void madrs_set(uint32_t deck, uint32_t i, uint32_t v)
{
        DSP_MADRS[16 * deck + i] = (uint16_t)(DECK_MEMORY * deck + v);
}

/* (Every coefficient is 0 by now, so the deck is back at full level.) */
static void fx_start(uint32_t deck)
{
        fx[deck].type = fx[deck].want;
        fx[deck].state = FX_RUN;
        fx[deck].echo = 0;
        fx[deck].amount = 0;
        fx[deck].cut = (fx[deck].knob[0] + DSP_KNOB) << 9;
        fx[deck].locked = false;
        for (uint32_t i = 0; i < FX_COEFS_MAX; i++) {
                fx[deck].coef[i] = 0;
                coef_set(DSP_FX_COEF + DSP_FX_COEFS * deck + i, 0);
        }
        for (uint32_t i = 0; i < 16; i++) madrs_set(deck, i, fx_types[fx[deck].type].madrs[i]);
        program_load(deck, fx_types[fx[deck].type].program);
        fx_mute(deck, false);
}

/* ------------------------------------------------------------------ control signals */
static int32_t sine(uint32_t phase)        /* 0.16 turns -> 1.15 */
{
        const uint32_t i = (phase >> 8) & 255, f = phase & 255;
        return fx_sine[i] + (((fx_sine[i + 1] - fx_sine[i]) * (int32_t)f) >> 8);
}

static uint32_t step_index(const fx_type_t *t, int8_t k)
{
        const uint32_t n = t->nsteps, i = (uint32_t)(k + DSP_KNOB) * n / (2 * DSP_KNOB + 1);
        return i < n ? i : n - 1;
}

/* Knob as 0 .. 1.15 */
static int32_t knob_15(uint32_t deck, uint32_t k) { return (fx[deck].knob[k] + DSP_KNOB) << 8; }

/* Open for `duty` of the period, with soft edges; 0 .. 1.15 */
static int32_t edge(uint32_t phase, int32_t duty)
{
        const int32_t x = (int32_t)(phase & 0xFFFF);
        const int32_t in = x * 25, out = (duty - x) * 25;                  /* 1/50 of the period */
        return clamp(in < out ? in : out, 0, 32767);
}

/* The next value of both of a deck's signals. beats: of the period, 16.16 */
static void control_value(uint32_t deck, uint32_t period, int32_t v[2])
{
        uint32_t phase = 0;
        if (period != 0) {                 /* (a power of two) */
                uint32_t b = (uint32_t)fx[deck].beat & (period - 1), p = period;
                while (p < 0x10000) { p <<= 1; b <<= 1; }
                while (p > 0x10000) { p >>= 1; b >>= 1; }
                phase = b;
        }
        v[0] = v[1] = 0;
        switch (fx[deck].type) {
        case FX_FLANGE:
        case FX_CHORUS: {
                const int32_t depth = fx[deck].type == FX_CHORUS ? knob_15(deck, 2) : 32768;
                for (uint32_t i = 0; i < 2; i++) {
                        v[i] = ((((sine(phase + i * 0x4000) + 32768) * 127) >> 8) * (depth >> 3)) >> 12;
                }
                break;
        }
        case FX_PHASER: {
                const uint32_t x = (uint32_t)(sine(phase) + 32767);        /* 0 .. 65534 */
                const uint32_t i = x >> 10, f = x & 1023;
                v[0] = v[1] = fx_phaser[i] + (((fx_phaser[i + 1] - fx_phaser[i]) * (int32_t)f) >> 10);
                break;
        }
        case FX_FILTER: {
                fx[deck].cut += ((knob_15(deck, 0) << 1) - fx[deck].cut) / 4;
                const int32_t swing = period != 0 ? (sine(phase) * (FX_FILTER_SWING >> 4)) >> 11 : 0;
                const uint32_t x = (uint32_t)clamp(fx[deck].cut + swing, 0, 65535);
                const uint32_t i = x >> 9, f = x & 511;
                v[0] = v[1] = fx_cutoff[i] + (((fx_cutoff[i + 1] - fx_cutoff[i]) * (int32_t)f) >> 9);
                break;
        }
        case FX_GATE: {
                const int32_t duty = 13107 + ((knob_15(deck, 2) * 45875) >> 15);
                v[0] = v[1] = -((fx[deck].amount * ((32767 - edge(phase, duty)) >> 1)) >> 14);
                break;
        }
        case FX_PAN:
                for (uint32_t i = 0; i < 2; i++) {
                        const uint32_t apart = i ? (uint32_t)knob_15(deck, 2) : 0;       /* up to half a turn */
                        v[i] = -((fx[deck].amount * ((32767 - sine(phase + apart)) >> 2)) >> 14);
                }
                break;
        default:
                break;
        }
}

static void ctrl_write(uint32_t k, uint32_t at, int32_t v)
{
        volatile uint16_t *ring = SOUND(CTRL_RAM(k));
        if (at >= CTRL_LEN) at -= CTRL_LEN;
        ring[at] = (uint16_t)(int16_t)v;
        if (at == 0) ring[CTRL_LEN] = (uint16_t)(int16_t)v;
}

static void ctrl_init(void)
{
        for (uint32_t k = 0; k < 4; k++) {
                const uint8_t slot = (uint8_t)(CTRL_SLOT + k);
                const uint32_t sa = CTRL_RAM(k);
                scsp_slot_word_set(slot, SCSP_SLOT_WORD_KYONEX, (1 << 5) | ((sa >> 16) & 0x0F));
                scsp_slot_word_set(slot, SCSP_SLOT_WORD_SA, sa & 0xFFFF);
                scsp_slot_word_set(slot, SCSP_SLOT_WORD_LSA, 0);
                scsp_slot_word_set(slot, SCSP_SLOT_WORD_LEA, CTRL_LEN);
                scsp_slot_word_set(slot, SCSP_SLOT_WORD_EG1, 0x001F);
                scsp_slot_word_set(slot, SCSP_SLOT_WORD_EG2, (0xF << 10) | 0x1F);
                scsp_slot_word_set(slot, SCSP_SLOT_WORD_TL, 0);
                scsp_slot_word_set(slot, SCSP_SLOT_WORD_MDL, 0);
                scsp_slot_word_set(slot, SCSP_SLOT_WORD_OCT_FNS, 8 << 11);      /* OCT -8 */
                scsp_slot_word_set(slot, SCSP_SLOT_WORD_LFO, 0);
                scsp_slot_word_set(slot, SCSP_SLOT_WORD_ISEL, (uint16_t)((4 + k) << 3) | 7);
                scsp_slot_word_set(slot, SCSP_SLOT_WORD_PAN, 0);
        }
}

/* Together with the clock, so from the first dsp_service(): tracks load
 * between dsp_init() and that. */
static void ctrl_start(void)
{
        for (uint32_t k = 0; k < 4; k++) scsp_slot_kyonb_set((uint8_t)(CTRL_SLOT + k), true);
        scsp_slot_kyonex_execute();
        ctrl_pos = ctrl_frac = 0;
        ctrl_next = 0;
}

/* Where the slots are in their rings: by the clock, held to what the chip says
 * (it only tells the half) whenever they are about to cross into a half. */
static int8_t ctrl_half = -1;              /* from the slot monitor; -1 = not asked */

static bool ctrl_crossing(void)
{
        return ctrl_pos < 40 || (ctrl_pos >= 4096 - 40 && ctrl_pos < 4096 + 40) || ctrl_pos >= CTRL_LEN - 40;
}

uint8_t dsp_monitor_slot(void) { return ctrl_crossing() ? CTRL_SLOT : 0xFF; }
void dsp_monitor(uint8_t ca) { ctrl_half = ca & 1; }

static void ctrl_clock(void)
{
        ctrl_frac += CTRL_PER_VBL;
        ctrl_pos += ctrl_frac >> 16;
        ctrl_frac &= 0xFFFF;
        if (ctrl_half >= 0 && ctrl_crossing()) {
                const bool upper = ctrl_half != 0;
                if (ctrl_pos >= 4096 - 40 && ctrl_pos < 4096 + 40) {
                        if (upper && ctrl_pos < 4096) ctrl_pos = 4096;
                        if (!upper && ctrl_pos >= 4096) ctrl_pos = 4095;
                } else if (upper) {
                        if (ctrl_pos < 40) ctrl_pos = 0;                   /* not round yet */
                        else if (ctrl_pos >= CTRL_LEN) ctrl_pos = CTRL_LEN - 1;
                } else if (ctrl_pos >= 4096 && ctrl_pos < CTRL_LEN) {
                        ctrl_pos = CTRL_LEN;
                }
        }
        ctrl_half = -1;
        if (ctrl_pos >= CTRL_LEN) {
                ctrl_pos -= CTRL_LEN;
                ctrl_next -= CTRL_LEN;
        }
}

/* ------------------------------------------------------------------ effects: service */
static void fx_coefs_update(uint32_t deck, const dsp_beat_t *b)
{
        const fx_type_t *t = &fx_types[fx[deck].type];
        const bool on = fx[deck].on, fade = fx[deck].state == FX_FADE;
        bool dip = false;

        if (fx[deck].type == FX_ECHO) {
                /* A new delay time would click: let the echoes fade out first. */
                const uint32_t bpm = b->bpm_x100 ? b->bpm_x100 : 12000;
                uint32_t len = (uint32_t)(((uint64_t)t->step[step_index(t, fx[deck].knob[1])].beats * 264600000U / bpm) >> 16);
                while (len > FX_ECHO_LINE - 16) len >>= 1;
                const int32_t off = (int32_t)len - fx[deck].echo;
                dip = off > 1 || off < -1;
                if (dip && fx[deck].coef[4] == 0) {
                        fx[deck].echo = (uint16_t)len;
                        madrs_set(deck, 0, len);
                        madrs_set(deck, 1, FX_ECHO_LINE + len);
                        dip = false;
                }
        }
        for (uint32_t i = 0; i < t->ncoefs; i++) {
                int32_t v = fx_curve[t->coef[i].curve_a][fx[deck].knob[t->coef[i].knob_a] + DSP_KNOB];
                if (t->coef[i].curve_b >= 0) {
                        v = (v * fx_curve[t->coef[i].curve_b][fx[deck].knob[t->coef[i].knob_b] + DSP_KNOB]) >> 12;
                }
                if (fade || (t->coef[i].gated && !on) || (dip && i == 4)) v = 0;
                const int32_t from = fx[deck].coef[i];
                if (v == from) continue;
                fx[deck].coef[i] = (int16_t)(from + clamp(v - from, -COEF_STEP, COEF_STEP));
                if (fx[deck].type != FX_FILTER || i != 0) {
                        coef_set(DSP_FX_COEF + DSP_FX_COEFS * deck + i, fx[deck].coef[i]);
                }
        }
        const int32_t depth = (on && !fade) ? clamp(knob_15(deck, 0), 0, 32767) : 0;
        fx[deck].amount = (int16_t)(fx[deck].amount + clamp(depth - fx[deck].amount, -8 * COEF_STEP, 8 * COEF_STEP));
}

static void fx_service(uint32_t deck, const dsp_beat_t *b)
{
        const bool was_filter = filter_fx(deck);

        switch (fx[deck].state) {
        case FX_RUN:
                if (fx[deck].want != fx[deck].type) {
                        fx[deck].state = FX_FADE;
                        fx[deck].timer = FADE_VBLANKS;
                }
                break;
        case FX_FADE:
                if (--fx[deck].timer == 0) {
                        fx_mute(deck, true);
                        fx[deck].state = FX_WIPE;
                        fx[deck].timer = WIPE_VBLANKS;
                        for (uint32_t i = 0; i < 8; i++) madrs_set(deck, 8 + i, i * (DECK_MEMORY / 8));
                        program_load(deck, P_WIPE);
                }
                break;
        default:
                if (--fx[deck].timer == 0) fx_start(deck);
                break;
        }
        if (fx[deck].state != FX_WIPE) fx_coefs_update(deck, b);

        /* Control signals, on the deck's beat: at its tempo, and steered gently
         * towards where it will be when they are heard. */
        const fx_type_t *t = &fx_types[fx[deck].type];
        const uint32_t period = t->nsteps != 0 ? t->step[step_index(t, fx[deck].knob[1])].beats : 0;
        const bool moving = fx[deck].type != FX_ECHO && period != 0;
        int32_t by = (b->per_vblank * 5701) >> 14;                         /* beats per value */
        if (by == 0) by = 761;                                             /* no grid: 120 BPM */
        if (moving && b->playing) {
                int32_t off = b->beat + (int32_t)(ctrl_next - ctrl_pos) * by - fx[deck].beat;
                off &= (int32_t)(period - 1);
                if (off >= (int32_t)(period / 2)) off -= (int32_t)period;
                const int32_t most = by;   /* (spread over about three values) */
                fx[deck].beat += fx[deck].locked ? clamp(off / 8, -most, most) : off;
                fx[deck].locked = true;
        }
        for (uint32_t at = ctrl_next; at <= ctrl_pos + CTRL_LEAD; at++) {
                int32_t v[2];
                control_value(deck, moving ? period : 0, v);
                ctrl_write(2 * deck, at, v[0]);
                ctrl_write(2 * deck + 1, at, v[1]);
                fx[deck].recent[(at >= CTRL_LEN ? at - CTRL_LEN : at) & 15] = (int16_t)v[0];
                fx[deck].beat += by;
        }
        if (was_filter || filter_fx(deck) || fx_types[fx[deck].type].duck != 0) deck_coefs(deck);
}

uint8_t fx_count(void) { return FX_TYPES; }
const char *fx_name(uint8_t type) { return fx_types[type].name; }
const char *fx_knob_name(uint8_t type, uint8_t knob) { return fx_types[type].knob[knob]; }
int8_t fx_knob_start(uint8_t type, uint8_t knob) { return fx_types[type].start[knob]; }

const char *fx_step_name(uint8_t type, uint8_t knob, int8_t value)
{
        const fx_type_t *t = &fx_types[type];
        return (knob == 1 && t->nsteps != 0) ? t->step[step_index(t, value)].name : NULL;
}

void fx_select(uint8_t deck, uint8_t type) { fx[deck].want = type; }
void fx_switch(uint8_t deck, bool on) { fx[deck].on = on; }
void fx_knob(uint8_t deck, uint8_t knob, int8_t value) { fx[deck].knob[knob] = value; }

/* ------------------------------------------------------------------ */
void dsp_init(void)
{
        for (uint32_t i = 0; i < 128 * 4; i++) DSP_MPRO[i] = 0;
        for (uint32_t i = 0; i < 128 * 2; i++) DSP_TEMP[i] = 0;
        for (uint32_t i = 0; i < 64; i++) DSP_COEF[i] = 0;
        for (uint32_t a = DSP_SOUND_RAM; a < 0x80000; a += 2) *SOUND(a) = 0;
        /* Delay memory: a ring of 64K words */
        scsp_rbl_rbp_set((uint16_t)(3 << 7 | DSP_SOUND_RAM >> 13));
        for (uint32_t i = 0; i < DSP_FIXED; i++) coef_set(i, dsp_coef[i]);
        static const uint16_t none[2];
        for (uint32_t s = 0; s < DSP_EQ_STEPS; s++) step_write(s, dsp_eq_program[s], none);
        for (uint32_t d = 0; d < 2; d++) {
                for (uint32_t k = 0; k < FX_KNOBS; k++) fx[d].knob[k] = fx_types[0].start[k];
                fx_start(d);
                deck_coefs(d);
        }
        ctrl_init();
}

void dsp_set(uint8_t deck, enum dsp_knob knob, int8_t value)
{
        target[deck][knob] = value;
}

void dsp_service(const dsp_beat_t beat[2])
{
        for (uint32_t d = 0; d < 2; d++) {
                bool moved = false;
                for (uint32_t k = 0; k < DSP_KNOBS; k++) {
                        const int32_t to = target[d][k], from = now[d][k];
                        if (to != from) {
                                now[d][k] = (int8_t)(from + clamp(to - from, -STEP_PER_VBLANK, STEP_PER_VBLANK));
                                moved = true;
                        }
                }
                if (moved) deck_coefs(d);
        }
        static bool started;
        if (started) ctrl_clock(); else ctrl_start();
        started = true;
        for (uint32_t d = 0; d < 2; d++) fx_service(d, &beat[d]);
        if (ctrl_next <= ctrl_pos + CTRL_LEAD) ctrl_next = ctrl_pos + CTRL_LEAD + 1;
}
