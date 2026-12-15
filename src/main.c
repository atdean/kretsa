/*
 * Kretsa: deck A playback prototype.
 *
 * Boot checks (4 MB cart, track library), then one deck playing a track
 * from the disc: ADPCM decoded on the SH-2, played by the SCSP.
 *
 * Pad 1:  A play/pause   B back to start   X pitch reset
 *         LEFT/RIGHT pitch -/+0.1 %   L/R pitch -/+1 %
 *         UP/DOWN pick a track   C load it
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

static const char *const key_names[24] = {
        "C", "Db", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B",
        "Cm", "C#m", "Dm", "Ebm", "Em", "Fm", "F#m", "Gm", "G#m", "Am", "Bbm", "Bm"
};

/* Low work RAM: 1 MB, unused by the program image. */
#define DB_BUFFER ((uint8_t *)LWRAM(0))

static cdfs_filelist_t filelist;
static deck_t deck_a;
static volatile uint32_t vblanks;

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

static bool load_track(const trackdb_record_t *t)
{
        char name[16];
        snprintf(name, sizeof(name), "%.8s.ADP", t->base);
        const cdfs_filelist_entry_t *adp = find_entry(name);
        if (adp == NULL) {
                return false;
        }
        deck_load(&deck_a, t, adp->starting_fad);
        return true;
}

#ifdef KRETSA_SELFTEST
/* Fixed script on the VBlank clock (60 Hz). verify_playback.py knows it. */
static void selftest(void)
{
        static uint8_t step;
        const uint32_t t = vblanks;

        switch (step) {
        case 0: if (t >= 60 * 10) { deck_pitch_set(&deck_a, 600); step++; } break;
        case 1: if (t >= 60 * 20) { deck_pitch_set(&deck_a, -600); step++; } break;
        case 2: if (t >= 60 * 30) { deck_pitch_set(&deck_a, 0); deck_seek(&deck_a, 44100 * 120); step++; } break;
        case 3: if (t >= 60 * 40) { deck_pause(&deck_a); step++; } break;
        case 4: if (t >= 60 * 42) { deck_play(&deck_a); step++; } break;
        default: break;
        }
}
#else
static smpc_peripheral_digital_t pad;

static int16_t clamp_pitch(int32_t p)
{
        return (int16_t)(p > 800 ? 800 : p < -800 ? -800 : p);
}

static void controls(const trackdb_header_t *h, uint32_t *sel)
{
        smpc_peripheral_process();
        smpc_peripheral_digital_port(1, &pad);

        const int16_t p = deck_a.pitch_x100;
        if (pad.held.button.a) {
                if (deck_a.playing) deck_pause(&deck_a); else deck_play(&deck_a);
        }
        if (pad.held.button.b) deck_seek(&deck_a, 0);
        if (pad.held.button.x) deck_pitch_set(&deck_a, 0);
        if (pad.held.button.right) deck_pitch_set(&deck_a, clamp_pitch(p + 10));
        if (pad.held.button.left) deck_pitch_set(&deck_a, clamp_pitch(p - 10));
        if (pad.held.button.r) deck_pitch_set(&deck_a, clamp_pitch(p + 100));
        if (pad.held.button.l) deck_pitch_set(&deck_a, clamp_pitch(p - 100));
        if (pad.held.button.down && *sel + 1 < h->count) (*sel)++;
        if (pad.held.button.up && *sel > 0) (*sel)--;
        if (pad.held.button.c) load_track(track_at(h, *sel));
}
#endif

static void status(const trackdb_header_t *h, uint32_t sel)
{
        const trackdb_record_t *t = deck_a.track;
        const uint32_t pos = deck_position(&deck_a);
        const uint32_t tenths = pos / 4410;
        const uint32_t total = t->frames / t->sample_rate;
        const int32_t p = deck_a.pitch_x100;
        const uint32_t bpm_x100 = (uint32_t)(((uint64_t)t->bpm_16_16 * (10000 + p) / 100 + 32768) >> 16);
        const deck_stats_t *s = &deck_a.stats;

        dbgio_puts("\x1b[H");
        dbgio_puts(" K R E T S A           deck A test\n");
        dbgio_puts(" --------------------------------------\n\n");
        dbgio_printf(" A  %-34.34s\n", t->artist);
        dbgio_printf("    %-34.34s\n", t->title);
        dbgio_printf("    %3lu.%02lu BPM  %-4s                  \n\n",
            (uint32_t)((t->bpm_16_16 * 100 + 32768) >> 16) / 100,
            (uint32_t)((t->bpm_16_16 * 100 + 32768) >> 16) % 100,
            (t->key < 24) ? key_names[t->key] : "?");
        dbgio_printf(" %-5s  %02lu:%02lu.%lu / %02lu:%02lu            \n",
            deck_a.playing ? "PLAY" : "PAUSE",
            tenths / 600, (tenths / 10) % 60, tenths % 10, total / 60, total % 60);
        dbgio_printf(" PITCH  %c%lu.%02lu %%   %3lu.%02lu BPM        \n\n",
            p < 0 ? '-' : '+', (uint32_t)abs(p) / 100, (uint32_t)abs(p) % 100,
            bpm_x100 / 100, bpm_x100 % 100);
        dbgio_printf(" BUFFER %3lu.%lu s   CD READS %-6lu    \n",
            deck_buffered_x10(&deck_a) / 10, deck_buffered_x10(&deck_a) % 10, s->cd_reads);
        dbgio_printf(" UNDERRUN %-5lu   DECODE %lu.%lu ms    \n\n",
            s->underruns, s->decode_us_max / 1000, (s->decode_us_max / 100) % 10);

        dbgio_puts(" LIBRARY  (UP/DOWN, C loads)\n");
        for (uint32_t i = 0; i < h->count && i < 6; i++) {
                const trackdb_record_t *r = track_at(h, i);
                dbgio_printf(" %c %-16.16s %-19.19s\n", i == sel ? '>' : ' ', r->artist, r->title);
        }
        dbgio_puts("\n A PLAY  B START  X PITCH 0\n <> PITCH .1%   L/R PITCH 1%\n");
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

        deck_init(&deck_a, 0, 1, 0x00000, (uint8_t *)dram_cart_area_get());
        uint32_t sel = 0;
        if (load_track(track_at(h, 0))) {
                deck_play(&deck_a);
        }
        vblanks = 0;

        for (;;) {
#ifdef KRETSA_SELFTEST
                selftest();
                (void)sel;
#else
                controls(h, &sel);
#endif
                deck_stream(&deck_a);
                status(h, sel);
                flush();
        }
}

static void vblank_in(void *work __unused)
{
        vblanks++;
        deck_service(&deck_a);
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
