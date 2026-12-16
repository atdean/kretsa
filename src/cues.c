/*
 * One file, KRETSA_CUES, with an entry for every track whose hot cues were
 * changed: all of its hot cues, which replace the disc's. Tracks are told apart
 * by title, artist and length, so the entries survive making the library again;
 * those of tracks that aren't on this disc are kept as they are.
 */
#include <yaul.h>

#include <stddef.h>
#include <string.h>

#include "cues.h"

#define FILE_NAME  "KRETSA_CUES"
#define MAGIC      0x4B435545UL            /* 'KCUE' */
#define VERSION    1
#define MAX_WORDS  2048                    /* 8 KB of the 32: 113 tracks with all eight cues */
#define HEAD_WORDS 2

/* words: MAGIC, VERSION << 16 | entries; then per entry: track, cues, and per
 * cue: hotcue << 28 | type << 24 | 0, start; plus length for loops */
static uint32_t file[MAX_WORDS];
static uint32_t words;
static bool works, dirty;
static bup_t library;

static uint32_t track_id(const trackdb_record_t *t)
{
        uint32_t h = 2166136261UL;         /* FNV-1a */
        for (uint32_t i = 0; i < sizeof(t->title) && t->title[i] != '\0'; i++) h = (h ^ (uint8_t)t->title[i]) * 16777619UL;
        h = (h ^ 1) * 16777619UL;
        for (uint32_t i = 0; i < sizeof(t->artist) && t->artist[i] != '\0'; i++) h = (h ^ (uint8_t)t->artist[i]) * 16777619UL;
        return (h ^ t->frames) * 16777619UL;
}

/* Words in the entry at `at`; 0 if it can't be right. */
static uint32_t entry_words(uint32_t at)
{
        uint32_t n = 2;

        if (at + n > words || file[at + 1] > 8) return 0;
        for (uint32_t k = 0; k < file[at + 1]; k++) {
                if (at + n >= words) return 0;
                n += ((file[at + n] >> 24) & 15) == CUE_TYPE_LOOP ? 3 : 2;
        }
        return at + n <= words ? n : 0;
}

static uint32_t find(uint32_t id)
{
        for (uint32_t at = HEAD_WORDS; at < words; at += entry_words(at)) {
                if (file[at] == id) return at;
        }
        return 0;
}

static bool valid(void)
{
        uint32_t at = HEAD_WORDS, n = 0;

        if (words < HEAD_WORDS || file[0] != MAGIC || file[1] >> 16 != VERSION) return false;
        for (; at < words; n++) {
                const uint32_t len = entry_words(at);
                if (len == 0) return false;
                at += len;
        }
        return n == (file[1] & 0xFFFF);
}

static void apply(trackdb_record_t *t, uint32_t at)
{
        uint32_t n = 0;

        /* Out with the disc's hot cues; beatgrid markers stay, off their buttons */
        for (uint32_t k = 0; k < t->cue_count; k++) {
                trackdb_cue_t q = t->cues[k];
                if (q.hotcue >= 0 && q.type != CUE_TYPE_GRID) continue;
                q.hotcue = -1;
                t->cues[n++] = q;
        }
        t->cue_count = (uint8_t)n;
        const uint32_t *p = &file[at + 2];
        for (uint32_t k = 0; k < file[at + 1]; k++) {
                trackdb_cue_t q = { .type = (p[0] >> 24) & 15, .hotcue = (int8_t)(p[0] >> 28 & 7), .start_frame = p[1] };
                if (q.type == CUE_TYPE_LOOP) q.length_frames = p[2];
                p += q.type == CUE_TYPE_LOOP ? 3 : 2;
                if (q.start_frame >= t->frames) continue;
                uint32_t to = t->cue_count;
                for (uint32_t i = 0; i < t->cue_count && q.type == CUE_TYPE_GRID; i++) {
                        if (t->cues[i].type == CUE_TYPE_GRID && t->cues[i].start_frame == q.start_frame) to = i;
                }
                if (to >= TRACKDB_MAX_CUES) continue;
                t->cues[to] = q;
                if (to == t->cue_count) t->cue_count++;
        }
}

void cues_init(trackdb_header_t *db)
{
        bup_devices_t devices;
        bup_stat_t stat;
        bup_directory_t dir;

        bup_init(&library, &devices);
        works = bup_status(BUP_DEVICE_INTERNAL, 0, &stat) == BUP_OK;
        file[0] = MAGIC;
        file[1] = VERSION << 16;
        words = HEAD_WORDS;
        if (!works || bup_dir(BUP_DEVICE_INTERNAL, FILE_NAME, 1, &dir) != 1) return;
        if (dir.data_size > sizeof(file) || bup_read(BUP_DEVICE_INTERNAL, FILE_NAME, file) != BUP_OK) {
                words = 0;
        } else {
                words = dir.data_size / 4;
        }
        if (!valid()) {
                file[0] = MAGIC;
                file[1] = VERSION << 16;
                words = HEAD_WORDS;
                return;
        }
        trackdb_record_t *t = (trackdb_record_t *)(db + 1);
        for (uint32_t i = 0; i < db->count; i++, t++) {
                const uint32_t at = find(track_id(t));
                if (at != 0) apply(t, at);
        }
}

enum cues_result cues_changed(const trackdb_record_t *t)
{
        uint32_t entry[2 + 8 * 3], n = 2;
        const uint32_t id = track_id(t), at = find(id), old = at != 0 ? entry_words(at) : 0;

        entry[0] = id;
        entry[1] = 0;
        for (uint32_t k = 0; k < t->cue_count && entry[1] < 8; k++) {
                const trackdb_cue_t *q = &t->cues[k];
                if (q->hotcue < 0 || q->hotcue > 7) continue;
                entry[n++] = (uint32_t)q->hotcue << 28 | (uint32_t)(q->type & 15) << 24;
                entry[n++] = q->start_frame;
                if (q->type == CUE_TYPE_LOOP) entry[n++] = q->length_frames;
                entry[1]++;
        }
        if (words - old + n > MAX_WORDS) return CUES_FULL;
        if (at != 0) {
                memmove(&file[at], &file[at + old], (words - at - old) * 4);
                words -= old;
        } else {
                file[1]++;
        }
        memcpy(&file[words], entry, n * 4);
        words += n;
        dirty = true;
        return works ? CUES_OK : CUES_NO_MEMORY;
}

enum cues_result cues_save(void)
{
        bup_directory_t dir;

        if (!dirty) return CUES_OK;
        dirty = false;
        if (!works) return CUES_NO_MEMORY;
        memset(&dir, 0, sizeof(dir));
        strcpy(dir.filename, FILE_NAME);
        strcpy(dir.comment, "Hot cues");
        dir.language = BUP_LANG_ENGLISH;
        dir.data_size = words * 4;
        const bup_status_t r = bup_write(BUP_DEVICE_INTERNAL, &dir, file, BUP_WRITE_MODE_OVERWRITE);
        if (r == BUP_OK && bup_verify(BUP_DEVICE_INTERNAL, FILE_NAME, file) == BUP_OK) return CUES_OK;
        return r == BUP_NOT_ENOUGH_MEMORY ? CUES_FULL : CUES_NO_MEMORY;
}
