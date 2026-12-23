"""On-disc file formats written by trackconv. All multi-byte values big-endian.

TRACKS.DB
    header (32 bytes)
        char[8] magic   "SDJDB\\0\\0\\0"
        u16 version     1
        u16 count
        u16 record_size 512
        u16 reserved
        u32 sample_rate 44100
        12 bytes reserved
    count x record (512 bytes), see RECORD below.

Tnnn.ADP  stream of 2048-byte SDA blocks (see adpcm.py)
Tnnn.WFM  waveform: header, overview bins, then detail columns
Tnnn.CVR  64x64 cover, VDP1 RGB555 (bit 15 set), row-major; absent if no art
Tnnn.CVP  48x48 cover for the UI: 128 colours (u16 RGB555), then an index a pixel
THUMBS.BIN  188 bytes a track: 16 colours, then the middle 24x13 of the cover
          at 4 bits a pixel; zeros if no art
"""
import struct
import unicodedata

DB_MAGIC = b'SDJDB\0\0\0'
DB_VERSION = 1
RECORD_SIZE = 512
MAX_CUES = 16

# Record flags
F_TRAKTOR_GRID = 0x01   # beatgrid anchor came from Traktor analysis
F_BPM_TAG_ONLY = 0x02   # BPM from the TBPM tag only, grid anchor unknown
F_HAS_COVER = 0x04

# Cue types (same numbers as Traktor)
CUE_TYPES = {'cue': 0, 'fade_in': 1, 'fade_out': 2, 'load': 3, 'grid': 4, 'loop': 5}

# base[8] frames blocks rate bpm16.16 grid_frame key flags gain8.8 year trk
# wfm_columns cue_count pad -> 44 bytes, then 16 cues, then strings
_RECORD_HEAD = struct.Struct('>8sIIIIiBBhHHIB3x')
_CUE = struct.Struct('>BbHII')                      # 12 bytes
_STRINGS = [('title', 48), ('artist', 48), ('album', 48), ('label', 32),
            ('catalog', 16), ('genre', 32), ('key', 8)]


def ascii_text(s):
    """Saturn font is ASCII: strip accents, drop anything else."""
    s = unicodedata.normalize('NFKD', s or '')
    s = s.replace('’', "'").replace('–', '-').replace('—', '-')
    return ''.join(c for c in s if 32 <= ord(c) < 127)


def _fixed(s, n):
    b = ascii_text(s).encode('ascii')[:n - 1]
    return b + b'\0' * (n - len(b))


def pack_record(t):
    """t: dict produced by trackconv.build_track()."""
    cues = t['cues'][:MAX_CUES]
    head = _RECORD_HEAD.pack(
        t['base'].encode('ascii').ljust(8, b'\0'),
        t['frames'], t['blocks'], t['sample_rate'],
        int(round(t['bpm'] * 65536)),          # 16.16 fixed
        t['grid_frame'],
        t['key_index'] if t['key_index'] >= 0 else 255,
        t['flags'],
        int(round(t['gain_db'] * 256)),        # 8.8 fixed dB, add to reach target
        t['year'] or 0,
        t['track_no'] or 0,
        t['wfm_columns'],
        len(cues))
    body = bytearray(head)
    for c in cues:
        body += _CUE.pack(c['type'], c['hotcue'], 0, c['start_frame'], c['length_frames'])
    body += bytes(_CUE.size * (MAX_CUES - len(cues)))
    for name, n in _STRINGS:
        body += _fixed(t.get(name, ''), n)
    assert len(body) <= RECORD_SIZE, len(body)
    return bytes(body) + bytes(RECORD_SIZE - len(body))


def pack_db(tracks, sample_rate):
    out = bytearray(struct.pack('>8sHHHHI12x', DB_MAGIC, DB_VERSION, len(tracks),
                                RECORD_SIZE, 0, sample_rate))
    for t in tracks:
        out += pack_record(t)
    return bytes(out)


WFM_MAGIC = b'SDJW'
WFM_FRAMES_PER_COLUMN = 441      # 10 ms at 44.1 kHz
WFM_OVERVIEW_BINS = 256


def pack_wfm(overview, columns):
    """overview/columns: lists of (peak, low) bytes, 0-255.

    header: char[4] magic, u16 version 1, u16 frames_per_column,
            u32 column_count, u16 overview_bins, u16 reserved  (16 bytes)
    then overview_bins x (peak, low), then column_count x (peak, low).
    level = full-band RMS of the column, low = RMS after a ~150 Hz low-pass,
    both as 255*sqrt(rms / loudest column RMS in the track). The player
    colours each column by low/level (bass-heavy vs bright)."""
    out = bytearray(struct.pack('>4sHHIHH', WFM_MAGIC, 1, WFM_FRAMES_PER_COLUMN,
                                len(columns), len(overview), 0))
    for p, l in overview:
        out += bytes((p, l))
    for p, l in columns:
        out += bytes((p, l))
    return bytes(out)
