"""Runs the AI Style Generator protocol (PHASE2_TEST_DESIGN.md, P3 AI Style Generator) on 3 genres x seeds 1-5.
Usage: python3 -I style_gen_check.py <stg_roundtrip binary> <out dir>
Writes results_style_gen.json next to this file and the .stg, fixtures and decoded dumps into <out dir>.
Counting choices made here (the protocol leaves them open): density and the drum histogram count notes, not velocity;
a 12/8 bar has 4 beats of a dotted quarter."""
import copy, json, math, os, subprocess, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import genres, p3, style_gen as sg

SEEDS = [1, 2, 3, 4, 5]
CHORDS = [(r, q) for r in range(12) for q in ('maj', 'min', '7')]
VARS = [3, 4, 5, 6]
FILLS = [7, 8, 9, 10]
CLS = {35: 0, 36: 0, 37: 1, 38: 1, 40: 1, 42: 2, 44: 2, 46: 2, 69: 2, 70: 2, 82: 2,
       56: 3, 60: 3, 61: 3, 62: 3, 63: 3, 64: 3, 75: 3, 41: 4, 43: 4, 45: 4, 47: 4, 48: 4, 50: 4,
       49: 5, 51: 5, 52: 5, 55: 5, 57: 5}
BINS = 48
SKETCH = {f.__name__: f() for f in genres.GENRES}


def hist(notes, bar):
    h = [0.0] * (6 * BINS)
    for n in notes:
        if n['track'] == 'drum':
            h[CLS.get(n['pitch'], 3) * BINS + int((n['tick'] % bar) * BINS / bar)] += 1
    return h


def cos(a, b):
    num = sum(x * y for x, y in zip(a, b))
    da, db = math.sqrt(sum(x * x for x in a)), math.sqrt(sum(y * y for y in b))
    return num / (da * db) if da and db else 0.0


SKETCH_H = {k: hist(g['template'], g['bar']) for k, g in SKETCH.items()}


# ------------------------------------------------------------------ the checks (each returns a list of failures)

def c_rules(style):
    bad = []
    for idx, el in style['elements'].items():
        for n in el['notes']:
            if n['tick'] + n['dur'] >= el['loop_len']:
                bad.append(f"{el['name']}: note {n['track']} {n['pitch']} at {n['tick']} ends at/past element end")
        for ch in CHORDS:
            r = p3.render(el, *ch)
            r['bar_ticks'] = el['bar_ticks']
            for v in p3.check_rules(r, el):
                bad.append(f"{el['name']} {p3.NAMES[ch[0]]}{ch[1]}: {v}")
    return bad


def c_wrap(style):
    bad = []
    for idx, el in style['elements'].items():
        if not el['loop']:
            continue
        for track in ('drum', 'bass', 'chord'):
            ons = sorted({n['tick'] for n in el['notes'] if n['track'] == track})
            if len(ons) < 2:
                continue
            inner = max(b - a for a, b in zip(ons, ons[1:]))
            wrap = el['loop_len'] - ons[-1] + ons[0]
            if wrap > inner + sg.STEP:
                bad.append(f"{el['name']} {track}: wrap gap {wrap} > largest inner gap {inner} + 1 step")
    return bad


def density(style):
    return {style['elements'][i]['name']: len(style['elements'][i]['notes']) / style['elements'][i]['bars'] for i in VARS}


def c_density(style):
    d = [density(style)[style['elements'][i]['name']] for i in VARS]
    bad = [f"Var{k + 1} {d[k]} > Var{k + 2} {d[k + 1]}" for k in range(3) if d[k] > d[k + 1]]
    if d[3] < 1.25 * d[0]:
        bad.append(f"Var4 {d[3]} < 1.25 x Var1 {d[0]}")
    return bad


def signature(style):
    out = {}
    for i in VARS:
        el = style['elements'][i]
        h = hist(el['notes'], style['bar'])
        sims = {k: round(cos(h, v), 4) for k, v in SKETCH_H.items()}
        out[el['name']] = {'own': sims[style['genre']], 'nearest': max(sims, key=sims.get), 'all': sims}
    return out


def c_signature(style):
    bad = []
    for name, s in signature(style).items():
        if s['own'] < 0.75:
            bad.append(f"{name}: cosine to own sketch {s['own']} < 0.75")
        if s['nearest'] != style['genre']:
            bad.append(f"{name}: nearest sketch {s['nearest']}")
    return bad


def fill_ratio(style):
    v1 = style['elements'][3]
    beat = style['beat_steps'] * sg.STEP
    per_beat = sum(n['track'] == 'drum' for n in v1['notes']) / (v1['bars'] * 4)
    out = {}
    for i in FILLS:
        el = style['elements'][i]
        last = sum(n['track'] == 'drum' and n['tick'] >= el['loop_len'] - beat for n in el['notes'])
        out[el['name']] = round(last / per_beat, 3)
    return out


def c_fill(style):
    return [f"{k}: last-beat drums {v} x Var1 per beat < 1.5" for k, v in fill_ratio(style).items() if v < 1.5]


def c_ending(style):
    el = style['elements'][12]
    last = max(n['tick'] for n in el['notes'])
    bad = []
    if last != (el['bars'] - 1) * el['bar_ticks']:
        bad.append(f"last onset at {last}, not beat 1 of the last bar")
    fin = [n for n in el['notes'] if n['tick'] == last]
    bass = [n for n in fin if n['track'] == 'bass']
    if not bass or any(n['role'] != 'R' for n in bass):
        bad.append("final bass is not the root")
    if any(n['role'] not in ('R', '3', '5') for n in fin if n['track'] == 'chord'):
        bad.append("final chord has a tone other than R/3/5")
    return bad


def slotset(el):
    return {(n['track'], n['pitch'], n['tick'] // sg.STEP) for n in el['notes']}


def c_novelty(styles):
    bad = []
    for a in range(len(styles)):
        for b in range(a + 1, len(styles)):
            sa, sb = styles[a], styles[b]
            if slotset(sa['elements'][5]) == slotset(sb['elements'][5]) and \
               slotset(sa['elements'][6]) == slotset(sb['elements'][6]):
                bad.append(f"seeds {sa['seed']} and {sb['seed']}: Var3 and Var4 identical")
    return bad


# ------------------------------------------------------------------ L1 through the repo writer

def parse(text):
    out, cur, role = {}, None, None
    for ln in text.splitlines():
        w = ln.split()
        if not w:
            continue
        if w[0] == 'ELEM':
            cur = int(w[1])
        elif w[0] == 'TRACK':
            role = int(w[1])
        elif w[0] == 'NOTE':
            out.setdefault((cur, role), []).append(tuple(map(int, w[1:])))
    return {k: sorted(v) for k, v in out.items()}


def l1(tool, style, outdir, tag=None):
    fx, clips = sg.fixture(style)
    base = os.path.join(outdir, tag or style['name'])
    open(base + '.txt', 'w').write(fx)
    res = subprocess.run([tool, base + '.txt', base + '.stg', base + '_decoded.txt'], capture_output=True, text=True)
    verdict = json.loads(res.stdout.strip().splitlines()[-1])
    same = verdict['ok'] and parse(fx) == parse(open(base + '_decoded.txt').read())
    return {'pipeline': verdict, 'decoded_equal': same, 'same_pitch_clips': clips,
            'ok': bool(verdict['ok'] and same)}, (open(base + '.stg', 'rb').read() if verdict['ok'] else b'')


# ------------------------------------------------------------------ test the test

def mutants(styles_by_genre):
    caught = {}
    s0 = copy.deepcopy(styles_by_genre['bolero'][0])
    # 1 transposed drum: a render that moves a drum note
    el = s0['elements'][3]
    r = p3.render(el, 2, 'maj'); r['bar_ticks'] = el['bar_ticks']
    k = next(i for i, n in enumerate(r['notes']) if n['track'] == 'drum')
    r['notes'][k] = dict(r['notes'][k], pitch=r['notes'][k]['pitch'] + 2)
    caught['transposed drum'] = bool(p3.check_rules(r, el))
    # 2 non-chord tone in the chord track
    s = copy.deepcopy(s0)
    n = next(n for n in s['elements'][4]['notes'] if n['track'] == 'chord')
    n['role'] = 'R+1'
    caught['non-chord tone in chord track'] = bool(c_rules(s))
    # 3 hung note
    s = copy.deepcopy(s0)
    s['elements'][5]['notes'][0]['dur'] = s['elements'][5]['loop_len']
    caught['hung note'] = bool(c_rules(s))
    # 4 Var4 thinned below Var1
    s = copy.deepcopy(s0)
    s['elements'][6]['notes'] = s['elements'][6]['notes'][::4]
    caught['Var4 thinned below Var1'] = bool(c_density(s))
    # 5 Fill last beat emptied
    s = copy.deepcopy(s0)
    el = s['elements'][7]
    el['notes'] = [n for n in el['notes'] if n['tick'] < el['loop_len'] - s['beat_steps'] * sg.STEP]
    caught['Fill last beat emptied'] = bool(c_fill(s))
    # 6 ending on a non-root bass
    s = copy.deepcopy(s0)
    el = s['elements'][12]
    last = max(n['tick'] for n in el['notes'])
    for n in el['notes']:
        if n['tick'] == last and n['track'] == 'bass':
            n['role'] = '5'
    caught['ending on a non-root bass'] = bool(c_ending(s))
    # 7 genre drums swapped: bolero Vars carry the rumba drums
    s = copy.deepcopy(s0)
    ru = styles_by_genre['rumba'][0]
    for i in VARS:
        s['elements'][i]['notes'] = [n for n in s['elements'][i]['notes'] if n['track'] != 'drum'] + \
                                    [n for n in ru['elements'][i]['notes'] if n['track'] == 'drum']
    caught['genre drums swapped'] = bool(c_signature(s))
    # 8 two seeds made equal
    ss = copy.deepcopy(styles_by_genre['bolero'])
    for i in (5, 6):
        ss[1]['elements'][i] = copy.deepcopy(ss[0]['elements'][i])
    caught['two seeds made equal'] = bool(c_novelty(ss))
    return caught


def main(tool, outdir):
    os.makedirs(outdir, exist_ok=True)
    report = {'styles': {}, 'genres': {}}
    allpass = True
    by_genre = {}
    for genre in sg.GENRE:
        styles, blobs, norm = [], [], []
        for seed in SEEDS:
            st = sg.generate(genre, seed)
            again = sg.generate(genre, seed)
            r1, b1 = l1(tool, st, outdir)
            r2, b2 = l1(tool, again, outdir, st['name'] + '_again')
            nst = copy.deepcopy(st); nst['name'] = genre               # same name, so only the content can differ
            _, nb = l1(tool, nst, outdir, st['name'] + '_samename')
            checks = {'L1': [] if r1['ok'] else [json.dumps(r1)], 'rules': c_rules(st), 'loop_wrap': c_wrap(st),
                      'density': c_density(st), 'signature': c_signature(st), 'fill': c_fill(st),
                      'ending': c_ending(st), 'determinism_same_seed': [] if b1 and b1 == b2 else ['bytes differ']}
            ok = all(not v for v in checks.values())
            allpass &= ok
            report['styles'][st['name']] = {
                'qbpm': st['qbpm'], 'meter': '%d/%d' % st['meter'], 'pass': ok,
                'failures': {k: v[:5] for k, v in checks.items() if v}, 'n_failures': {k: len(v) for k, v in checks.items()},
                'l1': r1, 'density_notes_per_bar': density(st), 'signature': signature(st), 'fill_ratio': fill_ratio(st),
                'notes_per_element': {el['name']: len(el['notes']) for el in st['elements'].values()},
                'renders_checked': len(st['elements']) * len(CHORDS)}
            styles.append(st); blobs.append(b1); norm.append(nb)
        nov = c_novelty(styles)
        distinct = len(set(norm)) == len(norm) and all(norm)
        report['genres'][genre] = {'novelty': nov, 'seeds_give_distinct_stg': distinct}
        allpass &= not nov and distinct
        by_genre[genre] = styles
    report['mutants_caught'] = mutants(by_genre)
    allpass &= all(report['mutants_caught'].values())
    report['all_pass'] = allpass
    report['styles_run'] = len(report['styles'])
    json.dump(report, open(os.path.join(HERE, 'results_style_gen.json'), 'w'), indent=1)
    summary = {k: {'pass': v['pass'], 'n_failures': {a: b for a, b in v['n_failures'].items() if b}}
               for k, v in report['styles'].items()}
    print(json.dumps({'summary': summary, 'genres': report['genres'], 'mutants': report['mutants_caught'],
                      'all_pass': allpass}, indent=1))
    return 0 if allpass else 1


if __name__ == '__main__':
    sys.exit(main(sys.argv[1], sys.argv[2]))
