/*
 * Kretsa: two-deck playback prototype.
 *
 * Boot checks (4 MB cart, track library), then decks A and B playing tracks
 * from the disc: ADPCM decoded on the SH-2, mixed and pitched by the SCSP.
 *
 * Pad 1 (controls act on the deck in [brackets]; Y switches):
 *   A play/pause   B back to start   START sync to the other deck
 *   X pitch reset  LEFT/RIGHT pitch -/+0.1 %   L/R pitch -/+1 %
 *   Z + LEFT/RIGHT crossfader       UP/DOWN pick a track   C load it
 *
 * Built with -DKRETSA_SELFTEST, it plays a fixed script instead (see
 * selftest()), for tools/verify_playback.py to check against a recording.
 */
#include <yaul.h>

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "deck.h"
#include "trackdb.h"

/* Low work RAM: 1 MB, unused by the program image. */
#define DB_BUFFER ((uint8_t *)LWRAM(0))

#define XFADE_MAX 16

void bench_run(uint32_t fad);

static cdfs_filelist_t filelist;
static deck_t deck_a, deck_b;
static deck_t *const decks[2] = { &deck_a, &deck_b };
static uint8_t focus;                  /* deck the pad controls */
static uint8_t xfade = XFADE_MAX / 2;  /* 0 = all A, 16 = all B */
static volatile uint32_t vblanks;
static uint32_t loops;

static void flush(void)
{
        dbgio_flush();
        vdp2_sync();
        vdp2_sync_wait();
}

static const cdfs_filelist_entry_t *find_entry(const char *name)
{
        for (uint32_t i = 0; i < filelist.entries_count; i++) {
                if (strcmp(filelist.entries[i].name, name) == 0) {
                        return &filelist.entries[i];
                }
        }
        return NULL;
}

static bool check_cart(void)
{
        dram_cart_init();
        const uint32_t id = dram_cart_id_get();

        if (id == DRAM_CART_ID_4MIB) {
                return true;
        }
        dbgio_puts(id == DRAM_CART_ID_1MIB
            ? " RAM cart: 1 MB found, Kretsa needs 4 MB\n"
            : " RAM cart: none found, Kretsa needs 4 MB\n");
        return false;
}

static const trackdb_header_t *load_library(void)
{
        cdfs_filelist_root_read(&filelist);
        const cdfs_filelist_entry_t *dir = find_entry("TRACKS");
        if (dir == NULL || dir->type != CDFS_ENTRY_TYPE_DIRECTORY) {
                dbgio_puts(" Library: no TRACKS directory\n");
                return NULL;
        }
        cdfs_filelist_read(&filelist, *dir);

        const cdfs_filelist_entry_t *db = find_entry("TRACKS.DB");
        if (db == NULL || cd_block_sectors_read(db->starting_fad, DB_BUFFER, db->size) != 0) {
                dbgio_puts(" Library: can't read TRACKS.DB\n");
                return NULL;
        }
        const trackdb_header_t *h = (const trackdb_header_t *)DB_BUFFER;
        if (memcmp(h->magic, TRACKDB_MAGIC, 8) != 0 || h->version != TRACKDB_VERSION ||
            h->record_size != TRACKDB_RECORD_SIZE) {
                dbgio_puts(" Library: TRACKS.DB has the wrong format\n");
                return NULL;
        }
        return h;
}

static const trackdb_record_t *track_at(const trackdb_header_t *h, uint32_t i)
{
        return (const trackdb_record_t *)(h + 1) + i;
}

static bool load_track(deck_t *d, const trackdb_record_t *t)
{
        char name[16];
        snprintf(name, sizeof(name), "%.8s.ADP", t->base);
        const cdfs_filelist_entry_t *adp = find_entry(name);
        if (adp == NULL) {
                return false;
        }
        deck_load(d, t, adp->starting_fad);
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

#ifdef KRETSA_SELFTEST
/* Fixed scripts on the VBlank clock (60 Hz); verify_playback.py knows them.
 * KRETSA_SELFTEST=1, one deck:
 *   0 s   A plays T000 from 0:00     10 s  +6 %       20 s  -6 %
 *   30 s  pitch 0, seek to 2:00      40 s  pause      42 s  play
 * KRETSA_SELFTEST=2, two decks:
 *   0 s   A plays T000 from 0:00, B plays T001 from 1:00, crossfader all A
 *   10 s  crossfader all B
 *   20 s  B syncs to A, crossfader centre (both)                          */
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

/* Sampled every VBlank so a press is never lost, however long a redraw takes;
 * the main loop takes the accumulated presses. */
static smpc_peripheral_digital_t pad_taps;

static void pad_sample(void)
{
        smpc_peripheral_process();
        smpc_peripheral_digital_port(1, &pad);
        pad_taps.held.raw |= pad.held.raw;
}

static void controls(const trackdb_header_t *h, uint32_t *sel)
{
        smpc_peripheral_digital_t in;

        const uint8_t mask = cpu_intc_mask_get();
        cpu_intc_mask_set(15);
        in = pad_taps;
        in.pressed = pad.pressed;
        pad_taps.held.raw = 0;
        cpu_intc_mask_set(mask);

        if (in.held.button.y) focus ^= 1;

        deck_t *d = decks[focus];
        const int16_t p = d->pitch_x100;

        if (in.held.button.a) {
                if (d->playing) deck_pause(d); else deck_play(d);
        }
        if (in.held.button.b) deck_seek(d, 0);
        if (in.held.button.start) deck_sync_to(d, decks[focus ^ 1]);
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
        if (in.held.button.down && *sel + 1 < h->count) (*sel)++;
        if (in.held.button.up && *sel > 0) (*sel)--;
        if (in.held.button.c) {
                const bool was_playing = d->playing;
                if (load_track(d, track_at(h, *sel)) && was_playing) deck_play(d);
        }
}
#endif

static void deck_status(const deck_t *d, char letter, bool focused)
{
        const trackdb_record_t *t = d->track;
        if (t == NULL) {
                dbgio_printf(" %c%c%c (empty)\n\n\n\n", focused ? '[' : ' ', letter, focused ? ']' : ' ');
                return;
        }
        const uint32_t tenths = deck_position(d) / 4410;
        const int32_t p = d->pitch_x100;
        const uint32_t bpm = deck_bpm_x100(d);
        const uint32_t buf = deck_buffered_x10(d);

        dbgio_printf(" %c%c%c %-34.34s\n", focused ? '[' : ' ', letter, focused ? ']' : ' ', t->artist);
        dbgio_printf("     %-34.34s\n", t->title);
        dbgio_printf("     %-5s %02lu:%02lu.%lu %c%lu.%02lu%% %3lu.%02lu BPM \n",
            d->playing ? "PLAY" : "PAUSE",
            tenths / 600, (tenths / 10) % 60, tenths % 10,
            p < 0 ? '-' : '+', (uint32_t)abs(p) / 100, (uint32_t)abs(p) % 100,
            bpm / 100, bpm % 100);
        dbgio_printf("     BUF %2lu.%lus  UND %-3lu DEC %lu.%lums  \n",
            buf / 10, buf % 10, d->stats.underruns,
            d->stats.decode_us / 1000, (d->stats.decode_us / 100) % 10);
}

static void status(const trackdb_header_t *h, uint32_t sel)
{
        char bar[XFADE_MAX + 2];

        dbgio_puts("\x1b[H");
        dbgio_puts(" K R E T S A                   2 decks\n");
        dbgio_puts(" --------------------------------------\n");
        deck_status(&deck_a, 'A', focus == 0);
        dbgio_puts("\n");
        deck_status(&deck_b, 'B', focus == 1);

        for (uint32_t i = 0; i <= XFADE_MAX; i++) {
                bar[i] = (i == xfade) ? '|' : '=';
        }
        bar[XFADE_MAX + 1] = '\0';
        dbgio_printf("\n XFADE A %s B  CD %lu/%lu \n", bar,
            deck_a.stats.cd_reads + deck_b.stats.cd_reads, deck_a.stats.cd_errors + deck_b.stats.cd_errors);

        const deck_cd_stats_t *c = &deck_cd_stats;
        const uint32_t v = c->jobs ? (c->seek_v + c->xfer_v) / c->jobs : 0;
        static uint32_t l0, v0;
        const uint32_t lps = (vblanks > v0) ? (loops - l0) * 60 / (vblanks - v0) : 0;
        l0 = loops; v0 = vblanks;
        dbgio_printf(" CD %lu jobs seek %lu xfer %lu v  %lu KB/s \n %lu loops/s ", c->jobs,
            c->jobs ? c->seek_v / c->jobs : 0, c->jobs ? c->xfer_v / c->jobs : 0,
            v ? c->blocks * 2 * 60 / c->jobs / v : 0, lps);
        static deck_cd_stats_t c0;
        static uint32_t v0b;
        const uint32_t dv = deck_vblanks - v0b;
        if (dv >= 60) {                    /* averages over a second */
                dbgio_printf(" irq %lu+%lu us/frame  \n",
                    (c->irq_audio - c0.irq_audio) * 1000 / 224 / dv, (c->irq_cd - c0.irq_cd) * 1000 / 224 / dv);
                v0b = deck_vblanks;
                c0 = *c;
        } else {
                dbgio_puts("\n");
        }        dbgio_printf(" LIBRARY  (C loads into deck %c)\n", focus ? 'B' : 'A');
        for (uint32_t i = 0; i < h->count && i < 6; i++) {
                const trackdb_record_t *r = track_at(h, i);
                dbgio_printf(" %c %-16.16s %-19.19s\n", i == sel ? '>' : ' ', r->artist, r->title);
        }
        dbgio_puts("\n Y DECK  A PLAY  B START  START SYNC\n"
                   " <> .1%  L/R 1%  X PITCH 0  Z+<> XFADE\n");
}

int main(void)
{
        dbgio_init();
        dbgio_dev_default_init(DBGIO_DEV_VDP2_ASYNC);
        dbgio_dev_font_load();
        dbgio_puts("\x1b[2J\x1b[H");
        flush();

        cdfs_filelist_entry_t *entries = cdfs_entries_alloc(-1);
        cdfs_config_default_set();
        cdfs_filelist_init(&filelist, entries, -1);

        const bool cart_ok = check_cart();
        const trackdb_header_t *h = load_library();
        if (!cart_ok || h == NULL || h->count == 0) {
                flush();
                for (;;) { vdp2_sync(); vdp2_sync_wait(); }
        }

        /* Sound RAM: deck A rings at 0x00000/0x10000, deck B at 0x20000/0x30000.
         * Cart: 2 MB each. */
        uint8_t *cart = (uint8_t *)dram_cart_area_get();
#ifdef KRETSA_BENCH
        const cdfs_filelist_entry_t *bf = find_entry("T000.ADP");
        bench_run(bf != NULL ? bf->starting_fad : 150);
#endif
        deck_init(&deck_a, 0, 1, 0x00000, cart);
        deck_init(&deck_b, 2, 3, 0x20000, cart + DECK_CART_BYTES);
        uint32_t sel = 0;

#ifdef KRETSA_SELFTEST
        load_track(&deck_a, track_at(h, 0));
#if KRETSA_SELFTEST == 2
        load_track(&deck_b, track_at(h, 1 % h->count));
        deck_seek(&deck_b, 44100 * 60);
        xfade_set(0);
#endif
        deck_play(&deck_a);
        deck_play(&deck_b);
#else
        load_track(&deck_a, track_at(h, 0));
        if (h->count > 1) load_track(&deck_b, track_at(h, 1));
        xfade_set(XFADE_MAX / 2);
        deck_play(&deck_a);
#endif
        vblanks = 0;

        /* Streaming runs in the VBlank handler, so a slow loop here (the debug
         * text console needs ~300 ms per redraw) can't starve the decks. */
        for (;;) {
#ifdef KRETSA_SELFTEST
                selftest();
                (void)sel;
#else
                controls(h, &sel);
#endif
                loops++;
                status(h, sel);
                flush();
        }
}
static void vblank_in(void *work __unused)
{
        vblanks++;
#ifndef KRETSA_SELFTEST
        pad_sample();
#endif
        decks_service(decks, 2);
}

static void vblank_out(void *work __unused)
{
        smpc_peripheral_intback_issue();
}

void user_init(void)
{
        vdp2_tvmd_display_res_set(VDP2_TVMD_INTERLACE_NONE, VDP2_TVMD_HORZ_NORMAL_A,
            VDP2_TVMD_VERT_224);
        /* Charcoal panel grey */
        vdp2_scrn_back_color_set(VDP2_VRAM_ADDR(3, 0x01FFFE), RGB1555(1, 4, 4, 5));

        cpu_frt_init(CPU_FRT_CLOCK_DIV_128);
        cd_block_init();
        smpc_peripheral_init();
        deck_audio_init();             /* before the INTBACK handler goes in */

        vdp_sync_vblank_in_set(vblank_in, NULL);
        vdp_sync_vblank_out_set(vblank_out, NULL);

        vdp2_tvmd_display_set();
}
