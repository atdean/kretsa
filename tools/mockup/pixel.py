"""Drawing surface for Saturn pixel art (stdlib only).

Art is drawn in RGB, with antialiased shapes, and snapped to the nearest colour
of a Saturn palette at the end. Interlace helpers: ridges() finds 1-line
features that flicker on a CRT and crt_filtered() softens them.
"""
import math
import struct
import zlib


def saturn_rgb(hex_rgb):
    """'#rrggbb' -> (r, g, b) rounded to the Saturn's 5 bits per channel."""
    v = int(hex_rgb.lstrip('#'), 16)
    out = []
    for shift in (16, 8, 0):
        c5 = round(((v >> shift) & 255) * 31 / 255)
        out.append((c5 << 3) | (c5 >> 2))
    return tuple(out)


class Palette:
    """Up to 256 Saturn colours. Index 0 is transparent on the panel layer."""

    def __init__(self):
        self.colors = [(0, 0, 0)]
        self.names = {'hole': 0}
        self._near = {}

    def add(self, name, rgb):
        self.names[name] = len(self.colors)
        self.colors.append(saturn_rgb(rgb) if isinstance(rgb, str) else rgb)

    def ramp(self, prefix, a, b, n):
        """n colours from a to b, both included: prefix0 .. prefix<n-1>."""
        a, b = (saturn_rgb(c) if isinstance(c, str) else c for c in (a, b))
        for i in range(n):
            self.add(f'{prefix}{i}', tuple(to555(p + (q - p) * i / (n - 1)) for p, q in zip(a, b)))

    def __getitem__(self, name):
        return self.names[name]

    def rgb(self, col):
        return self.colors[self.names[col]] if isinstance(col, str) else col

    def index(self, rgb):
        """The nearest colour's index (never 0)."""
        if rgb not in self._near:
            # green counts most, as to the eye
            self._near[rgb] = min(range(1, len(self.colors)), key=lambda i: sum(
                w * (p - q) ** 2 for w, p, q in zip((3, 6, 2), rgb, self.colors[i])))
        return self._near[rgb]


class Canvas:
    """RGB drawing surface; None = a hole, where the layers behind show.
    Colours are palette names or (r, g, b)."""

    def __init__(self, w, h, palette, bg=None):
        self.w, self.h, self.pal = w, h, palette
        self.px = [palette.rgb(bg) if bg is not None else None] * (w * h)

    def set(self, x, y, col, alpha=1.0):
        if not (0 <= x < self.w and 0 <= y < self.h):
            return
        col, i = self.pal.rgb(col), y * self.w + x
        if alpha < 1 and self.px[i] is not None:
            col = tuple(round(p + (q - p) * alpha) for p, q in zip(self.px[i], col))
        self.px[i] = col

    def rect(self, x, y, w, h, col):
        col = self.pal.rgb(col) if col is not None else None
        x0, x1 = max(0, x), min(self.w, x + w)
        for yy in range(max(0, y), min(self.h, y + h)):
            self.px[yy * self.w + x0:yy * self.w + x1] = [col] * max(0, x1 - x0)

    def frame(self, x, y, w, h, tl, br=None):
        """1-pixel outline: top and left in tl, bottom and right in br."""
        br = br or tl
        self.rect(x, y, w, 1, tl); self.rect(x, y, 1, h, tl)
        self.rect(x, y + h - 1, w, 1, br); self.rect(x + w - 1, y, 1, h, br)

    def rows(self, x, y, w, cols):
        for i, c in enumerate(cols):
            self.rect(x, y + i, w, 1, c)

    def shape(self, x, y, w, h, inside, col, alpha=1.0, ss=6):
        """Antialiased: inside(u, v) in pixels from (x, y). col may be a
        function of (u, v), for gradients."""
        n = ss * ss
        off = [(i + 0.5) / ss for i in range(ss)]
        for j in range(h):
            for i in range(w):
                hit = sum(1 for b in off for a in off if inside(i + a, j + b))
                if hit:
                    self.set(x + i, y + j, col(i + 0.5, j + 0.5) if callable(col) else col, alpha * hit / n)

    def blit(self, x, y, img):
        """img: (w, h, pixels), None = leave."""
        w, h, px = img
        for j in range(h):
            for i in range(w):
                if px[j * w + i] is not None:
                    self.set(x + i, y + j, px[j * w + i])

    def crop(self, x, y, w, h):
        return w, h, [self.px[(y + j) * self.w + x + i] for j in range(h) for i in range(w)]

    def art(self, x, y, rows, cols):
        """Pixel art: each character's colour in cols; others are left alone."""
        for j, r in enumerate(rows):
            for i, ch in enumerate(r):
                if ch in cols:
                    self.set(x + i, y + j, cols[ch])

    # ---------------------------------------------------------- output
    def indices(self):
        return bytes(0 if p is None else self.pal.index(p) for p in self.px)

    def saturn(self):
        """What the Saturn shows: every pixel in its palette colour."""
        return [self.pal.colors[i] for i in self.indices()]

    def ridges(self, thresh=0.2):
        """1-line features: pixels brighter (or darker) than both the line above
        and the one below by thresh. On an interlaced CRT those are in only one
        field and flicker at 30 Hz. Returns {(x, y): height}."""
        lum = [(0.299 * r + 0.587 * g + 0.114 * b) / 255 for r, g, b in self.saturn()]
        w, out = self.w, {}
        for y in range(1, self.h - 1):
            for x in range(w):
                a, b, c = lum[(y - 1) * w + x], lum[y * w + x], lum[(y + 1) * w + x]
                d = min(b - a, b - c) if b > a else min(a - b, c - b)
                if d > thresh:
                    out[(x, y)] = d
        return out

    def crt_filtered(self):
        """'CRT mode': a [1 2 1]/4 vertical filter, only around 1-line features."""
        src = self.saturn()
        out, w = list(src), self.w
        for (x, y0) in self.ridges():
            for y in (y0 - 1, y0, y0 + 1):
                if 0 < y < self.h - 1:
                    a, b, c = src[(y - 1) * w + x], src[y * w + x], src[(y + 1) * w + x]
                    out[y * w + x] = tuple(to555((a[i] + 2 * b[i] + c[i]) // 4) for i in range(3))
        return out


def to555(v):
    c5 = round(v * 31 / 255)
    return (c5 << 3) | (c5 >> 2)


def save_rgb_png(path, w, h, rgb, scale=1):
    lines = []
    for y in range(h):
        row = b''.join(bytes(p) * scale for p in rgb[y * w:(y + 1) * w])
        lines.extend([b'\0' + row] * scale)
    write_png(path, w * scale, h * scale, 2, b''.join(lines))

def write_png(path, w, h, ctype, raw, pal=None):
    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n')
        f.write(chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, ctype, 0, 0, 0)))
        if pal:
            f.write(chunk(b'PLTE', pal))
        f.write(chunk(b'IDAT', zlib.compress(raw, 9)))
        f.write(chunk(b'IEND', b''))


# -------------------------------------------------------------- quantising

def median_cut(pixels, n):
    """pixels: list of (r,g,b). Returns n representative colours."""
    boxes = [list(set(pixels))]
    while len(boxes) < n:
        boxes.sort(key=lambda b: max(max(p[i] for p in b) - min(p[i] for p in b) for i in range(3))
                   if len(b) > 1 else -1)
        box = boxes.pop()
        if len(box) < 2:
            boxes.append(box)
            break
        ch = max(range(3), key=lambda i: max(p[i] for p in box) - min(p[i] for p in box))
        box.sort(key=lambda p: p[ch])
        mid = len(box) // 2
        boxes += [box[:mid], box[mid:]]
    return [tuple(sum(p[i] for p in b) // len(b) for i in range(3)) for b in boxes if b]


def nearest(rgb, colors):
    return min(range(len(colors)),
               key=lambda i: sum((rgb[k] - colors[i][k]) ** 2 for k in range(3)))


def resample(src, sw, sh, dw, dh):
    """Box-filter an RGB image (list of tuples) to dw x dh."""
    out = []
    for y in range(dh):
        y0, y1 = y * sh / dh, (y + 1) * sh / dh
        for x in range(dw):
            x0, x1 = x * sw / dw, (x + 1) * sw / dw
            acc, n = [0, 0, 0], 0
            for yy in range(int(y0), max(int(y0) + 1, math.ceil(y1))):
                for xx in range(int(x0), max(int(x0) + 1, math.ceil(x1))):
                    p = src[min(sh - 1, yy) * sw + min(sw - 1, xx)]
                    acc = [acc[i] + p[i] for i in range(3)]
                    n += 1
            out.append(tuple(a // n for a in acc))
    return out
