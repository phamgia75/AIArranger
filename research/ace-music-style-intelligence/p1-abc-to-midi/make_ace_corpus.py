"""Synthetic ABC tunes in the score layout ACE documents (PHASE0_ACE_MUSIC_AUDIT.md §3.2), with ground truth.
Layout: V: header lines with clef/name/snm, body V: switches per section, L:1/16, Q:1/4=N, a Vocal voice carrying the
chord names and an Ins voice, Z/Zn rests, ties across bar lines, % section comments; 6 tunes carry w: lyric lines.
Spelling is written here independently of the converter. Deterministic (seed 20261214).
Usage: make_ace_corpus.py <out dir>   → ace_00.abc (the audit fixture) .. ace_20.abc and ace_NN.json"""
import json, os, random, sys
from fractions import Fraction as F

NAT = {'C': 0, 'D': 2, 'E': 4, 'F': 5, 'G': 7, 'A': 9, 'B': 11}
KEYS = {'C': {}, 'G': {'F': 1}, 'D': {'F': 1, 'C': 1}, 'A': {'F': 1, 'C': 1, 'G': 1}, 'E': {'F': 1, 'C': 1, 'G': 1, 'D': 1},
        'F': {'B': -1}, 'Bb': {'B': -1, 'E': -1}, 'Eb': {'B': -1, 'E': -1, 'A': -1}, 'Ab': {'B': -1, 'E': -1, 'A': -1, 'D': -1},
        'Am': {}, 'Em': {'F': 1}, 'Bm': {'F': 1, 'C': 1}, 'F#m': {'F': 1, 'C': 1, 'G': 1}, 'Dm': {'B': -1},
        'Gm': {'B': -1, 'E': -1}, 'Cm': {'B': -1, 'E': -1, 'A': -1}}
TONIC = {'C': 0, 'G': 7, 'D': 2, 'A': 9, 'E': 4, 'F': 5, 'Bb': 10, 'Eb': 3, 'Ab': 8,
         'Am': 9, 'Em': 4, 'Bm': 11, 'F#m': 6, 'Dm': 2, 'Gm': 7, 'Cm': 0}
METERS = [(4, 4), (4, 4), (3, 4), (6, 8), (12, 8), (12, 8)]
# chord progressions by scale degree (semitones from the tonic, quality)
PROG_MAJ = [[(0, ''), (9, 'm'), (5, ''), (7, '7')], [(0, ''), (5, ''), (7, '7'), (0, '')], [(0, 'maj7'), (2, 'm7'), (7, '7'), (0, '6')],
            [(0, ''), (4, 'm'), (5, 'sus4'), (7, '')], [(0, ''), (0, '/3'), (5, ''), (7, '9')]]
PROG_MIN = [[(0, 'm'), (5, 'm'), (7, '7'), (0, 'm')], [(0, 'm'), (8, ''), (3, ''), (7, '7')], [(0, 'm7'), (2, 'm7b5'), (7, '7'), (0, 'm6')],
            [(0, 'm'), (10, ''), (8, 'maj7'), (7, 'sus4')], [(0, 'm'), (7, 'dim'), (8, 'add9'), (7, '7')]]
SHARP_NAMES = ['C', 'C#', 'D', 'D#', 'E', 'F', 'F#', 'G', 'G#', 'A', 'A#', 'B']
FLAT_NAMES = ['C', 'Db', 'D', 'Eb', 'E', 'F', 'Gb', 'G', 'Ab', 'A', 'Bb', 'B']


def chord_name(key, deg, q):
    names = FLAT_NAMES if any(v < 0 for v in KEYS[key].values()) or key in ('F', 'Dm') else SHARP_NAMES
    root = (TONIC[key] + deg) % 12
    if q == '/3':                                      # first inversion of the major triad, slash chord
        return names[root] + '/' + names[(root + 4) % 12]
    return names[root] + q


def scale(key):
    minor = key.endswith('m')
    steps = [0, 2, 3, 5, 7, 8, 10] if minor else [0, 2, 4, 5, 7, 9, 11]
    return [(TONIC[key] + s) % 12 for s in steps]


def spell(p, key, bar_acc):
    """Letter, accidental and octave marks for MIDI pitch p in this key; bar_acc[(letter, octave)] tracks accidentals
    written earlier in the bar (the converter's default 'octave' reading)."""
    keyacc = KEYS[key]
    pc = p % 12
    cands = []
    for L, n in NAT.items():
        for alt in (-1, 0, 1):
            if (n + alt) % 12 == pc:
                cands.append((L, alt))
    flat_key = any(v < 0 for v in keyacc.values())
    cands.sort(key=lambda c: (keyacc.get(c[0], 0) != c[1], c[1] != 0, (c[1] > 0) if flat_key else (c[1] < 0)))
    L, alt = cands[0]
    natural = p - alt
    octave = natural // 12
    cur = bar_acc.get((L, octave), keyacc.get(L, 0))
    acc = '' if cur == alt else {1: '^', 0: '=', -1: '_'}[alt]
    bar_acc[(L, octave)] = alt
    if octave == 5:
        base = L
    elif octave >= 6:
        base = L.lower() + "'" * (octave - 6)
    else:
        base = L + ',' * (5 - octave)
    return acc + base


def durs(rng, total):
    out, rem = [], total
    while rem > 0:
        d = rng.choice([c for c in (1, 2, 2, 3, 4, 4, 6, 8) if c <= rem])
        out.append(d); rem -= d
    return out


def gen(idx, rng):
    num, den = rng.choice(METERS)
    bar16 = num * 16 // den
    key = rng.choice(list(KEYS))
    minor = key.endswith('m')
    prog = rng.choice(PROG_MIN if minor else PROG_MAJ)
    qpm = rng.choice([72, 84, 96, 104, 120])
    sections = [('verse', rng.randint(2, 4)), ('chorus', rng.randint(2, 4))] + ([('verse', 2)] if rng.random() < 0.4 else [])
    lyrics = idx in (1, 4, 7, 10, 13, 16)
    sc = scale(key)
    lines = [f'X:{idx}', f'T:ace layout {idx}', f'M:{num}/{den}', 'L:1/16', f'Q:1/4={qpm}',
             'V: Vocal clef=treble name="Vocal Melody" snm="Vocal"', 'V: Ins clef=treble name="Ins Melody" snm="Inst."',
             f'K:{key}']
    truth = {'Vocal': [], 'Ins': []}
    chords, sec_truth = [], []
    t = F(0)
    bar_no = 0
    unit = F(1, 16)
    for name, nbars in sections:
        lines.append(f'% {name}')
        sec_truth.append([str(t), name])
        blocks = {}
        for voice in ('Vocal', 'Ins'):
            vt = t
            toks = []
            pend = None                                 # tied note carried into the next bar
            zrun = 0
            ins_rest = voice == 'Ins' and rng.random() < 0.5
            for b in range(nbars):
                bar_acc = {}
                bt = []
                if voice == 'Vocal':
                    deg, q = prog[(bar_no + b) % len(prog)]
                    sym = chord_name(key, deg, q)
                    bt.append(f'"{sym}"'); chords.append([str(vt), sym])
                if voice == 'Ins' and ins_rest and b < nbars - 1 and pend is None:
                    zrun += 1
                    vt += F(num, den)
                    continue
                if zrun:
                    toks.append('Z' + (str(zrun) if zrun > 1 else '') + '|'); zrun = 0
                ds = durs(rng, bar16)
                pos = 0
                for k, d in enumerate(ds):
                    half = num * 8 // den if num in (4, 12) else None
                    if voice == 'Vocal' and half and pos == half and k > 0 and rng.random() < 0.35:
                        deg2, q2 = prog[(bar_no + b + 1) % len(prog)]
                        sym = chord_name(key, deg2, q2)
                        bt.append(f'"{sym}"'); chords.append([str(vt + pos * unit), sym])
                    if pend is not None and k == 0:
                        p = pend
                        bt.append(spell(p, key, bar_acc) + (str(d) if d != 1 else ''))
                        truth[voice][-1]['dur'] = str(F(truth[voice][-1]['dur']) + d * unit)
                        pend = None
                    elif rng.random() < 0.15 and not (k == len(ds) - 1):
                        bt.append('z' + (str(d) if d != 1 else ''))
                    else:
                        base = 60 if voice == 'Vocal' else 72
                        pc = rng.choice(sc) if rng.random() < 0.9 else rng.randrange(12)
                        p = base + (pc - base % 12) % 12 + rng.choice([0, 0, -12 if voice == 'Vocal' else 0])
                        tie = k == len(ds) - 1 and b < nbars - 1 and rng.random() < 0.3
                        bt.append(spell(p, key, bar_acc) + (str(d) if d != 1 else '') + ('-' if tie else ''))
                        truth[voice].append({'pitch': p, 'start': str(vt + pos * unit), 'dur': str(d * unit)})
                        if tie:
                            pend = p
                    pos += d
                vt += F(num, den)
                toks.append(''.join(bt) + '|')
            if zrun:
                toks.append('Z' + (str(zrun) if zrun > 1 else '') + '|')
            blocks[voice] = toks
        for voice in ('Vocal', 'Ins'):
            lines.append(f'V: {voice}')
            lines.append(''.join(blocks[voice]))
            if voice == 'Vocal' and lyrics:
                lines.append('w: la la la la la la')
        t += nbars * F(num, den)
        bar_no += nbars
    truth = {'meter': [num, den], 'key': key, 'qpm': qpm, 'voices': truth, 'chords': chords, 'sections': sec_truth,
             'lyrics_lines': sum(1 for l in lines if l.startswith('w:')), 'length': str(t)}
    return '\n'.join(lines) + '\n', truth


FIXTURE = '''M:4/4
L:1/16
Q:1/4=120
V: Vocal clef=treble name="Vocal Melody" snm="Vocal"
V: Ins clef=treble name="Ins Melody" snm="Inst."
K:Bb
% verse
V: Vocal
"Bb"B2c2c2c2c4E2F2-|"Eb"F2d4d6z4|
V: Ins
Z|z12z2d2|
'''
FIXTURE_TRUTH = {'meter': [4, 4], 'key': 'Bb', 'qpm': 120, 'lyrics_lines': 0, 'length': '2',
                 'voices': {'Vocal': [{'pitch': 70, 'start': '0', 'dur': '1/8'}, {'pitch': 72, 'start': '1/8', 'dur': '1/8'},
                                      {'pitch': 72, 'start': '1/4', 'dur': '1/8'}, {'pitch': 72, 'start': '3/8', 'dur': '1/8'},
                                      {'pitch': 72, 'start': '1/2', 'dur': '1/4'}, {'pitch': 63, 'start': '3/4', 'dur': '1/8'},
                                      {'pitch': 65, 'start': '7/8', 'dur': '1/4'}, {'pitch': 74, 'start': '9/8', 'dur': '1/4'},
                                      {'pitch': 74, 'start': '11/8', 'dur': '3/8'}],
                            'Ins': [{'pitch': 74, 'start': '15/8', 'dur': '1/8'}]},
                 'chords': [['0', 'Bb'], ['1', 'Eb']], 'sections': [['0', 'verse']]}


def main(out):
    os.makedirs(out, exist_ok=True)
    open(os.path.join(out, 'ace_00.abc'), 'w').write(FIXTURE)
    json.dump(FIXTURE_TRUTH, open(os.path.join(out, 'ace_00.json'), 'w'), indent=1)
    rng = random.Random(20261214)
    for i in range(1, 21):
        abc, truth = gen(i, rng)
        open(os.path.join(out, f'ace_{i:02d}.abc'), 'w').write(abc)
        json.dump(truth, open(os.path.join(out, f'ace_{i:02d}.json'), 'w'), indent=1)


if __name__ == '__main__':
    main(sys.argv[1])
