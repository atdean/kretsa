"""Tiny indexed-colour raster for Saturn pixel art (stdlib only).

Everything is drawn into a grid of palette indices (704x480 for Kretsa), plus
interlace helpers: ridges() finds 1-line features that flicker on a CRT and
crt_filtered() softens them.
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
    def __init__(self):
        self.colors = []
        self.names = {}

    def add(self, name, hex_rgb):
        self.names[name] = len(self.colors)
        self.colors.append(saturn_rgb(hex_rgb))
        return self.names[name]

    def add_rgb(self, rgb):
        self.colors.append(rgb)
        return len(self.colors) - 1

    def __getitem__(self, name):
        return self.names[name]


class Canvas:
    def __init__(self, w, h, palette, bg=0):
        self.w, self.h, self.pal = w, h, palette
        self.px = bytearray([bg]) * (w * h)

    # ---------------------------------------------------------- primitives
    def c(self, col):
        return self.pal[col] if isinstance(col, str) else col

    def set(self, x, y, col):
        if 0 <= x < self.w and 0 <= y < self.h:
            self.px[y * self.w + x] = self.c(col)

    def get(self, x, y):
        return self.px[y * self.w + x]

    def rect(self, x, y, w, h, col):
        col = self.c(col)
        for yy in range(max(0, y), min(self.h, y + h)):
            row = yy * self.w
            for xx in range(max(0, x), min(self.w, x + w)):
                self.px[row + xx] = col

    def hline(self, x, y, w, col):
        self.rect(x, y, w, 1, col)

    def vline(self, x, y, h, col):
        self.rect(x, y, 1, h, col)

    def frame(self, x, y, w, h, col, t=2):
        """Outline; horizontal edges t lines tall (2 = present in both fields)."""
        self.rect(x, y, w, t, col); self.rect(x, y + h - t, w, t, col)
        self.vline(x, y, h, col); self.vline(x + w - 1, y, h, col)

    def bevel(self, x, y, w, h, fill, hi, lo, inset=False, t=2):
        """Raised (or inset) box: highlight top/left, shadow bottom/right.
        Horizontal edges are t lines tall so they don't flicker in 480i."""
        if inset:
            hi, lo = lo, hi
        self.rect(x, y, w, h, fill)
        self.rect(x, y, w - 1, t, hi); self.vline(x, y, h - 1, hi)
        self.rect(x + 1, y + h - t, w - 1, t, lo); self.vline(x + w - 1, y + 1, h - 1, lo)

    def line(self, x0, y0, x1, y1, col):
        dx, dy = abs(x1 - x0), -abs(y1 - y0)
        sx, sy = (1 if x0 < x1 else -1), (1 if y0 < y1 else -1)
        err = dx + dy
        while True:
            self.set(x0, y0, col)
            if x0 == x1 and y0 == y1:
                break
            e2 = 2 * err
            if e2 >= dy:
                err += dy; x0 += sx
            if e2 <= dx:
                err += dx; y0 += sy

    def ellipse_fill(self, cx, cy, rx, ry, col):
        for y in range(int(cy - ry) - 1, int(cy + ry) + 2):
            for x in range(int(cx - rx) - 1, int(cx + rx) + 2):
                u, v = (x + 0.5 - cx) / rx, (y + 0.5 - cy) / ry
                if u * u + v * v <= 1.0:
                    self.set(x, y, col)

    def blit(self, x, y, w, h, indices):
        for yy in range(h):
            for xx in range(w):
                self.set(x + xx, y + yy, indices[yy * w + xx])

    # ---------------------------------------------------------- interlace
    def lum_table(self):
        return [(0.299 * r + 0.587 * g + 0.114 * b) / 255 for r, g, b in self.pal.colors]

    def ridges(self, masks=(), thresh=0.2):
        """Find 1-line features: pixels brighter (or darker) than both the line
        above and below. On an interlaced CRT those exist in only one field and
        flicker at 30 Hz. Returns {(x, y): height} for height > thresh."""
        L = self.lum_table()
        w, px = self.w, self.px
        out = {}
        for y in range(1, self.h - 1):
            for x in range(w):
                b = L[px[y * w + x]]
                a = L[px[(y - 1) * w + x]]
                c = L[px[(y + 1) * w + x]]
                if b > a and b > c:
                    hgt = min(b - a, b - c)
                elif b < a and b < c:
                    hgt = min(a - b, c - b)
                else:
                    continue
                if hgt > thresh and not any(mx <= x < mx + mw and my <= y < my + mh
                                            for mx, my, mw, mh in masks):
                    out[(x, y)] = hgt
        return out

    def rgb(self):
        return [self.pal.colors[i] for i in self.px]

    def crt_filtered(self, masks=()):
        """'CRT mode' variant: a [1 2 1]/4 vertical flicker filter applied only
        around 1-line features, quantised to RGB555. Returns (rgb list, colours)."""
        src = self.rgb()
        out = list(src)
        w = self.w
        touch = set()
        for (x, y) in self.ridges(masks):
            touch.update(((x, y - 1), (x, y), (x, y + 1)))
        for (x, y) in touch:
            if 0 < y < self.h - 1:
                a, b, c = src[(y - 1) * w + x], src[y * w + x], src[(y + 1) * w + x]
                out[y * w + x] = tuple(to555((a[i] + 2 * b[i] + c[i]) // 4) for i in range(3))
        return out, len(set(out))

    # ---------------------------------------------------------- output
    def save_png(self, path, sx=1, sy=1, rows=None):
        """Indexed PNG; sx/sy = nearest-neighbour scale. rows = subset of lines."""
        lines = []
        for y in (range(self.h) if rows is None else rows):
            src = self.px[y * self.w:(y + 1) * self.w]
            row = bytes(b for b in src for _ in range(sx))
            lines.extend([b'\0' + row] * sy)
        pal = b''.join(bytes(c) for c in self.pal.colors)
        pal += bytes(3 * (256 - len(self.pal.colors)))
        write_png(path, self.w * sx, len(lines), 3, b''.join(lines), pal)


def to555(v):
    c5 = round(v * 31 / 255)
    return (c5 << 3) | (c5 >> 2)


def save_rgb_png(path, w, h, rgb, sx=1, sy=1):
    lines = []
    for y in range(h):
        row = b''.join(bytes(p) * sx for p in rgb[y * w:(y + 1) * w])
        lines.extend([b'\0' + row] * sy)
    write_png(path, w * sx, h * sy, 2, b''.join(lines))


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
