"""Synthetic ground-truth Style sources for the first slice: Bolero Viet Nam, Slow Rock, Rumba.
Each genre is a 4-bar template (track, pitch, tick, dur, velocity, microtiming ms) over ONE source chord, as a
Style element is recorded. perform() repeats it with seeded humanization; the template is the ground truth.
Patterns are simplified genre sketches written for testing, not transcriptions of any recording or Korg data."""
import random

PPQ = 480
KICK, RIM, SNARE, HH, MARACA, CLAVE, CONGA_LO, CONGA_HI = 36, 37, 38, 42, 70, 75, 64, 63


def _n(track, pitch, tick, dur, vel, ms=0.0):
    return {'track': track, 'pitch': pitch, 'tick': tick, 'dur': dur, 'vel': vel, 'ms': ms}


def bolero():
    """4/4, 72 BPM, source chord A minor. Laid-back backbeat (+12 ms), straight 8th maracas."""
    q, e, s = PPQ, PPQ // 2, PPQ // 4
    bar = 4 * q
    t = []
    for b in range(4):
        o = b * bar
        t += [_n('drum', KICK, o, s, 100), _n('drum', KICK, o + 2 * q + e, s, 80), _n('drum', KICK, o + 3 * q, s, 90)]
        t += [_n('drum', RIM, o + q, s, 92, 12.0), _n('drum', RIM, o + 3 * q, s, 95, 12.0)]
        if b == 3:
            t += [_n('drum', RIM, o + 3 * q + e, s, 70, 10.0), _n('drum', RIM, o + 3 * q + e + s, s, 78, 8.0)]
        for k in range(8):
            t.append(_n('drum', MARACA, o + k * e, s // 2, 70 if k % 2 else 85, 4.0 if k % 2 else 0.0))
        t += [_n('bass', 45, o, q + e, 100), _n('bass', 52, o + 2 * q, q, 88)]       # A2 (R), E3 (5)
        if b == 3:
            t.append(_n('bass', 44, o + 3 * q + e, e, 85, 6.0))                         # G#2 = R-1 approach
        else:
            t.append(_n('bass', 48, o + 3 * q + e, e, 82, 6.0))                         # C3 (3)
        arp = [57, 60, 64, 60, 69, 64, 60, 64]                                            # A3 C4 E4 ... chord tones
        for k, p in enumerate(arp):
            t.append(_n('chord', p, o + k * e, e - 10, 72 if k % 2 else 82, 5.0 if k % 2 else 0.0))
    return {'name': 'bolero', 'qbpm': 72, 'meter': '4/4', 'bar': bar, 'grid': s, 'src': (9, 'min'), 'template': t}


def slow_rock():
    """12/8, 66 dotted-quarter BPM (99 quarter BPM), source chord G major. Triplet piano/hat on every eighth."""
    e = PPQ // 2
    bar = 12 * e
    t = []
    for b in range(4):
        o = b * bar
        t += [_n('drum', KICK, o, e, 105), _n('drum', KICK, o + 6 * e, e, 95)]
        t += [_n('drum', SNARE, o + 3 * e, e, 100, 8.0), _n('drum', SNARE, o + 9 * e, e, 104, 8.0)]
        if b == 3:
            t += [_n('drum', SNARE, o + 10 * e, e, 80, 6.0), _n('drum', SNARE, o + 11 * e, e, 90, 6.0)]
        for k in range(12):
            t.append(_n('drum', HH, o + k * e, e // 2, 88 if k % 3 == 0 else 62, 0.0 if k % 3 == 0 else 3.0))
        t += [_n('bass', 43, o, 3 * e, 100), _n('bass', 50, o + 6 * e, 2 * e, 90), _n('bass', 47, o + 9 * e, 2 * e, 85)]
        for k in range(12):
            vel = 80 if k % 3 == 0 else 58
            for p in (55, 59, 62):                                                      # G3 B3 D4
                t.append(_n('chord', p, o + k * e, e - 20, vel, 0.0 if k % 3 == 0 else 3.0))
    return {'name': 'slow_rock', 'qbpm': 99, 'meter': '12/8', 'bar': bar, 'grid': e, 'src': (7, 'maj'), 'template': t}


def rumba():
    """4/4, 104 BPM, source chord D7. Son clave 3-2 over 2 bars, anticipated tumbao bass, 8th montuno."""
    q, e, s = PPQ, PPQ // 2, PPQ // 4
    bar = 4 * q
    t = []
    clave = [[0, 3 * s, 3 * q], [q, 2 * q]]                                       # 3-2 son clave
    for b in range(4):
        o = b * bar
        for c in clave[b % 2]:
            t.append(_n('drum', CLAVE, o + c, s, 96))
        t += [_n('drum', KICK, o + q + e, s, 88, -4.0), _n('drum', KICK, o + 3 * q, s, 92)]
        for k, (p, v) in enumerate([(CONGA_HI, 70), (CONGA_HI, 60), (CONGA_LO, 92), (CONGA_LO, 88),
                                    (CONGA_HI, 70), (CONGA_HI, 60), (CONGA_LO, 90), (CONGA_HI, 66)]):
            t.append(_n('drum', p, o + k * e, s, v, -3.0 if k % 2 else 0.0))
        t += [_n('bass', 45, o + q + e, q + e, 98, -5.0), _n('bass', 38, o + 3 * q, q, 95)]   # A2 (5), D2 (R)
        if b == 0:
            t.append(_n('bass', 38, o, e, 90))
        mont = [(62, 66), (66, 69), (60, 66), (66, 69), (62, 66), (60, 66), (66, 69), (62, 69)]  # D F# A C
        for k, ps in enumerate(mont):
            for p in ps:
                t.append(_n('chord', p, o + k * e, e - 15, 84 if k in (0, 3, 6) else 66, -3.0 if k % 2 else 0.0))
    return {'name': 'rumba', 'qbpm': 104, 'meter': '4/4', 'bar': bar, 'grid': s, 'src': (2, '7'), 'template': t}


GENRES = [bolero, slow_rock, rumba]


def perform(g, reps=8, seed=20261214):
    """Humanized performance: template repeated `reps` times, timing jitter N(0, 4 ms) clipped to +-10 ms,
    velocity jitter +-6, duration jitter +-5%."""
    rng = random.Random(f"{seed}-{g['name']}")
    period = 4 * g['bar']
    out = []
    for r in range(reps):
        for n in g['template']:
            m = dict(n)
            m['tick'] = n['tick'] + r * period
            m['ms'] = n['ms'] + max(-10.0, min(10.0, rng.gauss(0, 4)))
            m['vel'] = max(1, min(127, n['vel'] + rng.randint(-6, 6)))
            m['dur'] = max(1, round(n['dur'] * rng.uniform(0.95, 1.05)))
            out.append(m)
    return out
