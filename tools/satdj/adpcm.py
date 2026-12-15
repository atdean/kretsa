"""SDA: the 4-bit stereo ADPCM stream format the Saturn decks play.

Plain IMA ADPCM arithmetic (cheap on the SH-2: no multiplies), packed so that
every 2048-byte block is one CD-ROM Mode 1 sector and decodes on its own.
That makes hot-cue jumps, loops and seeks a matter of "read sector N".

Block layout (big-endian, 2048 bytes):
    0  s16  left predictor at block start
    2  u8   left step index
    3  u8   right step index
    4  s16  right predictor at block start
    6  u16  block number (low 16 bits, sanity check)
    8  2040 bytes: frame i = (left code << 4) | right code
=> 2040 stereo frames per block; 44.1 kHz needs ~21.6 blocks/s (44.2 KB/s).
"""
import struct
from array import array

BLOCK_BYTES = 2048
HEADER_BYTES = 8
FRAMES_PER_BLOCK = BLOCK_BYTES - HEADER_BYTES

STEP = [
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
    50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230,
    253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
    1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327,
    3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442,
    11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794,
    32767]
INDEX_ADJ = [-1, -1, -1, -1, 2, 4, 6, 8]


def encode_channel(pcm):
    """pcm: array('h') of one channel.

    Returns (codes bytearray, one 4-bit code per sample,
             states list of (pred, index) at the start of every block,
             recon array('h') of what the decoder will output)."""
    n = len(pcm)
    codes = bytearray(n)
    recon = array('h', bytes(2 * n))
    states = []
    step_tab, adj = STEP, INDEX_ADJ
    pred, idx = (pcm[0] if n else 0), 0
    # Give the first block a sensible starting step instead of the minimum.
    if n > 1:
        d = abs(pcm[1] - pcm[0])
        while idx < 88 and step_tab[idx] < d:
            idx += 1
    fpb = FRAMES_PER_BLOCK
    for i in range(n):
        if i % fpb == 0:
            states.append((pred, idx))
        step = step_tab[idx]
        diff = pcm[i] - pred
        if diff < 0:
            code = 8
            diff = -diff
        else:
            code = 0
        vp = step >> 3
        if diff >= step:
            code |= 4; diff -= step; vp += step
        step >>= 1
        if diff >= step:
            code |= 2; diff -= step; vp += step
        step >>= 1
        if diff >= step:
            code |= 1; vp += step
        if code & 8:
            pred -= vp
            if pred < -32768:
                pred = -32768
        else:
            pred += vp
            if pred > 32767:
                pred = 32767
        idx += adj[code & 7]
        if idx < 0:
            idx = 0
        elif idx > 88:
            idx = 88
        codes[i] = code
        recon[i] = pred
    return codes, states, recon


def pack(left, right, frames):
    """left/right: results of encode_channel (same length). Returns bytes."""
    lc, ls, _ = left
    rc, rs, _ = right
    nblocks = (frames + FRAMES_PER_BLOCK - 1) // FRAMES_PER_BLOCK
    out = bytearray(nblocks * BLOCK_BYTES)
    for b in range(nblocks):
        o = b * BLOCK_BYTES
        (lp, li), (rp, ri) = ls[b], rs[b]
        struct.pack_into('>hBBhH', out, o, lp, li, ri, rp, b & 0xFFFF)
        s = b * FRAMES_PER_BLOCK
        e = min(s + FRAMES_PER_BLOCK, frames)
        d = o + HEADER_BYTES
        for i in range(s, e):
            out[d] = (lc[i] << 4) | rc[i]
            d += 1
        # Frames past the end stay 0x00; the player stops at `frames`.
    return bytes(out)


def decode_block(block, block_no=None):
    """Reference decoder for one block -> (left array('h'), right array('h')).

    This is the routine the SH-2 code mirrors."""
    lp, li, ri, rp, num = struct.unpack_from('>hBBhH', block, 0)
    if block_no is not None and num != block_no & 0xFFFF:
        raise ValueError(f'block number {num} != {block_no & 0xFFFF}')
    left, right = array('h'), array('h')
    for byte in block[HEADER_BYTES:]:
        lp, li = _step(lp, li, byte >> 4)
        rp, ri = _step(rp, ri, byte & 15)
        left.append(lp)
        right.append(rp)
    return left, right


def _step(pred, idx, code):
    step = STEP[idx]
    vp = step >> 3
    if code & 4: vp += step
    if code & 2: vp += step >> 1
    if code & 1: vp += step >> 2
    pred = max(-32768, pred - vp) if code & 8 else min(32767, pred + vp)
    idx = min(88, max(0, idx + INDEX_ADJ[code & 7]))
    return pred, idx
