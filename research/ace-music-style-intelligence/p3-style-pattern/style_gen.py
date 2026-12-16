"""AI Style Generator, provider #0: a seeded, rule-based genre grammar that writes a whole Style.

For a genre and a seed it builds Intro1, Var1-Var4 (density rising), Fill1-Fill4, Break and End1. Pitched notes are
stored with a chord role (P3 normalization, see p3.py) on the reference chord C major 7, so p3.render() re-voices
them for any chord. Drum and groove knowledge follows the three P3 genre sketches in genres.py; the grammar adds
layers per density level and seeded alternatives (kick figure, bass figure, voicing, ghost notes, fills, tempo).

Not a trained model, no network, no randomness outside random.Random(f"{seed}-{genre}"). Research prototype only.
Times: PPQ 480, one grid step = a 16th (120 ticks); a 12/8 bar has 24 steps (an eighth is 2 steps).
"""
import random

PPQ = 480
STEP = 120
REF = (0, 'maj7')                       # reference chord C major 7

KICK, RIM, SNARE, HH, OHH, CRASH, RIDE = 36, 37, 38, 42, 46, 49, 51
TOM_HI, TOM_MH, TOM_ML, TOM_LO = 50, 48, 47, 45
MARACA, SHAKER, CLAVE, CONGA_HI, CONGA_LO, BONGO_HI, BONGO_LO, COWBELL = 70, 82, 75, 63, 64, 60, 61, 56

# element index (canonical order), name, bars, loop
LAYOUT = [(0, 'Intro1', 2, 0), (3, 'Var1', 2, 1), (4, 'Var2', 2, 1), (5, 'Var3', 2, 1), (6, 'Var4', 2, 1),
          (7, 'Fill1', 1, 0), (8, 'Fill2', 1, 0), (9, 'Fill3', 1, 0), (10, 'Fill4', 1, 0), (11, 'Break', 1, 0),
          (12, 'End1', 2, 0)]

# chord roles on the reference chord C: pitch -> role
BASS_REF = {'R': 36, '3': 40, '5': 43, '7': 47, 'R8': 48, 'R-1': 35, 'R+2': 38, '5lo': 31}
GENRE = {
    'bolero': {'meter': (4, 4), 'steps': 16, 'beat': 4, 'tempo': (68, 78)},
    'slow_rock': {'meter': (12, 8), 'steps': 24, 'beat': 6, 'tempo': (92, 104)},
    'rumba': {'meter': (4, 4), 'steps': 16, 'beat': 4, 'tempo': (98, 110)},
}


def D(pitch, step, vel, ms=0.0, dur=1):
    return {'track': 'drum', 'pitch': pitch, 'step': step, 'dur': dur, 'vel': vel, 'ms': ms, 'role': None}


def B(role, step, dur, vel, ms=0.0):
    ref = BASS_REF[role]
    r = {'R8': 'R', '5lo': '5'}.get(role, role)
    return {'track': 'bass', 'pitch': ref, 'step': step, 'dur': dur, 'vel': vel, 'ms': ms, 'role': r}


def C(pitch, role, step, dur, vel, ms=0.0):
    return {'track': 'chord', 'pitch': pitch, 'step': step, 'dur': dur, 'vel': vel, 'ms': ms, 'role': role}


# ------------------------------------------------------------------ seeded choices (one set per Style)

def choices(genre, seed):
    rng = random.Random(f"{seed}-{genre}")
    g = GENRE[genre]
    ch = {'qbpm': rng.randint(*g['tempo']), 'kick': rng.randrange(3), 'voicing': rng.randrange(3),
          'bass2': rng.randrange(2), 'bass3': rng.randrange(2), 'approach': rng.random() < 0.6,
          'fills': [rng.randrange(2), rng.randrange(2), rng.randrange(2), rng.randrange(2)], 'end_fill': rng.randrange(2)}
    ghost_pool = {'bolero': [3, 7, 11, 14, 15], 'slow_rock': [4, 10, 16, 22, 14], 'rumba': [1, 5, 9, 13, 11]}[genre]
    extra_pool = {'bolero': [2, 6, 10, 14, 3, 11], 'slow_rock': [2, 8, 14, 20, 22, 10], 'rumba': [2, 3, 10, 14, 7, 15]}[genre]
    ch['ghost'] = sorted(rng.sample(ghost_pool, 2))
    ch['extra'] = sorted(rng.sample(extra_pool, 3))
    ch['jit'] = rng.getrandbits(32)
    return ch


# ------------------------------------------------------------------ one bar of a Var at density level L (1..4)

def bolero_bar(L, ch, b):
    kick = [[0, 10, 12], [0, 12], [0, 6, 10, 12]][ch['kick']]
    n = [D(KICK, s, 100 if s == 0 else 84) for s in kick]
    n += [D(RIM, 4, 92, 12.0), D(RIM, 12, 95, 12.0)]
    tk = range(0, 16, 4) if L == 1 else range(0, 16, 2)
    n += [D(MARACA, s, 85 if s % 4 == 0 else 72 if s % 2 == 0 else 56, 0.0 if s % 4 == 0 else 4.0) for s in tk]
    if L >= 3:
        n += [D(RIM, s, 58, 8.0) for s in ch['ghost'] if s not in (4, 12)]
    if L >= 4:
        n += [D(BONGO_HI if k % 2 == 0 else BONGO_LO, s, 66, 3.0) for k, s in enumerate(ch['extra'])]
    bass = {1: [B('R', 0, 7, 100), B('5', 8, 7, 88)],
            2: [[B('R', 0, 6, 100), B('5', 8, 4, 88), B('3', 14, 2, 82, 6.0)],
                [B('R', 0, 6, 100), B('5', 8, 4, 88), B('3', 12, 3, 82, 6.0)]][ch['bass2']],
            3: [[B('R', 0, 5, 100), B('5', 6, 2, 80), B('5', 8, 4, 88), B('3', 14, 2, 82, 6.0)],
                [B('R', 0, 4, 100), B('3', 4, 2, 78), B('5', 8, 4, 88), B('3', 14, 2, 82, 6.0)]][ch['bass3']]}
    bl = bass[min(L, 3)][:]
    if L >= 4:
        bl.insert(2, B('R8', 10, 2, 76))
    if L >= 2 and b == 1 and ch['approach']:
        bl = [x for x in bl if x['step'] < 12] + [B('5', 12, 2, 80), B('R-1', 14, 2, 85, 6.0)]
    arps = [[(60, 'R'), (64, '3'), (67, '5'), (64, '3'), (72, 'R'), (67, '5'), (64, '3'), (67, '5')],
            [(64, '3'), (67, '5'), (72, 'R'), (67, '5'), (64, '3'), (67, '5'), (72, 'R'), (67, '5')],
            [(67, '5'), (72, 'R'), (76, '3'), (72, 'R'), (67, '5'), (72, 'R'), (76, '3'), (72, 'R')]][ch['voicing']]
    cl = []
    if L == 1:
        cl = [C(p, r, 4 * k, 4, 80) for k, (p, r) in enumerate(arps[::2])]
    else:
        for k, (p, r) in enumerate(arps):
            if L >= 4 and k >= 6:
                continue
            cl.append(C(p, r, 2 * k, 2, 82 if k % 2 == 0 else 70, 0.0 if k % 2 == 0 else 5.0))
        if L >= 4:
            cl += [C(p, r, 12 + k, 1, 74 + 4 * k, 3.0) for k, (p, r) in enumerate(arps[4:8])]
    if L >= 3:
        cl += [C(52, '3', 0, 15, 60), C(55, '5', 0, 15, 60)]
    return n + bl + cl


def slow_rock_bar(L, ch, b):
    kick = [[0, 12], [0, 12, 16], [0, 10, 12]][ch['kick']]
    n = [D(KICK, s, 105 if s == 0 else 92) for s in kick]
    n += [D(SNARE, 6, 100, 8.0), D(SNARE, 18, 104, 8.0)]
    tk = range(0, 24, 2)                                # the triplet hat is the genre: every level keeps it
    n += [D(HH, s, 88 if s % 6 == 0 else 62, 0.0 if s % 6 == 0 else 3.0) for s in tk]
    if L >= 3:
        n += [D(SNARE, s, 52, 6.0) for s in ch['ghost'] if s not in (6, 18)]
    if L >= 4:
        n += [D(RIDE, s, 70) for s in range(0, 24, 6)] + [D(KICK, s, 70) for s in ch['extra'][:1] if s not in kick]
    bass = {1: [B('R', 0, 11, 100), B('5', 12, 11, 90)],
            2: [[B('R', 0, 6, 100), B('5', 12, 4, 90), B('3', 18, 4, 85)],
                [B('R', 0, 6, 100), B('5', 12, 6, 90), B('R8', 18, 4, 85)]][ch['bass2']],
            3: [[B('R', 0, 6, 100), B('5', 8, 2, 78), B('5', 12, 4, 90), B('3', 18, 4, 85)],
                [B('R', 0, 4, 100), B('3', 6, 2, 78), B('5', 12, 6, 90), B('R8', 18, 4, 85)]][ch['bass3']]}
    bl = bass[min(L, 3)][:]
    if L >= 4:
        bl = [x for x in bl if x['step'] < 18] + [B('3', 18, 2, 82), B('5', 20, 2, 80), B('R+2', 22, 2, 78)]
    if L >= 2 and L < 4 and b == 1 and ch['approach']:
        bl = [x for x in bl if x['step'] < 18] + [B('5', 18, 4, 84), B('R-1', 22, 2, 85, 5.0)]
    vo = [[(55, '5'), (60, 'R'), (64, '3')], [(60, 'R'), (64, '3'), (67, '5')], [(64, '3'), (67, '5'), (72, 'R')]][ch['voicing']]
    cl = []
    hits = range(0, 24, 6) if L == 1 else range(0, 24, 2)
    for s in hits:
        for p, r in vo:
            cl.append(C(p, r, s, 5 if L == 1 else 2, 80 if s % 6 == 0 else 58, 0.0 if s % 6 == 0 else 3.0))
    if L >= 3:
        cl += [C(76, '3', s, 5, 72) for s in range(0, 24, 6)]
    if L >= 4:
        cl += [C(52, '3', 0, 11, 62), C(52, '3', 12, 11, 62)]
    return n + bl + cl


def rumba_bar(L, ch, b):
    clave = [[0, 3, 12], [4, 8]][b]
    n = [D(CLAVE, s, 96) for s in clave]
    kick = [[6, 12], [6, 12], [6, 12, 15]][ch['kick']]
    n += [D(KICK, s, 90, -4.0 if s == 6 else 0.0) for s in kick]
    tumbao = [(CONGA_HI, 70), (CONGA_HI, 60), (CONGA_LO, 92), (CONGA_LO, 88), (CONGA_HI, 70), (CONGA_HI, 60),
              (CONGA_LO, 90), (CONGA_HI, 66)]
    ks = [2, 3, 6] if L == 1 else range(8)
    n += [D(tumbao[k][0], 2 * k, tumbao[k][1], -3.0 if k % 2 else 0.0) for k in ks]
    if L >= 3:
        n += [D(MARACA, s, 74 if s % 4 == 0 else 60, 2.0) for s in range(0, 16, 2)]
        n += [D(CONGA_HI, s, 48, -2.0) for s in ch['ghost']]
    if L >= 4:
        n += [D(COWBELL, s, 78) for s in range(0, 16, 4)] + [D(SHAKER, s, 52, 3.0) for s in range(1, 16, 2)]
    bass = {1: [B('5', 6, 6, 98, -5.0), B('R', 12, 3, 95)],
            2: [[B('5', 6, 6, 98, -5.0), B('R', 12, 3, 95)] + ([B('R', 0, 2, 90)] if b == 0 else [B('R8', 0, 2, 84)]),
                [B('R', 3, 3, 90), B('5', 6, 6, 98, -5.0), B('R', 12, 3, 95)]][ch['bass2']],
            3: [[B('R', 0, 2, 90), B('5', 6, 4, 98, -5.0), B('3', 10, 2, 84), B('R', 12, 3, 95)],
                [B('R', 3, 3, 90), B('5', 6, 4, 98, -5.0), B('5lo', 10, 2, 84), B('R', 12, 3, 95)]][ch['bass3']]}
    bl = bass[min(L, 3)][:]
    if L >= 4:
        bl = [x for x in bl if x['step'] < 12] + [B('R', 12, 2, 95), B('R-1', 14, 2, 86, -3.0)]
    A, Bp, Cp, Dp = [(60, 'R'), (64, '3')], [(64, '3'), (67, '5')], [(67, '5'), (72, 'R')], [(64, '3'), (71, '7')]
    mont = [[A, Bp, A, Bp, Cp, A, Bp, Cp], [A, Cp, Bp, Cp, A, Bp, Cp, Dp], [Bp, A, Cp, A, Bp, Dp, Cp, Bp]][ch['voicing']]
    cl = []
    ks = [0, 3, 6] if L == 1 else range(8)
    for k in ks:
        for p, r in mont[k]:
            cl.append(C(p, r, 2 * k, 1 if L >= 4 else 2, 84 if k in (0, 3, 6) else 66, -3.0 if k % 2 else 0.0))
    if L >= 3:
        cl += [C(52, '3', 0, 7, 58), C(55, '5', 8, 7, 58)]
    if L >= 4:
        for s in (7, 15):
            for p, r in mont[s // 2]:
                cl.append(C(p, r, s, 1, 70, -2.0))
    return n + bl + cl


BAR = {'bolero': bolero_bar, 'slow_rock': slow_rock_bar, 'rumba': rumba_bar}


# ------------------------------------------------------------------ fills, break, intro, ending

def fill_beat(genre, kind, size):
    """Drum fill over the last `size` beats. kind 0/1 picks between two figures."""
    g = GENRE[genre]
    steps, beat = g['steps'], g['beat']
    start = steps - size * beat
    out = [D(KICK, start, 96)]
    toms = [TOM_HI, TOM_MH, TOM_ML, TOM_LO]
    if genre == 'rumba':
        toms = [CONGA_HI, CONGA_HI, CONGA_LO, CONGA_LO]
    for k, s in enumerate(range(start, steps)):
        ramp = 70 + int(30 * (k + 1) / (steps - start))
        if kind == 0:
            out.append(D(SNARE, s, ramp))
            if k % 2 == 1:
                out.append(D(toms[(k // 2) % 4], s, ramp - 8))
        else:
            out.append(D(toms[(k * 4 // (steps - start)) % 4], s, ramp))
            if k % 2 == 0:
                out.append(D(SNARE, s, ramp - 10))
    return out


def var_bar(genre, L, ch, b):
    return BAR[genre](L, ch, b)


def with_fill(genre, notes, kind, size, approach=True):
    g = GENRE[genre]
    start = g['steps'] - size * g['beat']
    keep = [x for x in notes if x['step'] < start]
    for x in keep:                                       # nothing rings into the fill
        x['dur'] = min(x['dur'], start - x['step'])
    keep += fill_beat(genre, kind, size)
    if approach:
        keep += [B('5', start, 2, 84), B('R-1', g['steps'] - 2, 2, 86)]
    keep += [C(p, r, start, 2, 88) for p, r in ((60, 'R'), (64, '3'), (67, '5'))]
    return keep


def elements(genre, seed, var_bars=2):
    g = GENRE[genre]
    ch = choices(genre, seed)
    S = g['steps']
    els = {}
    for L in range(1, 5):                       # var_bars 4: the 2-bar phrase twice (Pa5X Variations are 4-32 bars)
        els[2 + L] = [var_bar(genre, L, ch, b % 2) for b in range(var_bars)]
    for k in range(4):
        size = 2 if k == 3 else 1
        els[7 + k] = [with_fill(genre, var_bar(genre, k + 1, ch, 1), ch['fills'][k], size)]
    # Break: one hit, silence, pickup in the last beat
    brk = [D(KICK, 0, 110), D(CRASH, 0, 100), B('R', 0, 4, 100)]
    brk += [C(p, r, 0, 4, 90) for p, r in ((60, 'R'), (64, '3'), (67, '5'))]
    brk += [x for x in fill_beat(genre, ch['end_fill'], 1)]
    els[11] = [brk]
    # Intro: held chord + timekeeper, then Var1 with a pickup fill
    tkp = {'bolero': MARACA, 'slow_rock': HH, 'rumba': CLAVE}[genre]
    i1 = [D(KICK, 0, 96)] + [D(tkp, s, 70 if s % g['beat'] else 84) for s in range(0, S, 2 if genre != 'rumba' else 4)]
    i1 += [B('R', 0, S - 1, 92)] + [C(p, r, 0, S - 1, 74) for p, r in ((55, '5'), (60, 'R'), (64, '3'), (67, '5'))]
    els[0] = [i1, with_fill(genre, var_bar(genre, 1, ch, 0), 0, 1)]
    # Ending: Var2 with fill, then a final hit on beat 1
    e2 = [D(KICK, 0, 112), D(CRASH, 0, 110), B('R', 0, S - 1, 100)]
    e2 += [C(p, r, 0, S - 1, 92) for p, r in ((55, '5'), (60, 'R'), (64, '3'), (67, '5'), (72, 'R'))]
    els[12] = [with_fill(genre, var_bar(genre, 2, ch, 0), ch['end_fill'], 1), e2]
    return els, ch


def generate(genre, seed, var_bars=2):
    """Returns a Style: {'name','genre','seed','qbpm','meter','bar','elements':{idx: {...p3 loop dict...}}}."""
    assert var_bars in (2, 4, 8, 16, 32)
    g = GENRE[genre]
    num, den = g['meter']
    bar = g['steps'] * STEP
    els, ch = elements(genre, seed, var_bars)
    jit = random.Random(ch['jit'])
    style = {'name': f'{genre}_s{seed}', 'genre': genre, 'seed': seed, 'qbpm': ch['qbpm'], 'meter': (num, den),
             'bar': bar, 'step': STEP, 'beat_steps': g['beat'], 'choices': ch, 'elements': {}}
    for idx, name, nb, loop in LAYOUT:
        bars = els[idx]
        if name.startswith('Var'):
            nb = var_bars
        assert len(bars) == nb, (genre, name)
        notes = []
        seen = set()
        for b, bn in enumerate(bars):
            for x in sorted(bn, key=lambda x: (x['step'], x['track'], x['pitch'])):
                key = (x['track'], x['pitch'], b * g['steps'] + x['step'])
                if key in seen:                         # the same note twice in one slot is one note
                    continue
                seen.add(key)
                tick = (b * g['steps'] + x['step']) * STEP
                dur = min(x['dur'] * STEP - 10, nb * bar - tick - 1)
                ms = x['ms'] + (jit.randint(-2, 2) if x['ms'] or x['step'] % 2 else 0)
                vel = max(1, min(127, x['vel'] + jit.randint(-3, 3)))
                n = {'track': x['track'], 'pitch': x['pitch'], 'tick': tick, 'dur': max(dur, 1), 'vel': vel,
                     'ms': float(ms), 'role': x['role']}
                if x['track'] != 'drum':
                    n['ref_pitch'] = x['pitch']
                notes.append(n)
        notes.sort(key=lambda n: (n['tick'], n['track'], n['pitch']))
        bass = [n for n in notes if n['track'] == 'bass']       # bass is monophonic: end at the next bass onset
        for a, b in zip(bass, bass[1:]):
            if b['tick'] > a['tick']:
                a['dur'] = max(1, min(a['dur'], b['tick'] - a['tick'] - 10))
        style['elements'][idx] = {'name': name, 'bars': nb, 'loop': loop, 'notes': notes, 'loop_len': nb * bar,
                                  'bar_ticks': bar, 'src': REF}
    return style


# ------------------------------------------------------------------ fixture (PPQ 384) for the repo writer

ROLE = {'bass': 1, 'drum': 2, 'chord': 4}
SOUND = {'drum': (120, 0, 0), 'bass': (121, 0, 33), 'chord': (121, 0, 0)}


def fixture(style):
    num, den = style['meter']
    mpt480 = 60000.0 / (style['qbpm'] * PPQ)
    lines = ['STYLE %s %d %d %d' % (style['name'], style['qbpm'], num, den)]
    clips = 0
    for idx, name, nb, loop in LAYOUT:
        el = style['elements'][idx]
        nb = el['bars']
        length = nb * num * (1536 // den)
        lines.append('ELEM %d %d %d %d %d' % (idx, nb, num, den, loop))
        for track in ('bass', 'drum', 'chord'):
            lines.append('TRACK %d %d %d %d' % ((ROLE[track],) + SOUND[track]))
            evs = []
            for n in el['notes']:
                if n['track'] != track:
                    continue
                t = min(max(round((n['tick'] + n['ms'] / mpt480) * 384 / 480), 0), length - 1)
                d = min(max(1, round(n['dur'] * 384 / 480)), length - t - 1)
                evs.append([t, max(d, 1), n['pitch'], n['vel']])
            evs.sort()
            last = {}
            for k, (t, d, p, v) in enumerate(evs):       # one channel: end an earlier same-pitch note at the next onset
                if p in last and evs[last[p]][0] + evs[last[p]][1] > t:
                    evs[last[p]][1] = max(1, t - evs[last[p]][0]); clips += 1
                last[p] = k
            lines += ['NOTE %d %d %d %d' % tuple(e) for e in evs]
    return '\n'.join(lines) + '\n', clips
