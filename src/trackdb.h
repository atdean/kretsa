/*
 * Kretsa track library (TRACKS/TRACKS.DB), written by tools/trackconv.py.
 * Layout is defined in tools/satdj/dbformat.py; big-endian, which is the
 * SH-2's native order, so records are read in place.
 */
#ifndef KRETSA_TRACKDB_H
#define KRETSA_TRACKDB_H

#include <stddef.h>
#include <stdint.h>

#define TRACKDB_MAGIC       "SDJDB\0\0\0"
#define TRACKDB_VERSION     1
#define TRACKDB_RECORD_SIZE 512
#define TRACKDB_MAX_CUES    16

#define TRACK_F_TRAKTOR_GRID 0x01
#define TRACK_F_BPM_TAG_ONLY 0x02
#define TRACK_F_HAS_COVER    0x04

enum cue_type {
        CUE_TYPE_CUE      = 0,
        CUE_TYPE_FADE_IN  = 1,
        CUE_TYPE_FADE_OUT = 2,
        CUE_TYPE_LOAD     = 3,
        CUE_TYPE_GRID     = 4,
        CUE_TYPE_LOOP     = 5
};

typedef struct {
        char magic[8];
        uint16_t version;
        uint16_t count;
        uint16_t record_size;
        uint16_t reserved0;
        uint32_t sample_rate;
        uint8_t reserved1[12];
} trackdb_header_t;

typedef struct {
        uint8_t type;           /* enum cue_type */
        int8_t hotcue;          /* 0-7, -1 = not on a hot-cue button */
        uint16_t reserved;
        uint32_t start_frame;
        uint32_t length_frames; /* loops only */
} trackdb_cue_t;

typedef struct {
        char base[8];           /* "T000": T000.ADP / .WFM / .CVR */
        uint32_t frames;        /* stereo frames at sample_rate */
        uint32_t blocks;        /* 2048-byte ADPCM blocks in the .ADP */
        uint32_t sample_rate;
        uint32_t bpm_16_16;     /* BPM, 16.16 fixed point */
        int32_t grid_frame;     /* first beatgrid marker */
        uint8_t key;            /* 0-11 C..B major, 12-23 Cm..Bm, 255 unknown */
        uint8_t flags;          /* TRACK_F_* */
        int16_t gain_db_8_8;    /* autogain to apply, dB in 8.8 fixed point */
        uint16_t year;
        uint16_t track_no;
        uint32_t wfm_columns;
        uint8_t cue_count;
        uint8_t reserved[3];
        trackdb_cue_t cues[TRACKDB_MAX_CUES];
        char title[48];
        char artist[48];
        char album[48];
        char label[32];
        char catalog[16];
        char genre[32];
        char key_name[8];
        uint8_t padding[TRACKDB_RECORD_SIZE - 468];
} trackdb_record_t;

_Static_assert(sizeof(trackdb_header_t) == 32, "header size");
_Static_assert(sizeof(trackdb_cue_t) == 12, "cue size");
_Static_assert(offsetof(trackdb_record_t, cues) == 44, "cue offset");
_Static_assert(offsetof(trackdb_record_t, title) == 236, "string offset");
_Static_assert(sizeof(trackdb_record_t) == TRACKDB_RECORD_SIZE, "record size");

#endif
