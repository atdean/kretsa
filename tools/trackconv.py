"""Convert a folder of MP3s into the Saturn DJ track library.

    python tools/trackconv.py source-tracks [--preview build/preview]
    python tools/trackconv.py source-tracks --art-only

Per track it writes TRACKS/Tnnn.ADP (4-bit ADPCM, sector-aligned),
Tnnn.WFM (waveform), Tnnn.CVR (64x64 cover) and Tnnn.CVP (cover for the UI),
and for all of them TRACKS/THUMBS.BIN (covers for the browser) and
TRACKS/TRACKS.DB with metadata, BPM, beatgrid anchor, key, autogain and cue
points. Beatgrid/cues come from Traktor's own analysis (ID3 PRIV TRAKTOR4)
when present.

Needs only Python 3.10+ and ffmpeg/ffprobe on PATH. Encoding is pure Python,
spread over all CPU cores (about a minute per track per core). --art-only
redraws the covers of a library already converted, in a second or two.
"""
import argparse
import json
import math
import os
import struct
import subprocess
import sys
import wave
from array import array
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from mockup.pixel import median_cut, nearest  # noqa: E402
from satdj import adpcm, dbformat, id3, traktor  # noqa: E402

RATE = 44100
COVER_SIZE = 64
# Covers as the UI shows them; UI_COVER_SIZE and UI_THUMB_* in mockup/build_ui.py
CVP_SIZE = 48
THUMB_W, THUMB_H = 24, 13
# Fallback loudness target when there is no Traktor PCDB: our RMS (dBFS) that
# maps to Traktor's 0 dB perceived level. Calibrated against the Traktor tracks.
RMS_REFERENCE_DB = -8.5


def ffmpeg_pcm(path, pan):
    cmd = ['ffmpeg', '-v', 'error', '-i', str(path), '-af', pan,
           '-ar', str(RATE), '-f', 's16le', '-']
    raw = subprocess.run(cmd, capture_output=True, check=True).stdout
    pcm = array('h')
    pcm.frombytes(raw[:len(raw) // 2 * 2])
    if sys.byteorder == 'big':
        pcm.byteswap()
    return pcm


# ---------------------------------------------------------------- workers

def job_encode(path, ch, want_recon):
    pcm = ffmpeg_pcm(path, f'pan=mono|c0=c{ch}')
    codes, states, recon = adpcm.encode_channel(pcm)
    sig = err = 0
    for a, b in zip(pcm, recon):
        sig += a * a
        d = a - b
        err += d * d
    snr = 10 * math.log10(sig / err) if err else 99.0
    # One block of reconstruction, to check the packed file decodes identically.
    fpb = adpcm.FRAMES_PER_BLOCK
    mid = (len(pcm) // fpb) // 2
    check = (mid, recon[mid * fpb:(mid + 1) * fpb])
    return codes, states, (recon if want_recon else None), snr, check


def job_analyse(path):
    pcm = ffmpeg_pcm(path, 'pan=mono|c0=0.5*c0+0.5*c1')
    a = 1 - math.exp(-2 * math.pi * 150 / RATE)   # one-pole low-pass ~150 Hz
    y = 0.0
    cols = []
    fpc = dbformat.WFM_FRAMES_PER_COLUMN
    sumsq = 0
    for s in range(0, len(pcm), fpc):
        sq = lsq = 0.0
        for x in pcm[s:s + fpc]:
            y += a * (x - y)
            sq += x * x
            lsq += y * y
        sumsq += sq
        n = min(fpc, len(pcm) - s)
        cols.append((math.sqrt(sq / n), math.sqrt(lsq / n)))
    rms_db = 10 * math.log10(sumsq / max(1, len(pcm)) / 32768 ** 2 + 1e-12)
    return len(pcm), cols, rms_db


# ---------------------------------------------------------------- metadata

def first_int(s):
    digits = ''
    for c in s or '':
        if c.isdigit():
            digits += c
        elif digits:
            break
    return int(digits) if digits else 0


def read_metadata(path, overrides):
    tag = id3.read(path)
    tk = None
    blob = tag.priv.get('TRAKTOR4')
    if blob:
        try:
            tk = traktor.parse(blob)
        except Exception as e:  # keep going without Traktor data
            print(f'  ! could not parse Traktor data: {e}')
    m = {
        'title': tag.get('TIT2'),
        'artist': tag.get('TPE1'),
        'album_artist': tag.get('TPE2'),
        'album': tag.get('TALB'),
        'label': tag.get('TPUB', 'LABEL'),
        'catalog': tag.get('CATALOGNUMBER', 'CATALOG #', 'CATALOG'),
        'genre': tag.get('TCON'),
        'year': first_int(tag.get('TDRC', 'TYER')),
        'track_no': first_int(tag.get('TRCK')),
        'track_total': first_int((tag.get('TRCK').split('/') + [''])[1]),
        'tag_bpm': tag.get('TBPM'),
        'tag_key': tag.get('TKEY'),
        'discogs': tag.get('WWW') if 'discogs' in tag.get('WWW') else '',
        'has_cover': bool(tag.apic),
    }
    ov = overrides.get(Path(path).name, {})
    m.update({k: v for k, v in ov.items() if not k.startswith('_')})
    return m, tk, tag


def audit(m, tk):
    """Return a list of problems with a track's tags (before overrides)."""
    problems = []
    for key, label in [('title', 'title'), ('artist', 'artist'), ('album', 'album'),
                       ('label', 'label/publisher'), ('catalog', 'catalogue number'),
                       ('year', 'year')]:
        if not m.get(key):
            problems.append(f'missing {label}')
    if m['track_no'] and not m['track_total']:
        problems.append('track number has no total')
    if not m['has_cover']:
        problems.append('no embedded cover art')
    if not tk:
        problems.append('no Traktor analysis (BPM from tag only, no beatgrid)')
    elif tk.key_text and 0 <= tk.key_index < 24 and tk.key_text != traktor.KEY_NAMES[tk.key_index] \
            and not tk.key_text[:-1].isdigit():
        problems.append(f'key text "{tk.key_text}" disagrees with Traktor analysed key '
                        f'{traktor.KEY_NAMES[tk.key_index]} (tag TKEY {m["tag_key"]})')
    return problems


def cover_rgb555(pic_bytes):
    cmd = ['ffmpeg', '-v', 'error', '-i', 'pipe:0', '-vf',
           f'scale={COVER_SIZE}:{COVER_SIZE}:flags=area', '-frames:v', '1',
           '-f', 'rawvideo', '-pix_fmt', 'bgr555be', 'pipe:1']
    raw = subprocess.run(cmd, input=pic_bytes, capture_output=True, check=True).stdout
    out = bytearray(raw)
    for i in range(0, len(out), 2):
        out[i] |= 0x80          # VDP1: MSB set = RGB pixel (opaque)
    return bytes(out)


def cover_indexed(pic_bytes, w, h, ncolors):
    """(palette [ncolors] big-endian RGB555, w*h indices) for the Saturn UI:
    the cover w pixels square, the middle h lines of it."""
    cmd = ['ffmpeg', '-v', 'error', '-i', 'pipe:0', '-vf', f'scale={w}:{w}:flags=area,crop={w}:{h}',
           '-frames:v', '1', '-f', 'rawvideo', '-pix_fmt', 'rgb24', 'pipe:1']
    raw = subprocess.run(cmd, input=pic_bytes, capture_output=True, check=True).stdout
    px = [tuple(raw[i:i + 3]) for i in range(0, len(raw), 3)]
    cols = median_cut(px, ncolors)
    cache = {}
    idx = bytes(cache.setdefault(p, nearest(p, cols)) if p not in cache else cache[p] for p in px)
    pal = [0x8000 | (b >> 3) << 10 | (g >> 3) << 5 | (r >> 3) for r, g, b in cols]
    pal += [0x8000] * (ncolors - len(pal))
    return struct.pack(f'>{ncolors}H', *pal) + idx


def find_picture(meta, tag, overrides):
    """The cover's image file: named in the overrides, or the front cover in the tag."""
    if meta.get('cover'):
        return (overrides.parent / meta['cover']).read_bytes()
    if tag.apic:
        return next((p for p in tag.apic if p[1] == 3), tag.apic[0])[2]
    return None


def write_covers(tdir, base, pic):
    """Tnnn.CVR and Tnnn.CVP; returns the track's 188 bytes of THUMBS.BIN:
    16 colours, then two pixels to a byte, left one high."""
    (tdir / f'{base}.CVR').write_bytes(cover_rgb555(pic))
    (tdir / f'{base}.CVP').write_bytes(cover_indexed(pic, CVP_SIZE, CVP_SIZE, 128))
    t = cover_indexed(pic, THUMB_W, THUMB_H, 16)
    px = t[32:]
    return t[:32] + bytes(px[i] << 4 | px[i + 1] for i in range(0, len(px), 2))


def write_thumbs(tdir, thumbs):
    none = bytes(32 + THUMB_W * THUMB_H // 2)
    (tdir / 'THUMBS.BIN').write_bytes(b''.join(t or none for t in thumbs))


def art_only(files, args, overrides):
    """Covers again, for a library made from these same files."""
    manifest = args.out / 'tracks.json'
    have = [t['source'] for t in json.loads(manifest.read_text('utf-8'))] if manifest.exists() else []
    if have != [f.name for f in files]:
        sys.exit(f'{args.out} was not made from these files; run without --art-only')
    thumbs = []
    for n, f in enumerate(files):
        meta, _, tag = read_metadata(f, overrides)
        pic = find_picture(meta, tag, args.overrides)
        thumbs.append(write_covers(args.out / 'TRACKS', f'T{n:03d}', pic) if pic else None)
    write_thumbs(args.out / 'TRACKS', thumbs)
    print(f'{sum(t is not None for t in thumbs)} covers redrawn')


def traktor_lead_s(path):
    """Seconds by which Traktor's timeline runs ahead of our decoded audio.

    Traktor counts silence that ffmpeg drops: the Xing/Info header frame (it is
    a valid, silent MP3 frame) and, for files whose LAME tag ffmpeg trusts, the
    encoder delay. Uncorrected, grids and cues are 26-51 ms late, by different
    amounts per file. tools/check_grids.py measures what is left."""
    with open(path, 'rb') as f:
        head = f.read(10)
        if head[:3] == b'ID3':
            f.seek(10 + ((head[6] & 127) << 21 | (head[7] & 127) << 14 | (head[8] & 127) << 7 | (head[9] & 127)))
        else:
            f.seek(0)
        frame = f.read(400)
    sync = next((i for i in range(len(frame) - 4) if frame[i] == 0xFF and frame[i + 1] & 0xE0 == 0xE0), None)
    lead = 0.0
    if sync is not None and (b'Xing' in frame[sync:sync + 200] or b'Info' in frame[sync:sync + 200]):
        mpeg1 = (frame[sync + 1] >> 3) & 3 == 3
        rate = ((44100, 48000, 32000) if mpeg1 else (22050, 24000, 16000))[min(2, (frame[sync + 2] >> 2) & 3)]
        lead += (1152 if mpeg1 else 576) / rate
    out = subprocess.run(['ffprobe', '-v', 'error', '-select_streams', 'a:0', '-show_entries',
                          'stream=start_time', '-of', 'csv=p=0', str(path)], capture_output=True, text=True)
    try:
        lead += float(out.stdout.strip().rstrip(','))
    except ValueError:
        pass
    return lead


def ms_to_frame(ms):
    return int(round(ms * RATE / 1000))


# ---------------------------------------------------------------- main

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('src', type=Path)
    ap.add_argument('--out', type=Path, default=Path('library'))
    ap.add_argument('--preview', type=Path, help='also write decoded WAVs here')
    ap.add_argument('--overrides', type=Path, default=Path('tracks/overrides.json'))
    ap.add_argument('--jobs', type=int, default=os.cpu_count())
    ap.add_argument('--art-only', action='store_true', help='only redraw the covers of an existing library')
    args = ap.parse_args()

    overrides = json.loads(args.overrides.read_text('utf-8')) if args.overrides.exists() else {}
    files = sorted(p for p in args.src.iterdir() if p.suffix.lower() == '.mp3')
    if not files:
        sys.exit(f'no .mp3 files in {args.src}')
    if len(files) > 999:
        sys.exit('more than 999 tracks')
    if args.art_only:
        return art_only(files, args, overrides)
    tdir = args.out / 'TRACKS'
    tdir.mkdir(parents=True, exist_ok=True)
    if args.preview:
        args.preview.mkdir(parents=True, exist_ok=True)

    print(f'{len(files)} tracks, {args.jobs} workers')
    with ProcessPoolExecutor(args.jobs) as pool:
        futs = []
        for f in files:
            futs.append((pool.submit(job_encode, f, 0, bool(args.preview)),
                         pool.submit(job_encode, f, 1, bool(args.preview)),
                         pool.submit(job_analyse, f)))
        tracks, report = [], []
        thumbs = []
        for n, (f, (fl, fr, fa)) in enumerate(zip(files, futs)):
            base = f'T{n:03d}'
            meta, tk, tag = read_metadata(f, overrides)
            raw_meta, _, _ = read_metadata(f, {})
            problems = audit(raw_meta, tk)

            left, right = fl.result(), fr.result()
            frames, cols, rms_db = fa.result()
            frames = min(frames, len(left[0]), len(right[0]))
            adp = adpcm.pack(left[:3], right[:3], frames)
            (tdir / f'{base}.ADP').write_bytes(adp)

            # waveform
            # Per-column RMS, normalised to the track's loudest column and
            # square-root scaled so kicks and breakdowns stand out.
            top = max((p for p, _ in cols), default=1) or 1
            q = lambda v: min(255, int(255 * math.sqrt(v / top) + 0.5))
            columns = [(q(p), q(l)) for p, l in cols]
            nb = dbformat.WFM_OVERVIEW_BINS
            overview = []
            for b in range(nb):
                chunk = columns[b * len(columns) // nb:(b + 1) * len(columns) // nb] or [(0, 0)]
                overview.append((max(c[0] for c in chunk), max(c[1] for c in chunk)))
            (tdir / f'{base}.WFM').write_bytes(dbformat.pack_wfm(overview, columns))

            flags = 0
            pic = find_picture(meta, tag, args.overrides)
            thumbs.append(write_covers(tdir, base, pic) if pic else None)
            if pic:
                flags |= dbformat.F_HAS_COVER

            # tempo, grid, key, gain, cues
            cues = []
            if tk and tk.bpm:
                bpm = tk.bpm
                lead_ms = traktor_lead_s(f) * 1000
                grid_ms = tk.grid_ms - lead_ms if tk.grid_ms is not None else None
                grid = ms_to_frame(grid_ms) if grid_ms is not None else 0
                flags |= dbformat.F_TRAKTOR_GRID if grid_ms is not None else dbformat.F_BPM_TAG_ONLY
                for c in sorted(tk.cues, key=lambda c: (c.hotcue < 0, c.start_ms)):
                    cues.append({'type': c.type, 'hotcue': c.hotcue, 'name': c.name,
                                 'start_frame': max(0, ms_to_frame(c.start_ms - lead_ms)),
                                 'length_frames': ms_to_frame(c.length_ms)})
                key_index = tk.key_index
            else:
                bpm = float(meta['tag_bpm'] or 0)
                grid, key_index = 0, -1
                flags |= dbformat.F_BPM_TAG_ONLY
            if len(cues) > dbformat.MAX_CUES:
                problems.append(f'{len(cues)} cues, only {dbformat.MAX_CUES} kept')
            if tk and tk.perceived_db is not None:
                gain = -tk.perceived_db
            else:
                gain = RMS_REFERENCE_DB - rms_db

            t = dict(meta, base=base, source=f.name, frames=frames,
                     blocks=len(adp) // adpcm.BLOCK_BYTES, sample_rate=RATE,
                     bpm=bpm, grid_frame=grid, key_index=key_index,
                     key=traktor.KEY_NAMES[key_index] if 0 <= key_index < 24 else '',
                     flags=flags, gain_db=gain, wfm_columns=len(columns), cues=cues,
                     rms_db=round(rms_db, 2), snr_db=[round(left[3], 1), round(right[3], 1)])
            tracks.append(t)
            report.append((f.name, problems))

            # check random access: decode a middle block and compare to the encoder
            mid = left[4][0]
            l, r = adpcm.decode_block(adp[mid * 2048:(mid + 1) * 2048], mid)
            n_ok = min(len(l), frames - mid * adpcm.FRAMES_PER_BLOCK)
            if l[:n_ok] != left[4][1][:n_ok] or r[:n_ok] != right[4][1][:n_ok]:
                sys.exit(f'{base}: packed block {mid} does not decode to the encoder output')

            if args.preview:
                inter = array('h', bytes(4 * frames))
                inter[0::2] = left[2][:frames]
                inter[1::2] = right[2][:frames]
                if sys.byteorder == 'big':
                    inter.byteswap()
                with wave.open(str(args.preview / f'{base}.wav'), 'wb') as w:
                    w.setnchannels(2); w.setsampwidth(2); w.setframerate(RATE)
                    w.writeframes(inter.tobytes())

            print(f'{base}  {meta["artist"]} - {meta["title"]}  {bpm:.2f} BPM  '
                  f'{t["key"] or "?"}  {len(cues)} cues  SNR {t["snr_db"]} dB  '
                  f'{len(adp) / 1e6:.1f} MB')

    (tdir / 'TRACKS.DB').write_bytes(dbformat.pack_db(tracks, RATE))
    write_thumbs(tdir, thumbs)
    manifest = [{k: v for k, v in t.items()} for t in tracks]
    (args.out / 'tracks.json').write_text(json.dumps(manifest, indent=2, ensure_ascii=False), 'utf-8')

    print('\nTag audit (source files, before overrides):')
    for name, problems in report:
        print(f'  {name}: ' + ('OK' if not problems else '; '.join(problems)))


if __name__ == '__main__':
    main()
