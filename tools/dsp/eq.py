"""The mixer's EQ and filter as a program for the SCSP's DSP.

    python tools/dsp/eq.py --check     print the simulated frequency response

The DSP runs 128 steps per sample at 44.1 kHz. Each step is one multiply-add:
    ACC = X * Y + B      X: TEMP[a] or an input   Y: a 13-bit coefficient
                         B: 0, ACC, or +-TEMP[a] (the same a as X)
TEMP is a 128-word ring that moves one place every sample, so what was written
to address a is found at a+1 one sample later: that is the filters' memory.

Per channel (deck A left, A right, B left, B right), 23 steps:

    in --> [split 250 Hz] --low-----------------------> *LOW --+
                |                                              |
                +--high--> [split 2.5 kHz] --low------> *MID --+--> [filter] --> out
                                 |                             |
                                 +--high--------------> *HI ---+

A split is two one-pole low-passes in a row, p1 = P(x) and p2 = P(p1):
    low = p2     high = x - 2 p1 + p2 = (1 - P)(1 - P) x
so a killed band falls away at 12 dB per octave, and low - high = 2 p1 - x is
close to an all-pass: with the knobs centred the bands add up to a flat response
within 0.4 dB, given a fixed lift of the top band (HI_LIFT). The other 36 steps
are for the effects: see fx.py.

The filter is a state-variable filter, whose output blends its three parts:
    d = in - low;  band' = band + f * (d - q * band);  low' = low + f * band'
In the middle of the knob they add up to exactly its input."""
import math

FS = 44100
P_LOW, P_HIGH = 0.035, 0.34       # the one-poles: about 250 Hz and 2.5 kHz
HI_LIFT = 1.75
FILTER_Q = 0.8                     # band feedback: lower = more resonance (Q = 1/q)
KNOB = 64                          # knobs run -64 .. 0 .. +64

# ------------------------------------------------------------------ coefficients
ZERO, ONE, MHALF, PL, MPL, PL2, PH, MPH = range(8)
FIXED = 8
DECK_COEF, DECK_COEFS = 8, 10      # per deck: 4 for the EQ, 6 for the filter
G_LOW, G_B2, G_MHI, G_HI, C_F, C_MF, C_MFQ, C_D, C_B, C_L = range(10)
FX_COEF, FX_COEFS = 28, 16         # then 16 per deck for its effect
EQ_COEFS = 4                       # the first four come from the three EQ knobs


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
    return f, -f, -f * FILTER_Q, cd, cb, cl - cd       # out = cd * in + cb * band + (cl - cd) * low


def eq_coefs(low, mid, hi):
    """For p2 of the low split (kept halved), p2 of the high split, its input and
    (twice) its p1. A quarter of the real gains: see build()."""
    gl, gm, gh = eq_gain(low), eq_gain(mid), eq_gain(hi) * HI_LIFT
    return gl / 2, (gm - gh) / 4, -gh / 4, gh / 4


def coef_table(knobs):
    """knobs: per deck (low, mid, hi, filter)."""
    c = [0] * 64
    for i, v in ((ONE, 1), (MHALF, -0.5), (PL, P_LOW), (MPL, -P_LOW), (PL2, P_LOW / 2), (PH, P_HIGH), (MPH, -P_HIGH)):
        c[i] = q12(v)
    for d, (lo, mid, hi, flt) in enumerate(knobs):
        for i, v in enumerate(eq_coefs(lo, mid, hi) + filter_coefs(flt)):
            c[DECK_COEF + DECK_COEFS * d + i] = q12(v)
    return c

# ------------------------------------------------------------------ assembler
def MEMS(n): return 'in', n                # a word read from delay memory
def MIXS(n): return 'in', 0x20 + n         # what the slots send


COEF, YHIGH, YLOW = 1, 2, 3                # Y: a coefficient, or the Y register's bits 23-11 or 15-4


class Program:
    """Steps in order. A result is stored during the step after its last
    multiply-add, and can be read from the step after that. Delay memory only
    takes a read or a write on odd steps; a word read on step n arrives in MEMS
    on step n+2 and can be used from n+3."""

    def __init__(self, start=0, carry=()):
        self.start, self.steps, self.carry = start, [], dict(carry)
        self.ready = {}                    # TEMP address -> first step that may read it

    def _next(self):
        f, self.carry = self.carry, {}
        self.steps.append(f)
        return f

    def mac(self, x, y, b=None, **also):
        """ACC = x * y + b. x: TEMP address, MEMS(n) or MIXS(n). y: coefficient,
        'yhigh' or 'ylow'. b: None, 'acc', '-acc', or '+' (the TEMP word that x
        is). also: other fields of this step."""
        n, f = len(self.steps), self._next()
        f['ysel'] = {'yhigh': YHIGH, 'ylow': YLOW}.get(y, COEF)
        f['coef'] = y if isinstance(y, int) else ZERO
        if isinstance(x, tuple):
            f['ira'], f['xin'] = x[1], 1
            assert b != '+' and 'ira' not in also
        else:
            assert n >= self.ready.get(x, 0), f'step {n}: TEMP {x} is ready on step {self.ready[x]}'
            f['tra'] = x
        if b is None:
            f['zero'] = 1
        elif b != '+':
            f['bsel'] = 1
            if b == '-acc':
                f['negb'] = 1
        f.update(also)
        return self

    def nop(self, **also):
        self._next().update(dict(zero=1), **also)
        return self

    def store(self, addr=None, out=None, mem=None, shift=0):
        """The last result goes to TEMP, an output and/or delay memory."""
        n = len(self.steps)                # the step that does it
        assert not self.carry
        self.carry['shift'] = shift
        if addr is not None:
            self.carry['twt'] = addr
            self.ready[addr] = n + 1
        if out is not None:
            self.carry['ewt'] = out
        if mem is not None:
            assert (self.start + n) & 1, f'step {n}: memory write on an even step'
            self.carry['mwt'], self.carry['masa'] = 1, mem
        return self

    def add(self, step, **also):
        """More fields for an earlier step."""
        f = self.steps[step]
        assert not set(also) & set(f), (step, also, f)
        f.update(also)

    def read(self, step, masa, mems, **also):
        assert (self.start + step) & 1, f'step {step}: memory read on an even step'
        self.add(step, mrt=1, masa=masa, **also)
        self.add(step + 2, iwt=mems)


def words(s):
    """One step as the DSP's four 16-bit program words."""
    twt, ewt, iwt = s.get('twt'), s.get('ewt'), s.get('iwt')
    w0 = s.get('tra', 0) << 8 | (0x80 | twt if twt is not None else 0)
    w1 = s.get('xin', 0) << 15 | s.get('ysel', COEF) << 13 | s.get('ira', 0) << 6 | (0x20 | iwt if iwt is not None else 0)
    w2 = s.get('mwt', 0) << 14 | s.get('mrt', 0) << 13 | ((0x1000 | ewt << 8) if ewt is not None else 0) \
        | s.get('adrl', 0) << 7 | s.get('shift', 0) << 4 | s.get('yrl', 0) << 3 \
        | s.get('negb', 0) << 2 | s.get('zero', 0) << 1 | s.get('bsel', 0)
    w3 = s.get('coef', ZERO) << 9 | s.get('masa', 0) << 2 | s.get('adrgb', 0) << 1 | s.get('nxadr', 0)
    return w0, w1, w2, w3


TAPS = 8                                   # per deck: plain reads of delay memory, always on
CH_TEMP = 18                               # TEMP words per channel
A1, A2, H, B1, B2, EQ, BD, LO, OUT = range(0, 18, 2)
FX_TEMP = 4 * CH_TEMP                      # then 28 words per deck


def build():
    """The EQ and filter: the first 92 steps, and what step 92 must also do."""
    p = Program()
    for deck in range(2):
        o = DECK_COEF + DECK_COEFS * deck
        # (address t now is t + 1 next time.) Left and right take turns, so
        # that results have landed when they are needed.
        chans = [(2 * deck + i, CH_TEMP * (2 * deck + i)) for i in range(2)]
        for ch, t in chans:
            p.mac(t + A1 + 1, MPL, '+').mac(MIXS(ch), PL, 'acc').store(t + A1)
        for ch, t in chans:
            p.mac(t + A2 + 1, MPL, '+').mac(t + A1, PL2, 'acc').store(t + A2)      # halved
            p.mac(MIXS(ch), MHALF, '-acc').mac(t + A1, ONE, 'acc').store(t + H, shift=1)
        for ch, t in chans:
            p.mac(t + B1 + 1, MPH, '+').mac(t + H, PH, 'acc').store(t + B1)
        for ch, t in chans:
            p.mac(t + B2 + 1, MPH, '+').mac(t + B1, PH, 'acc').store(t + B2)
        for ch, t in chans:                # a quarter of the sum, stored as a half
            p.mac(t + A2, o + G_LOW).mac(t + H, o + G_MHI, 'acc').mac(t + B1, o + G_HI, 'acc')
            p.mac(t + B1, o + G_HI, 'acc').mac(t + B2, o + G_B2, 'acc').store(t + EQ, shift=1)
        for ch, t in chans:
            p.mac(t + BD + 1, o + C_MFQ, '+').mac(t + EQ, o + C_F, 'acc').mac(t + LO + 1, o + C_MF, 'acc').store(t + BD)
        for ch, t in chans:
            p.mac(t + LO + 1, ZERO, '+').mac(t + BD, o + C_F, 'acc').store(t + LO)
        for ch, t in chans:
            p.mac(t + BD + 1, o + C_B).mac(t + LO + 1, o + C_L, 'acc').mac(t + EQ, o + C_D, 'acc')
            p.store(t + OUT, out=ch, shift=1)
    for i in range(2 * TAPS):
        p.read(1 + 4 * i, (i & 7) + 16 * (i >> 3), (i & 7) + 16 * (i >> 3))
    assert len(p.steps) == 92
    return p.steps, p.carry

# ------------------------------------------------------------------ simulator
def sat24(v):
    return max(-(1 << 23), min((1 << 23) - 1, v))


def sign(v, bits):
    v &= (1 << bits) - 1
    return v - (1 << bits) if v >> (bits - 1) else v


class Sim:
    """Bit-level model of the fields used here. Delay memory keeps 16 bits
    (really a 16-bit float, so quiet sounds are finer than this)."""

    def __init__(self, steps, coef, madrs=None):
        self.steps, self.coef, self.madrs = steps, coef, madrs or [0] * 32
        self.temp, self.dec, self.acc = [0] * 128, 0, 0
        self.ram, self.mems, self.y, self.adrs = {}, [0] * 32, 0, 0
        self.value, self.pending = 0, None
        self.efreg = [0] * 16

    def run(self, inputs):
        """inputs: 24-bit samples, up to 16. Returns the sixteen 16-bit outputs."""
        temp, dec, acc, coef, ram = self.temp, self.dec, self.acc, self.coef, self.ram
        for s in self.steps:
            g = s.get
            t = temp[(g('tra', 0) + dec) & 127]
            ira = g('ira', 0)
            inp = inputs[ira - 0x20] if ira >= 0x20 else self.mems[ira]
            ys = g('ysel', COEF)
            y = coef[g('coef', ZERO)] if ys == COEF else sign(self.y >> 11, 13) if ys == YHIGH else (self.y >> 4) & 0xFFF
            if g('yrl'):
                self.y = inp & 0xFFFFFF
            b = 0 if g('zero') else acc if g('bsel') else t
            if g('negb'):
                b = -b
            v = sat24(acc * 2 if g('shift') == 1 else acc)
            if 'twt' in s:
                temp[(s['twt'] + dec) & 127] = v
            if 'ewt' in s:
                self.efreg[s['ewt']] = v >> 8
            if 'iwt' in s:
                self.mems[s['iwt']] = self.value
            if self.pending:
                kind, a, w = self.pending
                if kind == 'r':
                    self.value = ram.get(a, 0) << 8
                else:
                    ram[a] = w
                self.pending = None
            if g('mrt') or g('mwt'):
                a = self.madrs[s['masa']] + g('nxadr', 0) + (sign(self.adrs, 12) if g('adrgb') else 0) + dec & 0xFFFF
                self.pending = ('r', a, 0) if g('mrt') else ('w', a, v >> 8)
            if g('adrl'):
                self.adrs = (inp >> 16) & 0xFFF
            acc = (((inp if g('xin') else t) * y) >> 12) + b
        self.acc = acc
        self.dec = (dec - 1) & 0xFFFF
        return self.efreg


def model(samples, knobs, low_only=False):
    """The same filters in floating point, for one channel: fast enough to run
    over music. knobs: (low, mid, hi, filter). Returns a list of floats.
    low_only: the filter's low-pass output, which the FILTER effect goes on from."""
    pl, ph = q12(P_LOW) / 4096, q12(P_HIGH) / 4096
    l2, b4, h4, _ = (4 * c for c in eq_coefs(*knobs[:3]))
    f, _, mfq, cd, cb, cl = filter_coefs(knobs[3])
    a1 = a2 = b1 = b2 = lo = bd = 0.0
    out = []
    for x in samples:
        a1 += pl * (x - a1)
        a2 += pl * (a1 - a2)
        h = 2 * a1 - x - a2
        b1 += ph * (h - b1)
        b2 += ph * (b1 - b2)
        e = l2 / 2 * a2 + h4 * h - 2 * h4 * b1 + b4 * b2
        o = cd * e + cb * bd + cl * lo
        bd += mfq * bd + f * (e - lo)
        lo += f * bd
        out.append(lo if low_only else o)
    return out

# ------------------------------------------------------------------ check, output
FREQS = [30, 50, 80, 125, 200, 250, 320, 500, 800, 1250, 2000, 2500, 3200, 5000, 8000, 12000, 16000]


def response(knobs, level=0.25):
    """dB at each frequency, from the bit-level simulator."""
    steps, carry = build()
    steps, row = steps + [dict(carry, zero=1)], []
    for hz in FREQS:
        sim = Sim(steps, coef_table([knobs, knobs]))
        n0, n = 3000, max(2205, int(FS / hz) * 4)
        n = round(round(n * hz / FS) * FS / hz)
        a = level * (1 << 23)
        re = im = 0.0
        for i in range(n0 + n):
            w = 2 * math.pi * hz * i / FS
            y = sim.run([int(a * math.sin(w))] * 16)[0] * 256
            if i >= n0:
                re += y * math.cos(w)
                im += y * math.sin(w)
        row.append(20 * math.log10(max(1e-5, 2 * math.hypot(re, im) / n / a)))
    return row


def check():
    print(f'{len(build()[0])} of 128 steps')
    print(' ' * 22 + ''.join(f'{f:>6}' for f in FREQS))
    for name, k in [('all centred', (0, 0, 0, 0)), ('LOW killed', (-64, 0, 0, 0)), ('MID killed', (0, -64, 0, 0)),
                    ('HI killed', (0, 0, -64, 0)), ('all killed', (-64, -64, -64, 0)), ('LOW +6', (64, 0, 0, 0)),
                    ('HI +6', (0, 0, 64, 0)), ('filter LP -16', (0, 0, 0, -16)), ('filter LP -40', (0, 0, 0, -40)),
                    ('filter LP -64', (0, 0, 0, -64)), ('filter HP +20', (0, 0, 0, 20)),
                    ('filter HP +44', (0, 0, 0, 44)), ('filter HP +64', (0, 0, 0, 64))]:
        print(f'{name:22}' + ''.join(f'{v:6.1f}' for v in response(k)))


if __name__ == '__main__':
    check()
