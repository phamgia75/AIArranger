"""Generate synthetic ABC tunes from known note lists (ground truth), plus malformed ABC files. Deterministic (seeded)."""
import json, os, random, sys
from fractions import Fraction as F

LETTERS = ['C','C','D','D','E','F','F','G','G','A','A','B']   # sharp spelling by pitch class
SHARP = [0,1,0,1,0,0,1,0,1,0,1,0]
KEYS = {'C':{}, 'G':{'F':1}, 'D':{'F':1,'C':1}, 'F':{'B':-1}, 'Bb':{'B':-1,'E':-1}, 'Am':{}, 'Em':{'F':1}, 'Dm':{'B':-1}}
METERS = [(3,4),(4,4),(6,8),(12,8)]
CHORDS = ['C','Am','F','G7','Dm','E7','Bb','Gm','A7','Cmaj7','Em','D/F#','Bdim','Esus4']

def spell(p, keyacc, bar_acc):
    pc = p % 12; letter = LETTERS[pc]; want = SHARP[pc]
    octave = p // 12
    key = (letter, octave)
    cur = bar_acc.get(key, keyacc.get(letter, 0))
    acc = '' if cur == want else {1:'^', 0:'=', -1:'_'}[want]
    bar_acc[key] = want
    base = letter if octave == 5 else letter.lower() + "'" * (octave - 6) if octave >= 6 else letter + "," * (5 - octave)
    return acc + base

def dur_str(d_eighths):
    d = F(d_eighths)
    if d == 1: return ''
    if d.denominator == 1: return str(d.numerator)
    if d.numerator == 1: return '/' + str(d.denominator)
    return f"{d.numerator}/{d.denominator}"

def gen_tune(idx, rng):
    num, den = rng.choice(METERS)
    bar_eighths = F(num * 8, den)
    key = rng.choice(list(KEYS)); keyacc = KEYS[key]
    key2 = rng.choice(list(KEYS)) if idx % 5 == 4 else None
    nbars = rng.randint(4, 8)
    repeat = idx % 3 == 0
    lines = [f"X:{idx}", f"T:synthetic {idx}", f"M:{num}/{den}", "L:1/8", f"Q:1/4={rng.choice([66,70,90,100,120])}", f"K:{key}"]
    body = []; truth = []; chords = []; t = F(0)
    pending_tie = None
    bars_notes = []
    for b in range(nbars):
        if key2 and b == nbars // 2:
            body.append(f"[K:{key2}]"); keyacc = KEYS[key2]
        bar_acc = {}; rem = bar_eighths; toks = []; bar_truth = []
        sym = rng.choice(CHORDS); toks.append(f'"{sym}"'); chords.append([float(t), sym])
        first = True
        while rem > 0:
            if pending_tie is not None and first:
                p = pending_tie; d = min(rem, F(rng.choice([1,2])))
                toks.append(spell(p, keyacc, bar_acc) + dur_str(d))
                bar_truth[-1:] if False else None
                truth[-1]['dur'] += float(d) / 2  # quarter units; merge with tied note
                pending_tie = None; rem -= d; t += F(d, 2); first = False; continue
            first = False
            r = rng.random()
            if den == 4 and rem >= 2 and r < 0.12:
                ps = [rng.randint(60, 79) for _ in range(3)]
                toks.append('(3' + ''.join(spell(p, keyacc, bar_acc) for p in ps))
                for k, p in enumerate(ps):
                    truth.append({'pitch': p, 'start': float(t + F(k * 2, 3) / 2), 'dur': float(F(2, 3) / 2)})
                rem -= 2; t += 1; continue
            d = F(rng.choice([1,1,2,2,3,4])) if rem >= 1 else rem
            if d > rem: d = rem
            if r < 0.18:
                toks.append('z' + dur_str(d))
            else:
                p = rng.randint(55, 81)
                tie = (rem - d == 0) and b < nbars - 1 and rng.random() < 0.3 and not (key2 and b + 1 == nbars // 2)
                toks.append(spell(p, keyacc, bar_acc) + dur_str(d) + ('-' if tie else ''))
                truth.append({'pitch': p, 'start': float(t / 2 * 2) / 2 if False else float(t), 'dur': float(F(d, 2))})
                if tie: pending_tie = p
            rem -= d; t += F(d, 2)
        body.append(' '.join(toks) + ' |')
    # quarter-note units: t counted in eighths/2 == quarters; fix truth starts (already in quarters via t)
    text_body = ' '.join(body)
    if repeat:
        text_body = '|: ' + text_body[:-1] + ':|'
        n = len(truth); total = float(t)
        truth = truth + [{**x, 'start': x['start'] + total} for x in truth[:n]]
        chords = chords + [[c[0] + total, c[1]] for c in chords]
    lines.append(text_body)
    return '\n'.join(lines) + '\n', {'notes': truth, 'chords': chords, 'meter': f"{num}/{den}", 'repeat': repeat,
                                    'key_change': key2 is not None}

MALFORMED = {
  'm01_no_key.abc': "X:1\nM:4/4\nL:1/8\nABcd efga|\n",
  'm02_bad_char.abc': "X:1\nM:4/4\nL:1/8\nK:C\nAB$c defg|\n",
  'm03_bad_key.abc': "X:1\nM:4/4\nL:1/8\nK:H#\nABcd|\n",
  'm04_bad_chord.abc': "X:1\nM:4/4\nL:1/8\nK:C\n\"Cxyz13\"ABcd efga|\n",
  'm05_decoration.abc': "X:1\nM:4/4\nL:1/8\nK:C\n!trill!ABcd efga|\n",
  'm06_grace.abc': "X:1\nM:4/4\nL:1/8\nK:C\n{g}ABcd efga|\n",
  'm07_bad_length.abc': "X:1\nM:4/4\nL:1/8\nK:C\nA/0Bcd efga|\n",
  'm08_lyrics.abc': "X:1\nM:4/4\nL:1/8\nK:C\nABcd efga|\nw: la la la\n",
  'm09_overlay.abc': "X:1\nM:4/4\nL:1/8\nK:C\nABcd & efga|\n",
  'm10_bad_tempo.abc': "X:1\nM:4/4\nL:1/8\nQ:fast\nK:C\nABcd efga|\n",
}

if __name__ == '__main__':
    out = sys.argv[1]; os.makedirs(f"{out}/valid", exist_ok=True); os.makedirs(f"{out}/malformed", exist_ok=True)
    rng = random.Random(20261214)
    for i in range(1, 31):
        abc, truth = gen_tune(i, rng)
        open(f"{out}/valid/t{i:02d}.abc", 'w').write(abc)
        json.dump(truth, open(f"{out}/valid/t{i:02d}.json", 'w'), indent=1)
    for name, text in MALFORMED.items(): open(f"{out}/malformed/{name}", 'w').write(text)
    print("ok")
