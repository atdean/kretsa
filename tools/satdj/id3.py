"""Minimal ID3v2.3 / v2.4 reader (stdlib only).

Returns the frames we care about for the track database: text frames, TXXX
user text, APIC cover art and PRIV blobs (Traktor stores its analysis in
PRIV "TRAKTOR4").
"""
import struct

_TEXT_ENC = {0: 'latin-1', 1: 'utf-16', 2: 'utf-16-be', 3: 'utf-8'}


def _synchsafe(b):
    return (b[0] << 21) | (b[1] << 14) | (b[2] << 7) | b[3]


def _unsync(b):
    return b.replace(b'\xff\x00', b'\xff')


def _decode_text(body):
    if not body:
        return ''
    enc = _TEXT_ENC.get(body[0], 'latin-1')
    s = body[1:].decode(enc, errors='replace')
    # v2.4 allows several NUL separated values; keep the first one.
    return s.split('\0')[0].strip()


def _split_terminated(body, enc_byte):
    """Split an encoded, NUL-terminated string off the front of body."""
    if enc_byte in (1, 2):
        i = 0
        while i + 1 < len(body):
            if body[i] == 0 and body[i + 1] == 0:
                return body[:i], body[i + 2:]
            i += 2
        return body, b''
    i = body.find(b'\0')
    if i < 0:
        return body, b''
    return body[:i], body[i + 1:]


class ID3:
    def __init__(self):
        self.version = None
        self.text = {}      # frame id -> str (TIT2, TPE1, ...)
        self.txxx = {}      # description (upper case) -> str
        self.apic = []      # (mime, picture_type, bytes)
        self.priv = {}      # owner -> bytes

    def get(self, *ids):
        for i in ids:
            v = self.text.get(i) or self.txxx.get(i.upper())
            if v:
                return v
        return ''


def read(path):
    with open(path, 'rb') as f:
        head = f.read(10)
        tag = ID3()
        if len(head) < 10 or head[:3] != b'ID3':
            return tag
        ver, flags = head[3], head[5]
        size = _synchsafe(head[6:10])
        data = f.read(size)
    tag.version = ver
    if flags & 0x80 and ver < 4:
        data = _unsync(data)
    pos = 0
    if flags & 0x40:  # extended header
        if ver == 4:
            pos = _synchsafe(data[0:4])
        else:
            pos = struct.unpack('>I', data[0:4])[0] + 4
    while pos + 10 <= len(data):
        fid = data[pos:pos + 4]
        if not fid.strip(b'\0') or not fid.isalnum():
            break
        raw = data[pos + 4:pos + 8]
        fsz = _synchsafe(raw) if ver == 4 else struct.unpack('>I', raw)[0]
        fflags = data[pos + 9]
        body = data[pos + 10:pos + 10 + fsz]
        pos += 10 + fsz
        if ver == 4 and fflags & 0x02:
            body = _unsync(body)
        if ver == 4 and fflags & 0x01:  # data length indicator
            body = body[4:]
        fid = fid.decode('latin-1')
        try:
            _frame(tag, fid, body)
        except Exception:
            pass  # a broken frame must never stop a conversion
    return tag


def _frame(tag, fid, body):
    if fid == 'TXXX':
        enc = body[0]
        desc, val = _split_terminated(body[1:], enc)
        e = _TEXT_ENC.get(enc, 'latin-1')
        key = desc.decode(e, errors='replace').strip().upper()
        tag.txxx[key] = val.decode(e, errors='replace').split('\0')[0].strip()
    elif fid[0] == 'T':
        tag.text[fid] = _decode_text(body)
    elif fid == 'APIC':
        enc = body[0]
        mime, rest = body[1:].split(b'\0', 1)
        ptype = rest[0]
        _desc, pic = _split_terminated(rest[1:], enc)
        tag.apic.append((mime.decode('latin-1'), ptype, pic))
    elif fid == 'PRIV':
        owner, blob = body.split(b'\0', 1)
        tag.priv[owner.decode('latin-1')] = blob
