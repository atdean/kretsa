/*
 * Kretsa: two decks, a mixer and a library on the Saturn.
 *
 * deck.c streams and plays from the VBlank interrupt; ui.c draws; this file
 * loads things and turns the pad into actions. Pad 1 works on the deck whose
 * letter is lit (Y switches):
 *   A play/pause   B back to start   START sync tempo to the other deck
 *   X pitch reset  LEFT/RIGHT pitch -/+0.1 %   L/R pitch -/+1 %
 *   Z + LEFT/RIGHT crossfader       UP/DOWN pick a track   C load it
 *
 * Built with KRETSA_SELFTEST, it plays a fixed script instead (see
 * selftest()), for tools/verify_playback.py to check against a recording.
 */
#include <yaul.h>

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "deck.h"
#include "trackdb.h"
#include "ui.h"

/* Low work RAM, 1 MB */
#define DB_BUFFER       ((uint8_t *)LWRAM(0x00000))     /* TRACKS.DB: 511 tracks */
#define DB_BYTES        0x40000U
#define THUMB_BUFFER    ((uint8_t *)LWRAM(0x40000))
#define THUMB_BYTES     0x18000U
#define WFM_BUFFER(d)   ((uint8_t *)LWRAM(0x58000 + (d) * 0x50000))  /* 27 min each */
#define WFM_BYTES       0x50000U
#define COVER_BUFFER    ((uint8_t *)LWRAM(0xF8000))
#define UI_BIN_BUFFER   THUMB_BUFFER                    /* before the thumbs load */

#define XFADE_MAX 16

void bench_run(uint32_t fad);

static cdfs_filelist_t filelist;
static deck_t deck_a, deck_b;
static deck_t *const decks[2] = { &deck_a, &deck_b };
static ui_state_t ui = { .deck = { &deck_a, &deck_b }, .xfade_max = XFADE_MAX };
static uint8_t xfade = XFADE_MAX / 2;  /* 0 = all A, 16 = all B */
static volatile uint32_t vblanks;

static const cdfs_filelist_entry_t *find_entry(const char *name)
{
        for (uint32_t i = 0; i < filelist.entries_count; i++) {
                if (strcmp(filelist.entries[i].name, name) == 0) {
                        return &filelist.entries[i];
                }
        }
        return NULL;
}

/* Read a file from the current directory listing. */
static bool read_file(const char *name, void *dst, uint32_t max)
{
        const cdfs_filelist_entry_t *e = find_entry(name);
        return e != NULL && e->size <= max && deck_cd_read(e->starting_fad, dst, e->size);
}

static void show(void)
{
        vdp2_sync();
        vdp2_sync_wait();
}

static void __noreturn stop(const char *message)
{
        ui_notice(message);
        for (;;) show();
}

static const trackdb_header_t *load_library(void)
{
        const cdfs_filelist_entry_t *dir = find_entry("TRACKS");
        if (dir == NULL || dir->type != CDFS_ENTRY_TYPE_DIRECTORY) {
                return NULL;
        }
        const cdfs_filelist_entry_t entry = *dir;
        cdfs_filelist_read(&filelist, entry);
        if (!read_file("TRACKS.DB", DB_BUFFER, DB_BYTES)) {
                return NULL;
        }
        const trackdb_header_t *h = (const trackdb_header_t *)DB_BUFFER;
        if (memcmp(h->magic, TRACKDB_MAGIC, 8) != 0 || h->version != TRACKDB_VERSION ||
            h->record_size != TRACKDB_RECORD_SIZE || h->count == 0) {
                return NULL;
        }
        return h;
}

static const trackdb_record_t *track_at(const trackdb_header_t *h, uint32_t i)
{
        return (const trackdb_record_t *)(h + 1) + i;
}

/* Load a track onto a deck: audio first, then its waveform and cover. */
static bool load_track(uint8_t i, const trackdb_record_t *t)
{
        char name[16];
        snprintf(name, sizeof(name), "%.8s.ADP", t->base);
        const cdfs_filelist_entry_t *adp = find_entry(name);
        if (adp == NULL) {
                return false;
        }
        deck_load(decks[i], t, adp->starting_fad);

        snprintf(name, sizeof(name), "%.8s.WFM", t->base);
        const bool wfm = read_file(name, WFM_BUFFER(i), WFM_BYTES);
        snprintf(name, sizeof(name), "%.8s.CVP", t->base);
        const bool cover = read_file(name, COVER_BUFFER, UI_COVER_BYTES);
        ui_deck_loaded(i, wfm ? WFM_BUFFER(i) : NULL, cover ? COVER_BUFFER : NULL);
        return true;
}

/* Crossfader: each side stays at full level up to the centre, then fades. */
static void __unused xfade_set(uint8_t x)
{
        static const uint8_t fade_tl[XFADE_MAX / 2 + 1] = {
                0, 3, 7, 12, 18, 26, 37, 56, DECK_TL_OFF
        };
        xfade = x;
        deck_fader_set(&deck_a, fade_tl[x > XFADE_MAX / 2 ? x - XFADE_MAX / 2 : 0]);
        deck_fader_set(&deck_b, fade_tl[x < XFADE_MAX / 2 ? XFADE_MAX / 2 - x : 0]);
}

#if defined(KRETSA_SELFTEST) && KRETSA_SELFTEST < 3
#define SCRIPTED 1             /* the script drives the decks, not the pad */
/* Fixed scripts on the VBlank clock (60 Hz); verify_playback.py knows them.
 * KRETSA_SELFTEST=1, one deck:
 *   0 s   A plays T000 from 0:00     10 s  +6 %       20 s  -6 %
 *   30 s  pitch 0, seek to 2:00      40 s  pause      42 s  play
 * KRETSA_SELFTEST=2, two decks:
 *   0 s   A plays T000 from 0:00, B plays T001 from 1:00, crossfader all A
 *   10 s  crossfader all B
 *   20 s  B syncs to A, crossfader centre (both)
 * KRETSA_SELFTEST=3 scripts button presses instead: see pad_script().      */
static void selftest(void)
{
        static uint8_t step;
        const uint32_t t = vblanks;

#if KRETSA_SELFTEST == 1
        switch (step) {
        case 0: if (t >= 60 * 10) { deck_pitch_set(&deck_a, 600); step++; } break;
        case 1: if (t >= 60 * 20) { deck_pitch_set(&deck_a, -600); step++; } break;
        case 2: if (t >= 60 * 30) { deck_pitch_set(&deck_a, 0); deck_seek(&deck_a, 44100 * 120); step++; } break;
        case 3: if (t >= 60 * 40) { deck_pause(&deck_a); step++; } break;
        case 4: if (t >= 60 * 42) { deck_play(&deck_a); step++; } break;
        default: break;
        }
#else
        switch (step) {
        case 0: if (t >= 60 * 10) { xfade_set(XFADE_MAX); step++; } break;
        case 1: if (t >= 60 * 20) { deck_sync_to(&deck_b, &deck_a); xfade_set(XFADE_MAX / 2); step++; } break;
        default: break;
        }
#endif
}
#else
static smpc_peripheral_digital_t pad;

static int16_t clamp_pitch(int32_t p)
{
        return (int16_t)(p > 800 ? 800 : p < -800 ? -800 : p);
}

/* Sampled every VBlank so a press is never lost; the main loop takes the
 * accumulated presses. Holding the D-pad repeats after 0.3 s, 15 a second. */
static smpc_peripheral_digital_t pad_taps;

#ifdef KRETSA_SELFTEST
/* KRETSA_SELFTEST=3: press buttons on a schedule, to test controls(). Ends
 * with deck B focused, playing track 3 at +0.33 %, crossfader at 5 of 16. */
static void pad_script(void)
{
        enum { RIGHT = 0x8000, LEFT = 0x4000, DOWN = 0x2000, UP = 0x1000, START = 0x0800,
               A = 0x0400, C = 0x0200, B = 0x0100, R = 0x0080, X = 0x0040, Y = 0x0020, Z = 0x0010, L = 0x0008 };
        static const struct { uint16_t from, to, buttons; } script[] = {
                { 60, 63, A },                  /* play A */
                { 120, 123, Y },                /* focus B */
                { 150, 153, A },                /* play B */
                { 180, 183, START },            /* sync B to A */
                { 300, 303, DOWN }, { 320, 323, DOWN },
                { 360, 363, C },                /* load track 3 on B; keeps playing */
                { 480, 483, R },                /* +1 % */
                { 540, 600, Z }, { 550, 553, LEFT | Z }, { 560, 563, LEFT | Z }, { 570, 573, LEFT | Z },
                { 660, 664, UP }, { 720, 724, DOWN },
        };
        uint16_t now = 0;
        for (uint32_t i = 0; i < sizeof(script) / sizeof(script[0]); i++) {
                if (vblanks >= script[i].from && vblanks < script[i].to) now |= script[i].buttons;
        }
        static uint16_t before;
        pad.pressed.raw = now;
        pad.held.raw = now & (uint16_t)~before;
        before = now;
}
#endif

static void pad_sample(void)
{
        static uint8_t held_for;

        smpc_peripheral_process();
        smpc_peripheral_digital_port(1, &pad);
#ifdef KRETSA_SELFTEST
        pad_script();
#endif
        uint16_t taps = pad.held.raw;
        const uint16_t dpad = pad.pressed.raw & 0xF000;
        if (dpad == 0 || (taps & 0xF000) != 0) {
                held_for = 0;
        } else if (++held_for >= 22) {
                held_for = 18;
                taps |= dpad;
        }
        pad_taps.held.raw |= taps;
}

static void controls(void)
{
        smpc_peripheral_digital_t in;

        const uint8_t mask = cpu_intc_mask_get();
        cpu_intc_mask_set(15);
        in = pad_taps;
        in.pressed = pad.pressed;
        pad_taps.held.raw = 0;
        cpu_intc_mask_set(mask);

        if (in.held.button.y) ui.focus ^= 1;

        const uint8_t f = ui.focus;
        deck_t *d = decks[f];
        const int16_t p = d->pitch_x100;

        if (in.held.button.a) {
                if (d->playing) deck_pause(d); else deck_play(d);
        }
        if (in.held.button.b) deck_seek(d, 0);
        if (in.held.button.x) deck_pitch_set(d, 0);
        if (in.pressed.button.z) {
                if (in.held.button.right && xfade < XFADE_MAX) xfade_set(xfade + 1);
                if (in.held.button.left && xfade > 0) xfade_set(xfade - 1);
        } else {
                if (in.held.button.right) deck_pitch_set(d, clamp_pitch(p + 10));
                if (in.held.button.left) deck_pitch_set(d, clamp_pitch(p - 10));
        }
        if (in.held.button.r) deck_pitch_set(d, clamp_pitch(p + 100));
        if (in.held.button.l) deck_pitch_set(d, clamp_pitch(p - 100));
        if (d->pitch_x100 != p) {                  /* nudged by hand: no longer in sync */
                ui.synced[f] = false;
                if (ui.synced[f ^ 1]) ui.synced[f ^ 1] = false;
        }
        if (in.held.button.start) {
                deck_sync_to(d, decks[f ^ 1]);
                ui.synced[f] = true;
                ui.synced[f ^ 1] = false;
                ui.master = f ^ 1;
        }
        if (in.held.button.down && ui.sel + 1 < ui.db->count) ui.sel++;
        if (in.held.button.up && ui.sel > 0) ui.sel--;
        if (in.held.button.c) {
                const bool was_playing = d->playing;
                if (load_track(f, track_at(ui.db, ui.sel))) {
                        ui.synced[f] = ui.synced[f ^ 1] = false;
                        if (was_playing) deck_play(d);
                }
        }
}
#endif

static void status_line(void)
{
        char s[128];
        uint32_t secs = 0;

        for (uint32_t i = 0; i < ui.db->count; i++) {
                secs += track_at(ui.db, i)->frames / track_at(ui.db, i)->sample_rate;
        }
        snprintf(s, sizeof(s), "%u tracks \x7f %lu:%02lu \x7f on disc \x7f deck buffers %lu s / %lu s \x7f underruns %lu \x7f cd errors %lu",
            ui.db->count, secs / 60, secs % 60, deck_buffered_x10(&deck_a) / 10, deck_buffered_x10(&deck_b) / 10,
            deck_a.stats.underruns + deck_b.stats.underruns,
            deck_a.stats.cd_errors + deck_b.stats.cd_errors);
        ui_notice(s);
}

int main(void)
{
        cdfs_filelist_entry_t *entries = cdfs_entries_alloc(-1);
        cdfs_config_default_set();
        cdfs_filelist_init(&filelist, entries, -1);
        cdfs_filelist_root_read(&filelist);

#ifdef KRETSA_BENCH
        dbgio_init();
        dbgio_dev_default_init(DBGIO_DEV_VDP2_ASYNC);
        dbgio_dev_font_load();
        dram_cart_init();
        load_library();
        const cdfs_filelist_entry_t *bf = find_entry("T000.ADP");
        bench_run(bf != NULL ? bf->starting_fad : 150);
#endif

        if (!read_file("UI.BIN", UI_BIN_BUFFER, THUMB_BYTES) || !ui_init(UI_BIN_BUFFER)) {
                vdp2_scrn_back_color_set(VDP2_VRAM_ADDR(3, 0x01FFFE), RGB1555(1, 20, 2, 2));
                for (;;) show();
        }
        ui_notice("Reading the library...");
        show();

        dram_cart_init();
        ui.cart_ok = dram_cart_id_get() == DRAM_CART_ID_4MIB;
        if (!ui.cart_ok) stop("No 4 MB RAM cart found. Kretsa needs one for its deck buffers.");
        ui.db = load_library();
        if (ui.db == NULL) stop("No track library on this disc. Make one with tools/trackconv.py.");
        ui.thumbs = read_file("THUMBS.BIN", THUMB_BUFFER, THUMB_BYTES) ? THUMB_BUFFER : NULL;

        /* Sound RAM: deck A rings at 0x00000/0x10000, deck B at 0x20000/0x30000.
         * Cart: 2 MB each. */
        uint8_t *cart = (uint8_t *)dram_cart_area_get();
        deck_init(&deck_a, 0, 1, 0x00000, cart);
        deck_init(&deck_b, 2, 3, 0x20000, cart + DECK_CART_BYTES);
        load_track(0, track_at(ui.db, 0));
        if (ui.db->count > 1) load_track(1, track_at(ui.db, 1));
        xfade_set(XFADE_MAX / 2);

#if defined(KRETSA_SELFTEST) && KRETSA_SELFTEST == 2
        deck_seek(&deck_b, 44100 * 60);
        xfade_set(0);
        deck_play(&deck_a);
        deck_play(&deck_b);
#elif defined(SCRIPTED)
        deck_play(&deck_a);
#endif
        vblanks = 0;
#ifndef SCRIPTED
        pad_taps.held.raw = 0;             /* ignore presses made while loading */
#endif

        /* One pass per frame. The decks don't depend on it keeping up. */
        uint32_t idle = 0, since = 0, irq = 0, status_at = 0;
        for (;;) {
#ifdef SCRIPTED
                selftest();
#else
                controls();
#endif
                ui.xfade = xfade;
                ui_update(&ui);
                if (vblanks - status_at >= 60) {
                        status_at = vblanks;
                        status_line();
                }
                vdp2_sync();
                const uint16_t t0 = cpu_frt_count_get();
                vdp2_sync_wait();
                idle += (uint16_t)(cpu_frt_count_get() - t0);

                if (vblanks - since >= 30) {       /* share of the last half second in use */
                        const uint32_t ticks = (vblanks - since) * 3737;   /* 223.7 kHz / 59.94 */
                        const uint32_t irq_now = deck_cd_stats.irq_audio + deck_cd_stats.irq_cd;
                        const uint32_t busy = (ticks > idle ? ticks - idle : 0) + irq_now - irq;
                        ui.cpu_pct = (uint8_t)(busy >= ticks ? 100 : busy * 100 / ticks);
                        irq = irq_now;
                        idle = 0;
                        since = vblanks;
                }
        }
}

static void vblank_in(void *work __unused)
{
        vblanks++;
#ifndef SCRIPTED
        pad_sample();
#endif
        if (deck_b.cart != NULL) {
                decks_service(decks, 2);
        }
}

static void vblank_out(void *work __unused)
{
        smpc_peripheral_intback_issue();
}

void user_init(void)
{
#ifdef KRETSA_BENCH
        vdp2_tvmd_display_res_set(VDP2_TVMD_INTERLACE_NONE, VDP2_TVMD_HORZ_NORMAL_A, VDP2_TVMD_VERT_224);
        vdp2_scrn_back_color_set(VDP2_VRAM_ADDR(3, 0x01FFFE), RGB1555(1, 4, 4, 5));
        vdp2_tvmd_display_set();
#else
        ui_video_init();
#endif
        cpu_frt_init(CPU_FRT_CLOCK_DIV_128);
        cd_block_init();
        smpc_peripheral_init();
        deck_audio_init();             /* before the INTBACK handler goes in */

        vdp_sync_vblank_in_set(vblank_in, NULL);
        vdp_sync_vblank_out_set(vblank_out, NULL);
}