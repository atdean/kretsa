"""The mixer's EQ and filter as a program for the SCSP's DSP.

    python tools/dsp/eq.py OUTDIR      write dsp_eq.h (run by CMake)
    python tools/dsp/eq.py --check     print the simulated frequency response

The DSP runs 128 steps per sample at 44.1 kHz. Each step is one multiply-add:
    ACC = X * Y + B      X: TEMP[a] or an input   Y: a 13-bit coefficient
                         B: 0, ACC, or +-TEMP[a] (the same a as X)
TEMP is a 128-word ring that moves one place every sample, so what was written
to address a is found at a+1 one sample later: that is the filters' memory.

Per channel (deck A left, A right, B left, B right), 31 steps:

    in --> [split 250 Hz] --low-----------------------> *LOW --+
                |                                              |
                +--high--> [split 2.5 kHz] --low------> *MID --+--> [filter] --> out
                                 |                             |
                                 +--high--------------> *HI ---+

A split is two 1st-order all-passes in a row, y1 = A(x) and y2 = A(y1):
    low = (x + 2 y1 + y2) / 4     high = (x - 2 y1 + y2) / 4
These are 2nd-order Linkwitz-Riley bands, and low - high = y1 exactly: with the
knobs centred the bands add up to a flat response right up to 22 kHz, and a
killed band falls away at 12 dB per octave.

The filter is a state-variable filter, whose output blends its three parts:
    d = in - low;  band' = band + f * (d - q * band);  low' = low + f * band'
In the middle of the knob they add up to exactly its input."""
import math
import sys
from pathlib import Path

FS = 44100
LOW_HZ, HIGH_HZ = 250, 2500
FILTER_Q = 0.8                     # band feedback: lower = more resonance (Q = 1/q)
KNOB = 64                          # knobs run -64 .. 0 .. +64

# ------------------------------------------------------------------ coefficients
ZERO, ONE, MINUS, A_LOW, MA_LOW, A_HIGH, MA_HIGH, QUARTER, HALF, MQUARTER = range(10)
FIXED = 10
DECK_COEF = 16                     # then 16 per deck:
G_L4, G_L2, G_D4, G_S2, C_F, C_MFQ, C_D, C_B, C_L = range(9)
EQ_COEFS = 4                       # the first four come from the three EQ knobs


def allpass(hz):
    t = math.tan(math.pi * hz / FS)
    return (t - 1) / (t + 1)


def svf_f(hz):
    return 2 * math.sin(math.pi * hz / FS)


def q12(x):
    return max(-4096, min(4095, round(x * 4096)))


def eq_gain(k):
    """Knob -> gain: 0 (killed) .. 1 .. 2 (+6 dB)."""
    return ((k + KNOB) / KNOB) ** 2 if k <= 0 else 1 + k / KNOB


def svf_gain(f, cd, cb, cl, hz):
    """Magnitude of the filter at one frequency."""
    z = complex(math.cos(2 * math.pi * hz / FS), -math.sin(2 * math.pi * hz / FS))   # z^-1
    # with old states L, B:  d = 1 - L;  B' = B + f (d - q B);  L' = L + f B'
    # B = z B', L = z L'  ->  L' = f B' / (1 - z),  B' (1 - z (1 - f q)) = f (1 - z L')
    bn = f / (1 - z * (1 - f * FILTER_Q) + f * f * z / (1 - z))
    ln = f * bn / (1 - z)
    return abs(cd * (1 - z * ln) + cb * z * bn + cl * z * ln)


def filter_coefs(k):
    """Knob -> f, -f*q, and the output blend of d, band, low."""
    if k == 0:
        f, high, band, low = svf_f(1000), 1.0, FILTER_Q, 1.0
    else:
        a = abs(k) / KNOB
        fade = min(1.0, abs(k) / 10)       # first 10 steps: from dry to filtered
        if k < 0:                          # low-pass, 7 kHz down to 80 Hz
            f, high, band, low = svf_f(7000 * (80 / 7000) ** a), 1 - fade, FILTER_Q * (1 - fade), 1.0
        else:                              # high-pass, 40 Hz up to 5 kHz
            f, high, band, low = svf_f(40 * (5000 / 40) ** a), 1.0, FILTER_Q * (1 - fade), 1 - fade
    cd, cb, cl = high, band - FILTER_Q * high, low     # high = d - q * band
    if k > 0:                              # this kind of filter lifts the top as it opens up
        over = max(1.0, svf_gain(f, cd, cb, cl, 16000))
        cd, cb, cl = cd / over, cb / over, cl / over
    return f, -f * FILTER_Q, cd, cb, cl


def eq_coefs(low, mid, hi):
    """The bands share their all-passes, so the gains combine: see build().
    Halved: the sum is doubled again when it is stored."""
    gl, gm, gh = eq_gain(low) / 2, eq_gain(mid) / 2, eq_gain(hi) / 2
    return gl / 4, gl / 2, (gm - gh) / 4, (gm + gh) / 2


def coef_table(knobs):
    """knobs: per deck (low, mid, hi, filter)."""
    c = [0] * 64
    for i, v in ((ONE, 1), (MINUS, -1), (A_LOW, allpass(LOW_HZ)), (MA_LOW, -allpass(LOW_HZ)),
                 (A_HIGH, allpass(HIGH_HZ)), (MA_HIGH, -allpass(HIGH_HZ)), (QUARTER, 0.25), (HALF, 0.5),
                 (MQUARTER, -0.25)):
        c[i] = q12(v)
    for d, (lo, mid, hi, flt) in enumerate(knobs):
        for i, v in enumerate(eq_coefs(lo, mid, hi) + filter_coefs(flt)):
            c[DECK_COEF + 16 * d + i] = q12(v)
    return c

# ------------------------------------------------------------------ assembler
class Program:
    def __init__(self):
        self.steps = []
        self.pending = None                # a result to store during the next step

    def _emit(self, **f):
        if self.pending:
            kind, addr, shift = self.pending
            if kind == 'T' and f.get('reads') == addr:
                self.pending, keep = None, self.pending
                self.steps.append(dict(twt=addr, shift=keep[2]))   # it must land first
            else:
                self.pending = None
                f['twt' if kind == 'T' else 'ewt'] = addr
                f['shift'] = shift
        self.steps.append(f)

    def mac(self, x, coef, b):
        """ACC = x * coef + b. x: TEMP address or ('in', n). b: None, 'acc',
        '+' or '-' (plus or minus the same TEMP word as x)."""
        f = dict(coef=coef)
        if isinstance(x, tuple):
            f['ira'] = x[1]
            assert b in (None, 'acc')
        else:
            f['tra'] = f['reads'] = x
        if b is None:
            f['zero'] = 1
        elif b == 'acc':
            f['bsel'] = 1
        elif b == '-':
            f['negb'] = 1
        self._emit(**f)

    def store(self, addr, shift=0):
        assert not self.pending
        self.pending = ('T', addr, shift)

    def out(self, n):
        assert not self.pending
        self.pending = ('E', n, 0)

    def finish(self):
        if self.pending:
            self._emit(zero=1)
        assert len(self.steps) <= 128, len(self.steps)
        return self.steps


def words(s):
    """One step as the DSP's four 16-bit program words."""
    twt, ewt, ira = s.get('twt'), s.get('ewt'), s.get('ira')
    w0 = s.get('tra', 0) << 8 | (0x80 | twt if twt is not None else 0)
    w1 = (0x8000 | ira << 6 if ira is not None else 0) | 1 << 13          # YSEL = coefficient
    w2 = ((0x1000 | ewt << 8) if ewt is not None else 0) | s.get('shift', 0) << 4 \
        | s.get('negb', 0) << 2 | s.get('zero', 0) << 1 | s.get('bsel', 0)
    w3 = s.get('coef', ZERO) << 9
    return w0, w1, w2, w3


def build():
    p = Program()
    for ch in range(4):
        o = DECK_COEF + 16 * (ch >> 1)
        t = 20 * ch
        # written here; last sample's value is at +1
        x, y1, y2, h, z1, z2, lo, bd = (t + 2 * i for i in range(8))
        eq, d = t + 16, t + 18

        def allpass_step(src, dst, a, ma):     # dst = a * (src - dst') + src'
            # src was usually stored just now, so read it last: no waiting
            p.mac(dst + 1, ma, None)
            p.mac(src + 1, ONE, 'acc')
            p.mac(src, a, 'acc')
            p.store(dst)

        p.mac(('in', 0x20 + ch), ONE, None)
        p.store(x)
        allpass_step(x, y1, A_LOW, MA_LOW)
        allpass_step(y1, y2, A_LOW, MA_LOW)
        p.mac(x, MQUARTER, None)               # h = -high of the first split
        p.mac(y1, HALF, 'acc')
        p.mac(y2, MQUARTER, 'acc')
        p.store(h)
        allpass_step(h, z1, A_HIGH, MA_HIGH)
        allpass_step(z1, z2, A_HIGH, MA_HIGH)
        # LOW (x + 2 y1 + y2)/4 + MID (h + 2 z1 + z2)/4 - HI (h - 2 z1 + z2)/4
        p.mac(x, o + G_L4, None)
        p.mac(y1, o + G_L2, 'acc')
        p.mac(y2, o + G_L4, 'acc')
        p.mac(h, o + G_D4, 'acc')
        p.mac(z1, o + G_S2, 'acc')
        p.mac(z2, o + G_D4, 'acc')
        p.store(eq, shift=1)
        # filter
        p.mac(lo + 1, MINUS, None)
        p.mac(eq, ONE, 'acc')
        p.store(d)
        p.mac(bd + 1, o + C_MFQ, '+')
        p.mac(d, o + C_F, 'acc')
        p.store(bd)
        p.mac(lo + 1, ZERO, '+')               # low, exactly
        p.mac(bd, o + C_F, 'acc')
        p.store(lo)
        p.mac(bd + 1, o + C_B, None)
        p.mac(lo + 1, o + C_L, 'acc')
        p.mac(d, o + C_D, 'acc')
        p.out(ch)
    return p.finish()

# ------------------------------------------------------------------ simulator
def sat24(v):
    return max(-(1 << 23), min((1 << 23) - 1, v))


class Sim:
    """Bit-level model of the steps used here (no memory, FRC or Y register)."""

    def __init__(self, steps, coef):
        self.steps, self.coef = steps, coef
        self.temp, self.dec, self.acc = [0] * 128, 0, 0

    def run(self, inputs):
        """inputs: four 24-bit samples. Returns four 16-bit outputs."""
        temp, dec, acc, coef = self.temp, self.dec, self.acc, self.coef
        out = [0, 0, 0, 0]
        for s in self.steps:
            if 'tra' in s:
                t = temp[(s['tra'] + dec) & 127]
            else:
                t = temp[dec & 127]
            x = inputs[s['ira'] - 0x20] if 'ira' in s else t
            b = 0 if s.get('zero') else acc if s.get('bsel') else -t if s.get('negb') else t
            if 'twt' in s or 'ewt' in s:
                v = sat24(acc * 2 if s.get('shift') == 1 else acc)
                if 'twt' in s:
                    temp[(s['twt'] + dec) & 127] = v
                else:
                    out[s['ewt']] += v >> 8
            acc = ((x * coef[s.get('coef', ZERO)]) >> 12) + b
        self.acc = acc
        self.dec = (dec - 1) & 127
        return out


def model(samples, knobs):
    """The same filters in floating point, for one channel: fast enough to run
    over music. knobs: (low, mid, hi, filter). Returns a list of floats."""
    al, ah = (q12(allpass(f)) / 4096 for f in (LOW_HZ, HIGH_HZ))
    l4, l2, d4, s2 = (2 * c for c in eq_coefs(*knobs[:3]))
    f, mfq, cd, cb, cl = filter_coefs(knobs[3])
    xo = y1 = y2 = ho = z1 = z2 = lo = bd = 0.0
    out = []
    for x in samples:
        n1 = al * (x - y1) + xo
        n2 = al * (n1 - y2) + y1
        h = (2 * n1 - x - n2) / 4
        m1 = ah * (h - z1) + ho
        m2 = ah * (m1 - z2) + z1
        e = l4 * (x + n2) + l2 * n1 + d4 * (h + m2) + s2 * m1
        xo, y1, y2, ho, z1, z2 = x, n1, n2, h, m1, m2
        d = e - lo
        out.append(cb * bd + cl * lo + cd * d)
        bd += mfq * bd + f * d
        lo += f * bd
    return out

# ------------------------------------------------------------------ check, output
FREQS = [30, 50, 80, 125, 200, 250, 320, 500, 800, 1250, 2000, 2500, 3200, 5000, 8000, 12000, 16000]


def response(knobs, level=0.25):
    """dB at each frequency, from the bit-level simulator."""
    steps, row = build(), []
    for hz in FREQS:
        sim = Sim(steps, coef_table([knobs, knobs]))
        n0, n = 3000, max(2205, int(FS / hz) * 4)
        n = round(round(n * hz / FS) * FS / hz)
        a = level * (1 << 23)
        re = im = 0.0
        for i in range(n0 + n):
            w = 2 * math.pi * hz * i / FS
            y = sim.run([int(a * math.sin(w))] * 4)[0] * 256
            if i >= n0:
                re += y * math.cos(w)
                im += y * math.sin(w)
        row.append(20 * math.log10(max(1e-5, 2 * math.hypot(re, im) / n / a)))
    return row


def check():
    print(f'{len(build())} of 128 steps')
    print(' ' * 22 + ''.join(f'{f:>6}' for f in FREQS))
    for name, k in [('all centred', (0, 0, 0, 0)), ('LOW killed', (-64, 0, 0, 0)), ('MID killed', (0, -64, 0, 0)),
                    ('HI killed', (0, 0, -64, 0)), ('all killed', (-64, -64, -64, 0)), ('LOW +6', (64, 0, 0, 0)),
                    ('HI +6', (0, 0, 64, 0)), ('filter LP -16', (0, 0, 0, -16)), ('filter LP -40', (0, 0, 0, -40)),
                    ('filter LP -64', (0, 0, 0, -64)), ('filter HP +20', (0, 0, 0, 20)),
                    ('filter HP +44', (0, 0, 0, 44)), ('filter HP +64', (0, 0, 0, 64))]:
        print(f'{name:22}' + ''.join(f'{v:6.1f}' for v in response(k)))


def header(path):
    steps = build()
    h = ['/* Generated by tools/dsp/eq.py. Do not edit. */', '#ifndef KRETSA_DSP_EQ_H', '#define KRETSA_DSP_EQ_H',
         '#include <stdint.h>', '', f'#define DSP_STEPS {len(steps)}', f'#define DSP_KNOB {KNOB}',
         f'#define DSP_FIXED {FIXED}', f'#define DSP_DECK_COEF {DECK_COEF}      /* then 16 per deck: 4 for the EQ, 5 for the filter */',
         'static const uint16_t dsp_program[DSP_STEPS][4] = {']
    h += ['        { ' + ', '.join(f'0x{w:04X}' for w in words(s)) + ' },' for s in steps]
    h += ['};', '', '/* Fixed coefficients, 4.12 signed */', 'static const int16_t dsp_coef[DSP_FIXED] = {',
          '        ' + ', '.join(str(c) for c in coef_table([(0, 0, 0, 0)] * 2)[:FIXED]), '};', '',
          '/* EQ knob -64..+64 to gain, halved, 4.12. With l, m, h from here the EQ',
          ' * coefficients are l/4, l/2, (m-h)/4, (m+h)/2. */',
          f'static const int16_t dsp_gain[{2 * KNOB + 1}] = {{']
    g = [round(eq_gain(k) / 2 * 4096) for k in range(-KNOB, KNOB + 1)]
    h += ['        ' + ', '.join(map(str, g[i:i + 12])) + ',' for i in range(0, len(g), 12)]
    h += ['};', f'static const int16_t dsp_filter[{2 * KNOB + 1}][5] = {{  /* f, -f*q, then the blend */']
    h += ['        { ' + ', '.join(str(q12(c)) for c in filter_coefs(k)) + ' },' for k in range(-KNOB, KNOB + 1)]
    h += ['};', '', '#endif']
    Path(path).mkdir(parents=True, exist_ok=True)
    (Path(path) / 'dsp_eq.h').write_text('\n'.join(h) + '\n', 'utf-8', newline='\n')
    print(f'EQ program: {len(steps)} of 128 steps')


if __name__ == '__main__':
    check() if sys.argv[1:] == ['--check'] else header(sys.argv[1])
