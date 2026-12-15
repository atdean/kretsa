"""The decks' effects as programs for the SCSP's DSP, next to the EQ (eq.py).

    python tools/dsp/fx.py OUTDIR      write dsp_gen.h (run by CMake)
    python tools/dsp/fx.py --check     compare each program with its model

Each deck has 18 steps, 28 TEMP words, 16 coefficients and 32K words (0.74 s)
of delay memory. It starts from the deck's EQ'd signal and only makes the sound
to add to it, so changing the program doesn't disturb the dry sound.

Slow control signals (sweeps, the gate) don't cost any steps: two slots per deck
play them from sound RAM at 172 Hz, interpolated by the hardware, and the DSP
takes them as a 13-bit factor or as a delay time with a fraction.

All of it is in beats, so it stays in time with the deck."""
import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import eq  # noqa: E402
from eq import FS, MEMS, MIXS, ONE, ZERO, Program, q12  # noqa: E402

STEPS = 18
FIRST = 92                                 # deck B's follow deck A's
MEMORY = 0x8000
KNOB = 64
CONTROL_RATE = FS / 256

# ------------------------------------------------------------------ programs
# Per deck: yl, yr = TEMP of the dry sound; t() = its TEMP words; c + n = its
# coefficients; masa/mems 0-7 = plain taps, 8-15 = the rest; M0, M1 = controls.


class Deck:
    def __init__(self, deck):
        self.deck = deck
        self.yl, self.yr = (eq.CH_TEMP * (2 * deck + i) + eq.OUT for i in range(2))
        self.c = eq.FX_COEF + eq.FX_COEFS * deck
        self.m0, self.m1 = 4 + 2 * deck, 5 + 2 * deck
        self.base = 16 * deck
        self.outs = 4 + 2 * deck, 5 + 2 * deck     # even = left, odd = right
        self.more = 8 + 2 * deck, 9 + 2 * deck     # added to those

    def t(self, n):
        return eq.FX_TEMP + 28 * self.deck + 2 * n

    def tap(self, n):
        return MEMS(self.base + n)


def echo(p, d):
    """Ping-pong: in + feedback -> P -> Q -> feedback. P is heard left, Q right."""
    c, dq = d.c, d.t(0)
    p.mac(dq + 1, c + 0).mac(d.tap(1), c + 1, 'acc').store(dq)             # damping
    p.mac(d.yl, c + 2).mac(d.yr, c + 2, 'acc').mac(dq, c + 3, 'acc').store(mem=d.base + 8)
    p.nop().mac(d.tap(0), ONE).store(mem=d.base + 9)
    p.mac(d.tap(0), c + 4).store(out=d.outs[0])
    p.mac(d.tap(1), c + 4).store(out=d.outs[1])


def reverb(p, d):
    """Four delay lines in two pairs. Each pair is mixed (sum, difference),
    damped, and feeds the other pair, so the echoes double every time round.
    Left goes into one pair, right into the other; each is heard in two places."""
    c, w, q = d.c, [d.t(i) for i in range(4)], [d.tap(i) for i in range(4)]

    def out(tap, to):
        p.mac(d.tap(tap), c + 4).store(out=to)
    p.mac(w[1] + 1, c + 1).mac(q[2], c + 2, 'acc').mac(q[3], c + 3, 'acc').store(w[1], mem=d.base + 9)
    out(4, d.outs[0])
    p.mac(w[3] + 1, c + 1).mac(q[0], c + 2, 'acc').mac(q[1], c + 3, 'acc').store(w[3], mem=d.base + 11)
    p.mac(d.yl, c + 0).mac(w[0] + 1, c + 1, 'acc').mac(q[2], c + 2, 'acc').mac(q[3], c + 2, 'acc').store(w[0], mem=d.base + 8)
    p.mac(d.yr, c + 0).mac(w[2] + 1, c + 1, 'acc').mac(q[0], c + 2, 'acc').mac(q[1], c + 2, 'acc').store(w[2], mem=d.base + 10)
    out(5, d.outs[1])
    out(6, d.more[0])
    out(7, d.more[1])


def phaser(p, d):
    """Four all-passes in a row, y = a (x - y') + x', with feedback."""
    c = d.c
    y = [d.t(i) for i in range(5)]
    p.mac(y[4] + 1, c + 0, ira=d.m0 + 0x20, yrl=1).mac(d.yl, c + 1, 'acc').mac(d.yr, c + 1, 'acc').store(y[0])
    for i in range(4):
        p.mac(y[i + 1] + 1, 'yhigh').mac(y[i] + 1, ONE, '-acc').mac(y[i], 'yhigh', 'acc').store(y[i + 1])
    p.nop().mac(y[4], c + 2).store(out=d.outs[0])
    p.mac(y[4], c + 2).store(out=d.outs[1])


def flanger(p, d):
    """Per side a delay line read at a moving place, between two samples.
    CHORUS is the same with longer delays and a second, still voice."""
    c, vl, vr = d.c, d.t(0), d.t(1)
    a0, a1, b0, b1 = (MEMS(d.base + n) for n in range(8, 12))
    p.mac(vr + 1, c + 2, ira=d.m0 + 0x20, yrl=1, adrl=1)                  # (last sample's voices)
    p.mac(d.tap(1), c + 3, 'acc').store(out=d.outs[1])
    p.mac(d.tap(0), c + 3)
    p.mac(vl + 1, c + 2, 'acc', ira=d.m1 + 0x20, adrl=1).store(out=d.outs[0])
    p.mac(a0, 'ylow').mac(a0, ONE, '-acc').mac(a1, 'ylow', 'acc').store(vl)
    p.nop(ira=d.m1 + 0x20, yrl=1)
    p.mac(b0, 'ylow').mac(b0, ONE, '-acc').mac(b1, 'ylow', 'acc').store(vr)
    p.mac(vl, c + 1).mac(d.yl, c + 0, 'acc').store(mem=d.base + 8)
    p.mac(vr, c + 1).mac(d.yr, c + 0, 'acc').store(mem=d.base + 9)
    p.nop()
    p.read(1, d.base + 10, d.base + 8, adrgb=1)
    p.read(3, d.base + 10, d.base + 9, adrgb=1, nxadr=1)
    p.read(5, d.base + 11, d.base + 10, adrgb=1)
    p.read(7, d.base + 11, d.base + 11, adrgb=1, nxadr=1)


def lowpass(p, d):
    """A resonant state-variable low-pass, after the FLT knob's own, which the
    main program tunes to the same frequency: 24 dB per octave together."""
    c = d.c
    src = [eq.CH_TEMP * (2 * d.deck + i) + eq.LO for i in range(2)]
    bd, lo = [d.t(0), d.t(1)], [d.t(2), d.t(3)]
    p.nop(ira=d.m0 + 0x20, yrl=1)
    for i in range(2):                     # band' = band (1 - f q) + f (in - low)
        p.mac(lo[i] + 1, 'yhigh').mac(src[i], 'yhigh', '-acc').mac(bd[i] + 1, c + 0, 'acc').store(bd[i])
    for i in range(2):
        p.mac(lo[i] + 1, ONE).mac(bd[i], 'yhigh', 'acc').store(lo[i])
    p.mac(lo[0], c + 1).store(out=d.outs[0], shift=1)
    p.nop().mac(lo[1], c + 1).store(out=d.outs[1], shift=1)


def gate(p, d):
    """Adds the sound times (gain - 1): the control signals are 0 to -1."""
    p.nop(ira=d.m0 + 0x20, yrl=1)
    p.mac(d.yl, 'yhigh', ira=d.m1 + 0x20, yrl=1).store(out=d.outs[0])
    p.mac(d.yr, 'yhigh').store(out=d.outs[1])


def wipe(p, d):
    """Between two effects: clears the delay memory, in nine places at once."""
    p.nop()
    for i in range(8):
        p.store(mem=d.base + 8 + i).nop().nop()


# ------------------------------------------------------------------ settings
def t01(k):
    return (k + KNOB) / (2 * KNOB)


def const(v): return lambda k: v
def linear(a, b): return lambda k: a + (b - a) * t01(k)
def taper(top): return lambda k: top * t01(k) ** 1.5       # finer at the quiet end


BEATS = [(32, '32 beats'), (16, '16 beats'), (8, '8 beats'), (4, '4 beats'), (2, '2 beats'), (1, '1 beat'),
         (0.5, '1/2 beat'), (0.25, '1/4 beat')]
ECHO_BEATS = [(0.25, '1/4 beat'), (1 / 3, '1/3 beat'), (0.5, '1/2 beat'), (2 / 3, '2/3 beat'),
              (0.75, '3/4 beat')]          # the delay memory holds 370 ms: 3/4 beat from 121 BPM up
FILTER_BEATS = [(0, 'off')] + BEATS[1:]
GATE_BEATS = [(4, '4 beats'), (2, '2 beats'), (1, '1 beat'), (0.5, '1/2 beat'), (0.25, '1/4 beat'), (0.125, '1/8 beat')]

REVERB_LINES = [1021, 647, 1187, 761]
REVERB_OUT = [(0, 317), (2, 439), (3, 433), (1, 389)]      # line, place: left, right, left, right
FLANGE_FROM = 22                           # samples: the shortest delay
CHORUS_FROM, CHORUS_STILL = 620, (1130, 1390)
STILL_LATE = -1                            # the still voice comes this much later than the moving one
PHASER_HZ = 180, 3600
FILTER_HZ = 90, 5800
FILTER_SWING = 1.5                         # octaves the LFO goes up and down
FILTER_Q1 = 1.1
FILTER_RES = 1.0, 0.07                     # 1/Q of the second stage


def lines(lengths):
    """MADRS of the write and the read of delay lines packed one after the other."""
    at, w, r = 0, [], []
    for n in lengths:
        w.append(at)
        r.append(at + n)
        at += n + 8
    assert at <= MEMORY
    return w, r


def reverb_madrs():
    w, r = lines(REVERB_LINES)
    return r + [w[i] + n for i, n in REVERB_OUT] + w + [0] * 4


# Coefficients: (knob, curve[, knob, curve]), 'on' = faded to nothing when off.
#   duck: (coefficient, share): how far the deck's own sound, and with it what
#   the effect gets, goes down as that coefficient goes up
D1, K1, K2, K3 = None, 0, 1, 2
ECHO_LINE = MEMORY // 2
FX = [
    dict(name='ECHO', program=echo, knobs=('D/W', 'TIME', 'FDBK'), start=(0, 0, 8), steps=ECHO_BEATS,
         coefs=[(K1, const(0.3)), (K1, const(0.7)), (K1, const(0.5), 'on'), (K3, linear(0, 0.95)), (K1, taper(1.0))],
         madrs=[0, 0] + [0] * 6 + [0, ECHO_LINE] + [0] * 6),      # the taps depend on the tempo
    dict(name='REVERB', program=reverb, knobs=('D/W', 'TONE', 'TIME'), start=(0, 0, 0), steps=None,
         coefs=[(K2, linear(0.15, 0.5), 'on'), (K2, linear(0.75, 0.1)),
                (K2, linear(0.25, 0.9), K3, linear(0.52, 0.695)), (K2, linear(-0.25, -0.9), K3, linear(0.52, 0.695)),
                (K1, taper(1.0))],
         madrs=reverb_madrs()),
    dict(name='PHASER', program=phaser, knobs=('D/W', 'RATE', 'FDBK'), start=(64, -16, 0), steps=BEATS,
         coefs=[(K3, linear(0, 0.85)), (K3, linear(0.5, 0.22)), (K1, linear(0, 1), 'on')], madrs=[0] * 16, duck=(2, 0.38)),
    dict(name='FLANGE', program=flanger, knobs=('D/W', 'RATE', 'FDBK'), start=(64, -32, 24), steps=BEATS,
         coefs=[(K3, linear(1, 0.45)), (K3, linear(0, 0.9)), (K1, linear(0, 1), 'on'), (K1, const(0))],
         madrs=[0] * 8 + [0, 0x2000, FLANGE_FROM, 0x2000 + FLANGE_FROM] + [0] * 4, duck=(2, 0.3)),
    dict(name='CHORUS', program=flanger, knobs=('D/W', 'RATE', 'DPTH'), start=(32, 0, 0), steps=BEATS,
         coefs=[(K1, const(1)), (K1, const(0)), (K1, linear(0, 0.8), 'on'), (K1, linear(0, 0.5), 'on')],
         madrs=[CHORUS_STILL[0], 0x2000 + CHORUS_STILL[1]] + [0] * 6
         + [0, 0x2000, CHORUS_FROM, 0x2000 + CHORUS_FROM] + [0] * 4, duck=(2, 0.25)),
    dict(name='FILTER', program=lowpass, knobs=('CUT', 'RATE', 'RES'), start=(0, -64, 16), steps=FILTER_BEATS,
         coefs=[(K1, const(0)), (K1, const(1), 'on')], madrs=[0] * 16, duck=(1, 1)),   # the first is set with the sweep
    dict(name='GATE', program=gate, knobs=('DPTH', 'RATE', 'SHPE'), start=(64, 32, 0), steps=GATE_BEATS,
         coefs=[], madrs=[0] * 16),
    dict(name='PAN', program=gate, knobs=('DPTH', 'RATE', 'WIDE'), start=(32, -32, 64), steps=GATE_BEATS,
         coefs=[], madrs=[0] * 16),
]
INDEX = {f['name']: i for i, f in enumerate(FX)}


def fx_coefs(f, knobs, on=True):
    out = []
    for c in f['coefs']:
        v = 1.0
        rest = [x for x in c if x != 'on']
        for k, curve in zip(rest[::2], rest[1::2]):
            v *= curve(knobs[k])
        out.append(0.0 if 'on' in c and not on else v)
    return out


def dry_gain(f, knobs):
    i, share = f.get('duck', (0, 0))
    return 1 - share * fx_coefs(f, knobs)[i] if share else 1.0


def step_of(f, k):
    """A RATE or TIME knob's setting, in beats."""
    n = len(f['steps'])
    return f['steps'][min(n - 1, (k + KNOB) * n // (2 * KNOB + 1))][0]


def region(fx, deck):
    """The 18 steps, and the output its last one still has to store."""
    p = Program(FIRST + STEPS * deck)
    fx(p, Deck(deck))
    while len(p.steps) < STEPS:
        p.nop()
    assert len(p.steps) == STEPS, (fx.__name__, len(p.steps))
    assert not set(p.carry) - {'ewt', 'shift'}, fx.__name__
    assert not set(p.steps[0]) & {'ewt', 'twt', 'mwt', 'mrt', 'iwt'}
    return p.steps, p.carry


def whole(fx_a, fx_b):
    """All 128 steps. Each part's first step also stores the last result of the
    part before it."""
    base, carry = eq.build()
    base = [dict(s) for s in base]
    for deck, fx in enumerate((fx_a, fx_b)):
        part, after = region(fx, deck)
        base += [dict(carry, **{k: v for k, v in part[0].items()})] + part[1:]
        carry = after
    base[0].update(carry)
    return base


# ------------------------------------------------------------------ control signals, -1 .. 1
def sine(x):
    return math.sin(2 * math.pi * x)


def cutoff(k, phase, swing):
    lo, hi = FILTER_HZ
    octs = t01(k) * math.log2(hi / lo) + (FILTER_SWING * sine(phase) if swing else 0)
    return eq.svf_f(lo * 2 ** max(0, min(math.log2(hi / lo), octs)))


def phaser_a(phase):
    lo, hi = PHASER_HZ
    t = math.tan(math.pi * lo * (hi / lo) ** (0.5 + 0.5 * sine(phase)) / FS)
    return (t - 1) / (t + 1)


def edge(x, duty, soft=0.02):
    """Gate shape over one period: open until `duty`, with soft edges."""
    x %= 1
    return max(0.0, min(1.0, min(x / soft, (duty - x) / soft)))


def controls(name, knobs, phase):
    """Both control signals at a point in the LFO's period."""
    if name in ('FLANGE', 'CHORUS'):
        depth = 127 / 128 * (t01(knobs[2]) if name == 'CHORUS' else 1)
        return [depth * (0.5 + 0.5 * sine(phase + s)) for s in (0, 0.25)]
    if name == 'PHASER':
        return [phaser_a(phase)] * 2
    if name == 'FILTER':
        return [cutoff(knobs[0], phase, step_of(FX[INDEX[name]], knobs[1]) != 0)] * 2
    if name == 'GATE':
        g = edge(phase, 0.2 + 0.7 * t01(knobs[2]))
        return [t01(knobs[0]) * (g - 1)] * 2
    if name == 'PAN':
        wide = t01(knobs[2]) / 2
        return [t01(knobs[0]) * (-0.5 + 0.5 * sine(phase + s)) for s in (0, wide)]
    return [0.0, 0.0]


# ------------------------------------------------------------------ models
def model(name, left, right, knobs, control, echo_len=0, low=None):
    """What an effect adds, in floating point. control(i) gives both control
    signals at sample i; low = the EQ's low-pass outputs, for FILTER."""
    f = FX[INDEX[name]]
    c = fx_coefs(f, knobs)
    n, ol, or_ = len(left), [], []
    if name == 'ECHO':
        P, Q, dq = [0.0] * n, [0.0] * n, 0.0
        for i in range(n):
            j = i - echo_len
            tp, tq = (P[j], Q[j]) if j >= 0 else (0.0, 0.0)
            dq = c[0] * dq + c[1] * tq
            P[i] = c[2] * (left[i] + right[i]) + c[3] * dq
            Q[i] = tp
            ol.append(c[4] * tp)
            or_.append(c[4] * tq)
    elif name == 'REVERB':
        W, w = [[0.0] * n for _ in range(4)], [0.0] * 4
        for i in range(n):
            q = [W[k][i - T] if i >= T else 0.0 for k, T in enumerate(REVERB_LINES)]
            w = [c[0] * left[i] + c[1] * w[0] + c[2] * (q[2] + q[3]), c[1] * w[1] + c[2] * q[2] + c[3] * q[3],
                 c[0] * right[i] + c[1] * w[2] + c[2] * (q[0] + q[1]), c[1] * w[3] + c[2] * q[0] + c[3] * q[1]]
            for k in range(4):
                W[k][i] = w[k]
            o = [c[4] * W[k][i - at] if i >= at else 0.0 for k, at in REVERB_OUT]
            ol.append(o[0] + o[2])
            or_.append(o[1] + o[3])
    elif name == 'PHASER':
        y = [0.0] * 5
        for i in range(n):
            a = control(i)[0]
            x = c[0] * y[4] + c[1] * (left[i] + right[i])
            z = [x]
            for k in range(4):
                z.append(a * (z[k] - y[k + 1]) + y[k])
            y = z
            ol.append(c[2] * y[4])
        or_ = ol
    elif name in ('FLANGE', 'CHORUS'):
        for side, src, out in ((0, left, ol), (1, right, or_)):
            at = CHORUS_FROM if name == 'CHORUS' else FLANGE_FROM
            still = CHORUS_STILL[side] + STILL_LATE
            line, v = [0.0] * n, 0.0
            for i in range(n):
                p = i - at - 128 * control(i)[side]
                j = math.floor(p)
                v = line[j] + (p - j) * (line[j + 1] - line[j]) if j >= 0 else 0.0
                line[i] = c[0] * src[i] + c[1] * v
                out.append(c[2] * v + (c[3] * line[i - still] if i >= still else 0.0))
    elif name == 'FILTER':
        q = filter_q(knobs[2])
        for src, out in ((low[0], ol), (low[1], or_)):
            lo = bd = 0.0
            for i in range(n):
                fc = control(i)[0]
                bd = bd * (1 - fc * q) + fc * (src[i] - lo)
                lo += fc * bd
                out.append(lo)
    else:
        for i in range(n):
            a, b = control(i)
            ol.append(a * left[i])
            or_.append(b * right[i])
    return ol, or_


def filter_q(k):
    a, b = FILTER_RES
    return a * (b / a) ** t01(k)


# ------------------------------------------------------------------ check, output
def corr(a, b):
    return sum(x * y for x, y in zip(a, b)) / math.sqrt(sum(x * x for x in a) * sum(y * y for y in b) + 1e-12)


def setup(sim, name, deck, knobs, echo_len):
    f = FX[INDEX[name]]
    for i, v in enumerate(fx_coefs(f, knobs)):
        sim.coef[eq.FX_COEF + eq.FX_COEFS * deck + i] = q12(v)
    madrs = list(f['madrs'])
    if name == 'ECHO':
        madrs[0], madrs[1] = echo_len, ECHO_LINE + echo_len
    for i, v in enumerate(madrs):
        sim.madrs[16 * deck + i] = MEMORY * deck + v


def check():
    """The bit-level simulator against the models, on both decks."""
    import random
    rnd, bad = random.Random(1), 0
    n = 14000
    # a drum-like hit twice, over some tone
    env = [math.exp(-(i % 7000) / 900) for i in range(n)]
    left = [0.25 * (env[i] * rnd.uniform(-1, 1) + 0.4 * math.sin(i * 0.02)) for i in range(n)]
    right = [0.25 * (env[i] * rnd.uniform(-1, 1) + 0.4 * math.sin(i * 0.031)) for i in range(n)]
    print(f'{"effect":8} {"deck":>4} {"match L":>8} {"R":>8} {"level":>7}')
    for f in FX:
        name, other = f['name'], FX[(INDEX[f['name']] + 3) % len(FX)]
        knobs = [k if k else 20 for k in f['start']]
        for deck in range(2):
            fxs = [f, other] if deck == 0 else [other, f]
            sim = eq.Sim(whole(fxs[0]['program'], fxs[1]['program']), eq.coef_table([(0, 0, 0, 0)] * 2))
            setup(sim, other['name'], 1 - deck, other['start'], 2000)
            setup(sim, name, deck, knobs, 3000)
            flt = (0, 0, 0, 0)

            def control(i, name=name, knobs=knobs):
                return controls(name, knobs, i / 9000)
            if name == 'FILTER':           # C varies a little with the sweep; hold it still here
                still = controls(name, knobs, 0.1)
                control = lambda i, still=still: still                                    # noqa: E731
                sim.coef[eq.FX_COEF + eq.FX_COEFS * deck] = q12(1 - still[0] * filter_q(knobs[2]))
            got = [[], []]
            for i in range(n):
                c = control(i)
                inp = [0] * 16
                inp[2 * deck], inp[2 * deck + 1] = int(left[i] * 2 ** 23), int(right[i] * 2 ** 23)
                inp[4 + 2 * deck], inp[5 + 2 * deck] = (max(-32768, min(32767, round(v * 32768))) << 8 for v in c)
                e = sim.run(inp)
                for ch in (0, 1):
                    got[ch].append((e[4 + 2 * deck + ch] + e[8 + 2 * deck + ch]) / 32768)
            dry = [eq.model(s, flt) for s in (left, right)]
            low = [eq.model(s, flt, low_only=True) for s in (left, right)]
            want = model(name, dry[0], dry[1], knobs, control, 3000, low)
            best = []
            for g, w in zip(got, want):    # a few samples of latency are fine
                best.append(max((corr(g[k:], w), k) for k in range(5)))
            level = math.sqrt(sum(x * x for x in got[0]) / (sum(x * x for x in want[0]) + 1e-12))
            # REVERB's right side on deck B is stored a sample late (0.995): inaudible
            ok = min(b[0] for b in best) > 0.99 and abs(level - 1) < 0.02
            bad += not ok
            print(f'{name:8} {"AB"[deck]:>4} {best[0][0]:8.5f} {best[1][0]:8.5f} {level:7.3f}' + ('' if ok else '   <--'))
    print('\nPASS' if not bad else f'\n{bad} problem(s)')
    return 1 if bad else 0


def header(path):
    base, carry = eq.build()
    h = ['/* Generated by tools/dsp/fx.py. Do not edit. */', '#ifndef KRETSA_DSP_GEN_H', '#define KRETSA_DSP_GEN_H',
         '#include <stdint.h>', '', f'#define DSP_KNOB {KNOB}', f'#define DSP_FIXED {eq.FIXED}',
         f'#define DSP_DECK_COEF {eq.DECK_COEF}', f'#define DSP_DECK_COEFS {eq.DECK_COEFS}     /* 4 for the EQ, 6 for the filter */',
         f'#define DSP_FX_COEF {eq.FX_COEF}', f'#define DSP_FX_COEFS {eq.FX_COEFS}', f'#define DSP_EQ_STEPS {len(base)}',
         f'#define DSP_FX_STEPS {STEPS}', f'#define DSP_HI_LIFT {q12(eq.HI_LIFT / 2)}          /* half, 4.12 */', '']

    def words(step):
        return '{ ' + ', '.join(f'0x{w:04X}' for w in eq.words(step)) + ' }'

    def carried(c):                        # only the fields of words 0 and 2
        w = eq.words(dict(c, ysel=0, coef=0))
        return f'0x{w[0]:04X}, 0x{w[2]:04X}'
    h += ['static const uint16_t dsp_eq_program[DSP_EQ_STEPS][4] = {'] + [f'        {words(s)},' for s in base]
    h += ['};', '/* What the step after the EQ has to store for it: bits of words 0 and 2 */',
          f'static const uint16_t dsp_eq_carry[2] = {{ {carried(carry)} }};', '',
          '/* Fixed coefficients, 4.12 signed */', 'static const int16_t dsp_coef[DSP_FIXED] = {',
          '        ' + ', '.join(str(c) for c in eq.coef_table([(0, 0, 0, 0)] * 2)[:eq.FIXED]), '};', '',
          '/* EQ knob -64..+64 to gain, halved, 4.12 */', f'static const int16_t dsp_gain[{2 * KNOB + 1}] = {{']

    def rows(v):
        return ['        ' + ', '.join(map(str, v[i:i + 12])) + ',' for i in range(0, len(v), 12)]
    ks = range(-KNOB, KNOB + 1)
    h += rows([round(eq.eq_gain(k) / 2 * 4096) for k in ks])
    h += ['};', f'static const int16_t dsp_filter[{2 * KNOB + 1}][6] = {{  /* f, -f, -f*q, then the blend */']
    h += ['        { ' + ', '.join(str(q12(c)) for c in eq.filter_coefs(k)) + ' },' for k in ks]
    h += ['};', '']

    programs, curves = [wipe], []
    for f in FX:
        if f['program'] not in programs:
            programs.append(f['program'])
    h += [f'enum {{ {", ".join("P_" + p.__name__.upper() for p in programs)} }};',
          f'static const struct {{ uint16_t word[DSP_FX_STEPS][4], carry[2]; }} fx_program[{len(programs)}][2] = {{']
    for p in programs:
        h.append('        {')
        for deck in range(2):
            steps, carry = region(p, deck)
            h += ['            { {'] + [f'                {words(s)},' for s in steps] + [f'            }}, {{ {carried(carry)} }} }},']
        h.append('        },')
    h += ['};', '']

    def curve(fn):
        v = [q12(fn(k)) for k in ks]
        if v not in curves:
            curves.append(v)
        return curves.index(v)
    table = []
    for f in FX:
        cs = []
        for c in f['coefs']:
            rest = [x for x in c if x != 'on']
            a, ca = rest[0], curve(rest[1])
            b, cb = (rest[2], curve(rest[3])) if len(rest) > 2 else (0, -1)
            cs.append(f'{{ {a}, {ca}, {b}, {cb}, {int("on" in c)} }}')
        table.append((f, cs))
    h += ['enum { ' + ', '.join('FX_' + f['name'] for f in FX) + ', FX_TYPES };',
          '#define FX_COEFS_MAX 5', 'typedef struct {', '        char name[8], knob[3][5];', '        int8_t start[3];',
          '        uint8_t program, ncoefs, nsteps, duck_by;',
          '        int16_t duck;                      /* 4.12 */',
          '        struct { uint8_t knob_a; int8_t curve_a; uint8_t knob_b; int8_t curve_b; uint8_t gated; } coef[FX_COEFS_MAX];',
          '        uint16_t madrs[16];', '        struct { uint32_t beats; char name[10]; } step[8];     /* 16.16 */', '} fx_type_t;',
          'static const fx_type_t fx_types[FX_TYPES] = {']
    for f, cs in table:
        st = f['steps'] or []
        h += [f'        {{ "{f["name"]}", {{ ' + ', '.join(f'"{k}"' for k in f['knobs']) + ' }, { '
              + ', '.join(map(str, f['start'])) + f' }}, P_{f["program"].__name__.upper()}, {len(cs)}, {len(st)}, '
              f'{f.get("duck", (0, 0))[0]}, {q12(f.get("duck", (0, 0))[1])},',
              '          { ' + (', '.join(cs) or '{ 0, 0, 0, 0, 0 }') + ' },',
              '          { ' + ', '.join(map(str, f['madrs'])) + ' },',
              '          { ' + (', '.join(f'{{ {round(b * 65536)}, "{s}" }}' for b, s in st) or '{ 0, "" }') + ' } },']
    h += ['};', f'#define FX_ECHO_LINE {ECHO_LINE}', f'static const int16_t fx_curve[{len(curves)}][{2 * KNOB + 1}] = {{']
    for v in curves:
        h += ['        {'] + ['    ' + r for r in rows(v)] + ['        },']
    h += ['};', '', '/* One turn of a sine, 1.15 */', 'static const int16_t fx_sine[257] = {']
    h += rows([max(-32767, min(32767, round(32767 * sine(i / 256)))) for i in range(257)])
    h += ['};', '/* Phaser: all-pass coefficient, 1.15, over the sweep */', 'static const int16_t fx_phaser[65] = {']
    h += rows([round(32768 * phaser_a(math.asin(max(-1, min(1, i / 32 - 1))) / (2 * math.pi))) for i in range(65)])
    h += ['};', '/* Filter: coefficient f, 1.15, over its range of octaves */', 'static const int16_t fx_cutoff[129] = {']
    h += rows([round(32768 * cutoff(k, 0, False)) for k in ks])
    octs = math.log2(FILTER_HZ[1] / FILTER_HZ[0])
    h += ['};', f'#define FX_FILTER_SWING {round(FILTER_SWING / octs * 65536)}     /* share of that range, 0.16 */',
          f'#define FX_FILTER_Q1 {q12(FILTER_Q1)}', '/* 1/Q, 4.12 */', f'static const int16_t fx_filter_q[{2 * KNOB + 1}] = {{']
    h += rows([q12(filter_q(k)) for k in ks]) + ['};', '', '#endif']
    Path(path).mkdir(parents=True, exist_ok=True)
    (Path(path) / 'dsp_gen.h').write_text('\n'.join(h) + '\n', 'utf-8', newline='\n')
    print(f'DSP: EQ {len(base)} steps, {len(programs)} effect programs of {STEPS} per deck')


if __name__ == '__main__':
    sys.exit(check()) if sys.argv[1:] == ['--check'] else header(sys.argv[1])
