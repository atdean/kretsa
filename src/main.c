/*
 * Kretsa: boot check.
 *
 * Proves the platform pieces the DJ app depends on, before any UI work:
 *   - boots from the disc image (Satiator / Mednafen)
 *   - finds the 4 MB extended RAM cart (where deck buffers will live)
 *   - reads the track library from the CD filesystem
 *   - streams part of an ADPCM track into cart RAM and times it
 */
#include <yaul.h>

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "trackdb.h"

static const char *const key_names[24] = {
        "C", "Db", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B",
        "Cm", "C#m", "Dm", "Ebm", "Em", "Fm", "F#m", "Gm", "G#m", "Am", "Bbm", "Bm"
};

/* Low work RAM: 1 MB, unused by the program image. */
#define DB_BUFFER ((uint8_t *)LWRAM(0))

static cdfs_filelist_t filelist;
static uint32_t frt_overflows;

static void frt_overflow(void) { frt_overflows++; }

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

/* Milliseconds since the last timer_start(), from the free-running timer. */
static void timer_start(void)
{
        cpu_frt_count_set(0);
        frt_overflows = 0;
}

static uint32_t timer_ms(void)
{
        const uint32_t ticks = (65536 * frt_overflows) + cpu_frt_count_get();
        return ticks / CPU_FRT_NTSC_320_128_COUNT_1MS;
}

static bool check_cart(void)
{
        dram_cart_init();
        const uint32_t id = dram_cart_id_get();

        if (id == DRAM_CART_ID_4MIB) {
                dbgio_printf("RAM cart: 4 MB at %p\n", dram_cart_area_get());
                return true;
        }
        if (id == DRAM_CART_ID_1MIB) {
                dbgio_puts("RAM cart:  1 MB found, Kretsa needs the 4 MB cart\n");
        } else {
                dbgio_puts("RAM cart:  none found, Kretsa needs the 4 MB cart\n");
        }
        return false;
}

static const trackdb_header_t *load_library(void)
{
        cdfs_filelist_root_read(&filelist);
        const cdfs_filelist_entry_t *dir = find_entry("TRACKS");
        if (dir == NULL || dir->type != CDFS_ENTRY_TYPE_DIRECTORY) {
                dbgio_puts("Library:   no TRACKS directory on the disc\n");
                return NULL;
        }
        cdfs_filelist_read(&filelist, *dir);

        const cdfs_filelist_entry_t *db = find_entry("TRACKS.DB");
        if (db == NULL) {
                dbgio_puts("Library:   TRACKS/TRACKS.DB missing\n");
                return NULL;
        }
        if (cd_block_sectors_read(db->starting_fad, DB_BUFFER, db->size) != 0) {
                dbgio_puts("Library:   read error\n");
                return NULL;
        }

        const trackdb_header_t *h = (const trackdb_header_t *)DB_BUFFER;
        if (memcmp(h->magic, TRACKDB_MAGIC, 8) != 0 || h->version != TRACKDB_VERSION ||
            h->record_size != TRACKDB_RECORD_SIZE) {
                dbgio_puts("Library:   TRACKS.DB has the wrong format\n");
                return NULL;
        }
        dbgio_printf("Library:  %u tracks\n\n", h->count);
        return h;
}

static void list_tracks(const trackdb_header_t *h)
{
        const trackdb_record_t *t = (const trackdb_record_t *)(h + 1);

        for (uint32_t i = 0; i < h->count; i++, t++) {
                /* < 655 BPM, so x100 still fits in 32 bits */
                const uint32_t bpm_x100 = (t->bpm_16_16 * 100 + 32768) >> 16;
                const uint32_t secs = t->frames / t->sample_rate;
                uint32_t hot = 0;
                for (uint32_t c = 0; c < t->cue_count; c++) {
                        hot += (t->cues[c].hotcue >= 0);
                }
                dbgio_printf(" %-16.16s %-21.21s\n", t->artist, t->title);
                dbgio_printf("   %3lu.%02lu BPM %-4s %2lu:%02lu %lu cues%s\n",
                    bpm_x100 / 100, bpm_x100 % 100,
                    (t->key < 24) ? key_names[t->key] : "?",
                    secs / 60, secs % 60, hot,
                    (t->flags & TRACK_F_HAS_COVER) ? " art" : "");
        }
}

/* Read the first 512 KB of a track's audio into cart RAM: the deck refill path. */
static void stream_test(const trackdb_header_t *h)
{
        const trackdb_record_t *t = (const trackdb_record_t *)(h + 1);
        char name[16];
        snprintf(name, sizeof(name), "%.8s.ADP", t->base);

        const cdfs_filelist_entry_t *adp = find_entry(name);
        if (adp == NULL) {
                dbgio_printf("\nStream:    %s missing\n", name);
                return;
        }
        const uint32_t bytes = 512 * 1024;
        timer_start();
        const int ret = cd_block_sectors_read(adp->starting_fad, dram_cart_area_get(), bytes);
        const uint32_t ms = timer_ms();

        if (ret != 0) {
                dbgio_printf("\nStream:    read error %i\n", ret);
                return;
        }
        /* 2048-byte blocks of 2040 frames at 44.1 kHz = 23.1 ms of audio each */
        const uint32_t audio_ms = (bytes / 2048) * 2040 * 10 / 441;
        dbgio_printf("\nStream: %s 512K -> cart %lu ms\n"
                     "        %lu ms of audio, %lux real time\n",
            name, ms, audio_ms, ms ? audio_ms / ms : 0);
}

int main(void)
{
        dbgio_init();
        dbgio_dev_default_init(DBGIO_DEV_VDP2_ASYNC);
        dbgio_dev_font_load();

        /* dbgio's font is 40 columns wide here: keep every line under that. */
        dbgio_puts("\x1b[2J\x1b[H");
        dbgio_puts(" K R E T S A             boot check\n");
        dbgio_puts(" --------------------------------------\n\n");
        flush();

        cdfs_filelist_entry_t *entries = cdfs_entries_alloc(-1);
        cdfs_config_default_set();
        cdfs_filelist_init(&filelist, entries, -1);

        const bool cart_ok = check_cart();
        flush();

        const trackdb_header_t *h = load_library();
        if (h != NULL) {
                list_tracks(h);
                flush();
                if (cart_ok && h->count > 0) {
                        stream_test(h);
                }
        }
        flush();

        while (true) {
                vdp2_sync();
                vdp2_sync_wait();
        }
}

void user_init(void)
{
        vdp2_tvmd_display_res_set(VDP2_TVMD_INTERLACE_NONE, VDP2_TVMD_HORZ_NORMAL_A,
            VDP2_TVMD_VERT_224);
        /* Charcoal panel grey */
        vdp2_scrn_back_color_set(VDP2_VRAM_ADDR(3, 0x01FFFE), RGB1555(1, 4, 4, 5));

        cpu_frt_init(CPU_FRT_CLOCK_DIV_128);
        cpu_frt_ovi_set(frt_overflow);
        cd_block_init();
        smpc_peripheral_init();

        vdp2_tvmd_display_set();
}
