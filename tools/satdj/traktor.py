"""Parser for the analysis Traktor writes into ID3 PRIV "TRAKTOR4".

The blob is a tree of chunks: 4-byte id stored byte-reversed ("DMRT" is
TRMD), u32 LE payload size, u32 LE child count, then the payload (or the
children). Only the leaves we use are decoded.
"""
import struct
from dataclasses import dataclass, field

# Traktor cue types (same numbers as CUE_V2 TYPE in collection.nml)
CUE, FADE_IN, FADE_OUT, LOAD, GRID, LOOP = 0, 1, 2, 3, 4, 5

# MKEY index -> name. 0-11 major from C, 12-23 minor from Cm.
KEY_NAMES = ['C', 'Db', 'D', 'Eb', 'E', 'F', 'F#', 'G', 'Ab', 'A', 'Bb', 'B',
             'Cm', 'C#m', 'Dm', 'Ebm', 'Em', 'Fm', 'F#m', 'Gm', 'G#m', 'Am', 'Bbm', 'Bm']


@dataclass
class Cue:
    name: str
    type: int
    start_ms: float
    length_ms: float
    hotcue: int          # 0-7 = hotcue slot, -1 = none


@dataclass
class TraktorData:
    bpm: float = 0.0
    key_index: int = -1
    key_text: str = ''
    perceived_db: float | None = None   # PCDB, what Traktor's autogain uses
    peak_db: float | None = None
    cues: list = field(default_factory=list)

    @property
    def grid_ms(self):
        grids = [c for c in self.cues if c.type == GRID]
        return min(c.start_ms for c in grids) if grids else None


def _walk(buf, out):
    pos = 0
    while pos + 12 <= len(buf):
        tag = buf[pos:pos + 4][::-1].decode('latin-1')
        if not tag.strip('\0'):
            break
        size, nchild = struct.unpack_from('<II', buf, pos + 4)
        body = buf[pos + 12:pos + 12 + size]
        if nchild:
            _walk(body, out)
        else:
            out.setdefault(tag, body)
        pos += 12 + size


def _cues(b):
    cues = []
    n, = struct.unpack_from('<I', b, 0)
    p = 4
    for _ in range(n):
        _ver, nlen = struct.unpack_from('<II', b, p); p += 8
        name = b[p:p + nlen * 2].decode('utf-16-le', errors='replace'); p += nlen * 2
        _order, typ = struct.unpack_from('<Ii', b, p); p += 8
        start, length, _repeats, hot = struct.unpack_from('<ddii', b, p); p += 24
        cues.append(Cue(name, typ, start, length, hot))
    return cues


def parse(blob):
    """blob: PRIV payload after the 'TRAKTOR4\\0' owner string."""
    leaves = {}
    _walk(blob, leaves)
    t = TraktorData()
    f32 = lambda k: struct.unpack('<f', leaves[k])[0] if k in leaves else None
    t.bpm = f32('HBPM') or 0.0
    t.perceived_db = f32('PCDB')
    t.peak_db = f32('PKDB')
    if 'MKEY' in leaves:
        t.key_index = struct.unpack('<I', leaves['MKEY'])[0]
    if 'TKEY' in leaves:
        t.key_text = leaves['TKEY'][4:].decode('utf-16-le', errors='replace')
    if 'CUEP' in leaves:
        t.cues = _cues(leaves['CUEP'])
    return t
