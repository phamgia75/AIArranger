"""Audio-to-Style v2 (D-4), rules in AUDIO_TO_STYLE_V2_PLAN.md (fixed first, 71f90e1).
Front end frozen and reused from e2e_audio_to_stg.analyse (beat, downbeat, chords v6, separation, transcription).
Builds a 4-bar Var1 on C maj7: drums by class on the grid; bass and chord part re-created as chord roles read against
the chord of each bar. Writes a native .stg with the product writer (stg_roundtrip) and measures against the truth.
  python3 -I a2s_v2.py SET_DIR OUT_DIR OUT_JSON STG_ROUNDTRIP AIMT_PROBE SEPTRANS_DEV_JSON PA5X_SMF_TOOL
Real audio (no ground truth, v3 settings, nothing leaves the machine):
  python3 -I a2s_v2.py --audio WAV GENRE OUT_DIR STG_ROUNDTRIP PA5X_SMF_TOOL     GENRE: bolero | slow_rock | rumba
"""
import json
import os
import subprocess
import sys
from collections import Counter, defaultdict

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import numpy as np  # noqa: E402
sys.path.insert(0, os.path.join(HERE, '..', 'p3-style-pattern'))
sys.path.insert(0, os.path.join(HERE, '..', 'pa5x-smf'))
import style_gen  # noqa: E402
import make_pa5x_smf  # noqa: E402
import check as smf_check  # noqa: E402
import beat_prior  # noqa: E402
import e2e_audio_to_stg as e2e  # noqa: E402
from baselines import load_mix  # noqa: E402

LOOP = 4
FLOORS = {'loop_min': 5, 'drum_mean': 0.80, 'drum_worst': 0.65, 'bass_rhythm': 0.70, 'bass_role': 0.70, 'chord_rhythm': 0.60,
          'family_min': 4}
ROLE_OF = {0: 'R', 3: '3', 4: '3', 7: '5', 10: '7', 11: '7'}
BASS_PITCH = {'R': 36, '3': 40, '5': 43, '7': 47}            # C2 E2 G2 B2: C maj7
CHORD_PITCH = {'R': 60, '3': 64, '5': 67, '7': 71}           # C4 E4 G4 B4
CMAJ7 = {0, 4, 7, 11}
DRUM_CFG = {'delta': 0.2, 'thr': 0.4, 'rel': 0.8}   # chosen on dev (plateau 0.81-0.82 for rel 0.8, thr 0.3-0.5)
# v3 (plan addendum a214dc5), chosen on the 60-song dev pool by mean loop F1 with every song >= 0.65:
# pool mean 0.806 (v2 gate) -> 0.817, worst 0.698 -> 0.726. Run v3 with A2S_VERSION=3.
DRUM_CFG_V3 = {'delta': 0.2, 'thr': {'kick': 0.6, 'snare': 0.4, 'hat': 0.4}, 'rel': {'kick': 0.8, 'snare': 0.8, 'hat': 0.8}}
V3 = os.environ.get('A2S_VERSION') == '3'
if V3:
    DRUM_CFG = DRUM_CFG_V3


def drum_ratios(y, delta):
    """Onset times from the summed band flux and, per class, the band's flux at each onset over its reference (the
    95th percentile at onsets), as in sep_trans.drums_inhouse."""
    import librosa
    S = np.abs(librosa.stft(y, n_fft=2048, hop_length=256))
    fr = librosa.fft_frequencies(sr=e2e.st.SR, n_fft=2048)
    fl = {}
    for cls, (lo, hi) in e2e.st.BANDS.items():
        band = S[(fr >= lo) & (fr < hi)]
        fl[cls] = np.maximum(0, np.diff(np.log1p(100 * band), axis=1)).sum(axis=0)
    tot = sum(f / (f.max() + 1e-9) for f in fl.values())
    tot = tot / (tot.max() + 1e-9)
    pk = librosa.util.peak_pick(tot, pre_max=3, post_max=3, pre_avg=10, post_avg=10, delta=delta, wait=8)
    if not len(pk):
        return [], {}
    ref = {c: np.percentile([f[max(0, p - 2):p + 3].max() for p in pk], 95) + 1e-9 for c, f in fl.items()}
    R = {c: np.array([f[max(0, p - 2):p + 3].max() / ref[c] for p in pk]) for c, f in fl.items()}
    return [float(librosa.frames_to_time(p + 1, sr=e2e.st.SR, hop_length=256)) for p in pk], R


def drum_gate(times, R, thr, rel):
    """A class is given where its ratio reaches thr and rel of the strongest class at that onset; thr and rel are
    numbers (v2) or per-class dicts (v3)."""
    hits = []
    for i, t in enumerate(times):
        r = {c: R[c][i] for c in R}
        top = max(r.values())
        for c, v in r.items():
            tc = thr[c] if isinstance(thr, dict) else thr
            rc = rel[c] if isinstance(rel, dict) else rel
            if v >= tc and v >= rc * top:
                hits.append((t, c))
    return hits


def drum_hits(y, delta, thr, rel):
    """v2 drum stage (dev: every extra hit under v1-style classing was another class firing on the same hit)."""
    return drum_gate(*drum_ratios(y, delta), thr, rel)


def role(pitch, label):
    root, _ = e2e.label_root(label)
    return ROLE_OF.get((pitch - root) % 12, 'x')


def per_bar(events, beats, bt, d0, bar, grid, nb):
    """events: (time_s, key) -> {bar: Counter((key, slot))}."""
    out = defaultdict(Counter)
    slots = int(round(bar / grid))
    for t, key in events:
        tk = e2e.to_tick(t, beats, bt)
        rel = tk - d0
        b = int(rel // bar)
        s = int(round((rel - b * bar) / grid))
        if s == slots:
            b, s = b + 1, 0
        if 0 <= b < nb:
            out[b][(key, s)] += 1
    return out


def choose_window(drum_bars, nb):
    """Start bar of the most repeated LOOP-bar window: mean Jaccard of each bar with the bars of the same phase."""
    best, start = -1.0, 0
    for s in range(0, max(1, nb - LOOP + 1)):
        sc = []
        for k in range(LOOP):
            a = set(drum_bars.get(s + k, {}))
            others = [set(drum_bars.get(b, {})) for b in range(nb) if b != s + k and (b - s) % LOOP == k]
            sc += [len(a & o) / len(a | o) if a | o else 1.0 for o in others]
        m = float(np.mean(sc)) if sc else 0.0
        if m > best + 1e-9:
            best, start = m, s
    return start, best


def loop_keys(bars, start, nb, pool=True, L=LOOP):
    """Keys (k, key, slot) present in a strict majority of the bars with phase k; with pool, a key seen in exactly half
    of them is also kept when the same (key, slot) is in at least half of all bars (a 1-bar repeat counts as a repeat;
    dev: the song's first onset is often lost, so a 2-repeat majority dropped real downbeat hits)."""
    out = {}
    allc = Counter()
    for b in range(nb):
        for key in bars.get(b, {}):
            allc[key] += 1
    for k in range(L):
        group = [b for b in range(nb) if (b - start) % L == k]
        cnt = Counter()
        for b in group:
            for key in bars.get(b, {}):
                cnt[key] += 1
        need = len(group) // 2 + 1
        for key, c in cnt.items():
            if c >= need or (pool and 2 * c >= len(group) and 2 * allc[key] >= nb):
                out[(k,) + key] = c
    return out


# Band classes for GM percussion the transcriber's kick/snare/hat map leaves out (dev decision, before freezing):
# hand drums and toms are mid band -> 'snare'; claves, cowbell, woodblocks, shakers are high band -> 'hat'.
EXTRA = {**{p: 'snare' for p in (41, 43, 45, 47, 48, 50, 60, 61, 62, 63, 64, 65, 66)},
         **{p: 'hat' for p in (51, 53, 56, 58, 67, 68, 73, 74, 75, 76, 77, 82)}}


def truth(t):
    a = e2e.truth_analysis(t)
    cls = {**EXTRA, **e2e.st.CLASS}
    a['drums'] = [(n['on'], cls[n['pitch']]) for n in t['notes'] if n['track'] == 'drum' and n['pitch'] in cls]
    return a


def side(a, meter, g):
    """Loop description from an analysis (audio or truth)."""
    bt = e2e.beat_ticks(meter)
    bar = 4 * bt
    grid = g['grid'] * e2e.PPQ / 480
    beats = a['beats']
    d0 = e2e.to_tick(a['downbeats'][0], beats, bt)
    nb = len(a['downbeats'])
    ch = a['chords']
    drum = per_bar([(t, c) for t, c in a['drums']], beats, bt, d0, bar, grid, nb)
    bass = per_bar([(s, role(p, e2e.chord_at(ch, s + 0.02))) for s, e, p in a['bass']], beats, bt, d0, bar, grid, nb)
    chord = per_bar([(s, role(p, e2e.chord_at(ch, s + 0.02))) for s, e, p in a['chord']], beats, bt, d0, bar, grid, nb)
    return {'bt': bt, 'bar': bar, 'grid': grid, 'nb': nb, 'drum': drum, 'bass': bass, 'chord': chord}


def summarize(sd, start):
    d = {(k, key, s) for (k, key, s) in loop_keys(sd['drum'], start, sd['nb'])}
    bl = loop_keys(sd['bass'], start, sd['nb'])
    cl = loop_keys(sd['chord'], start, sd['nb'])
    bass_role = {}
    for (k, r, s), c in bl.items():
        if (k, s) not in bass_role or c > bass_role[(k, s)][1]:
            bass_role[(k, s)] = (r, c)
    chord_roles = defaultdict(set)
    for (k, r, s) in cl:
        chord_roles[(k, s)].add(r)
    return {'drum': d, 'bass': {ks: r for ks, (r, c) in bass_role.items()}, 'chord': dict(chord_roles)}


def roles_of(bl, cl):
    bass_role = {}
    for (k, r, s), c in bl.items():
        if (k, s) not in bass_role or c > bass_role[(k, s)][1]:
            bass_role[(k, s)] = (r, c)
    chord_roles = defaultdict(set)
    for (k, r, s) in cl:
        chord_roles[(k, s)].add(r)
    return {ks: r for ks, (r, c) in bass_role.items()}, dict(chord_roles)


def raw_window(sd, start, L):
    """A one-off window (Intro, End): the bars as played, no overlay."""
    out = {}
    for part in ('drum', 'bass', 'chord'):
        out[part] = {(b - start,) + key: c for b in range(start, start + L) for key, c in sd[part].get(b, {}).items()}
    bass, chord = roles_of(out['bass'], out['chord'])
    return {'drum': set(out['drum']), 'bass': bass, 'chord': chord}


def density(w):
    return len(w['drum']) + len(w['bass']) + sum(len(v) for v in w['chord'].values())


def one_bar(w, k):
    return {'drum': {(0, c, s) for kk, c, s in w['drum'] if kk == k},
            'bass': {(0, s): r for (kk, s), r in w['bass'].items() if kk == k},
            'chord': {(0, s): r for (kk, s), r in w['chord'].items() if kk == k}}


def notes_of(w, nbars, bar480, grid480, beat480):
    """Window keys -> style_gen notes (480 PPQ) on C maj7. Pitched notes last to the next onset of their part, at most
    one beat; drums a half grid step."""
    notes, approach = [], 0
    end = nbars * bar480
    for k, c, s in sorted(w['drum']):
        t = int(round(k * bar480 + s * grid480))
        if t < end:
            notes.append({'track': 'drum', 'pitch': e2e.DRUM_PITCH[c], 'tick': t, 'ms': 0.0,
                          'dur': max(1, int(grid480 // 2)), 'vel': 100 if c == 'kick' else 90})
    for part, table in (('bass', BASS_PITCH), ('chord', CHORD_PITCH)):
        ons = sorted((int(round(k * bar480 + s * grid480)), v) for (k, s), v in w[part].items())
        ons = [(t, v) for t, v in ons if t < end]
        for i, (t, v) in enumerate(ons):
            nxt = ons[i + 1][0] if i + 1 < len(ons) else end
            dur = max(1, min(nxt - t, beat480, end - t) - 4)
            rs = [v] if part == 'bass' else sorted(v - {'x'}) or ['R']
            for r in rs:
                if r == 'x':
                    approach += 1
                    r = 'R'                               # a passing tone is written as the root on C maj7
                notes.append({'track': part, 'pitch': table[r], 'tick': t, 'ms': 0.0, 'dur': dur, 'vel': 90})
    return notes, approach


def build_style(name, qbpm, meter, sd, start):
    """Full Style in style_gen's shape: Var1 = the chosen loop; Var2-4 = the next most repeated 4-bar windows, ordered
    by density; Fill k = the last bar of Var k; Break = Fill1; Intro1 = the first 2 bars; End1 = the last 2 bars that
    hold onsets."""
    num, den = map(int, meter.split('/'))
    bar480 = sd['bar'] * 480 / e2e.PPQ
    grid480 = sd['grid'] * 480 / e2e.PPQ
    beat480 = sd['bt'] * 480 / e2e.PPQ
    nb = sd['nb']

    def loop_w(st):
        bl = loop_keys(sd['bass'], st, nb)
        cl = loop_keys(sd['chord'], st, nb)
        bass, chord = roles_of(bl, cl)
        return {'drum': set(loop_keys(sd['drum'], st, nb)), 'bass': bass, 'chord': chord}

    scores = []
    for st in range(0, max(1, nb - LOOP + 1)):
        if st != start:
            sc = []
            for k in range(LOOP):
                a = set(sd['drum'].get(st + k, {}))
                for b in range(nb):
                    if b != st + k and (b - st) % LOOP == k:
                        o = set(sd['drum'].get(b, {}))
                        sc.append(len(a & o) / len(a | o) if a | o else 1.0)
            scores.append((-(float(np.mean(sc)) if sc else 0.0), st))
    others = [st for _, st in sorted(scores)[:3]]
    while len(others) < 3:
        others.append(start)
    vars_ = [loop_w(start)] + sorted((loop_w(st) for st in others), key=density)
    played = [b for b in range(nb) if any(sd[p].get(b) for p in ('drum', 'bass', 'chord'))]
    last = played[-1] if played else nb - 1
    wins = {0: ('Intro1', 2, raw_window(sd, played[0] if played else 0, 2))}
    for i, w in enumerate(vars_):
        wins[3 + i] = ('Var%d' % (i + 1), LOOP, w)
        wins[7 + i] = ('Fill%d' % (i + 1), 1, one_bar(w, LOOP - 1))
    wins[11] = ('Break', 1, wins[7][2])
    wins[12] = ('End1', 2, raw_window(sd, max(0, last - 1), 2))
    els, approach = {}, 0
    for idx, (nm, nbars, w) in wins.items():
        ns, ap = notes_of(w, nbars, bar480, grid480, beat480)
        approach += ap
        els[idx] = {'name': nm, 'bars': nbars, 'notes': ns}
    return {'name': name[:16], 'qbpm': int(round(qbpm)), 'meter': (num, den), 'elements': els}, approach


def f1(a, b):
    a, b = set(a), set(b)
    tp = len(a & b)
    p = tp / len(a) if a else 0.0
    r = tp / len(b) if b else 0.0
    return 2 * p * r / (p + r) if p + r else 0.0


def family(chord_stem, sr):
    """Chord-part family from the separated stem: median decay length after onsets (frames to 30 % of the peak).
    Threshold and direction (guitar vs piano) set on dev only."""
    import librosa
    env = librosa.feature.rms(y=chord_stem)[0]
    on = librosa.onset.onset_detect(y=chord_stem, sr=sr, units='frames')
    dec = []
    for f in on:
        seg = env[f:f + 120]
        if len(seg) > 5 and seg.max() > 0:
            dec.append(float(np.argmax(seg < 0.3 * seg.max())) if (seg < 0.3 * seg.max()).any() else 120.0)
    return float(np.median(dec)) if dec else 120.0


def main():
    d, outdir, outp, tool, probe, stdev, smf_tool = sys.argv[1:8]
    frozen = json.load(open(stdev))['chosen']
    fam_thr = json.load(open(os.path.join(HERE, 'results_a2s_v2_dev.json')))['family_threshold'] \
        if os.path.basename(outp) != 'results_a2s_v2_dev.json' else None
    if V3:                                               # trained timbre classifier, no fitting on the test songs
        import timbre_family
        tmodel = timbre_family.Model.from_json(json.load(open(os.path.join(HERE, 'timbre_model.json'))))
        fam_thr = 'timbre_model.json'
    os.makedirs(outdir, exist_ok=True)
    rows, man = [], []
    for name in json.load(open(os.path.join(d, 'index.json'))):
        t = json.load(open(os.path.join(d, name + '.json')))
        mix, sr, stems = load_mix(d, name)
        g = e2e.GEN[beat_prior.genre_of(name)]
        a = e2e.analyse(mix, sr, name, frozen, probe)
        sep = e2e.st.separate(mix, **frozen['sep'])
        lat = frozen['drum_inhouse']['latency_s']
        a['drums'] = [(x - lat, c) for x, c in drum_hits(sep['drum'], DRUM_CFG['delta'], DRUM_CFG['thr'], DRUM_CFG['rel'])]
        est = side(a, t['meter'], g)
        start, rep = choose_window(est['drum'], est['nb'])
        ref = side(truth(t), t['meter'], g)
        beat_s = float(np.median(np.diff(t['beats'])))
        t0 = a['downbeats'][start]
        j = int(np.argmin([abs(x - t0) for x in t['downbeats']]))
        loop_ok = abs(t['downbeats'][j] - t0) < 0.25 * beat_s and j + LOOP <= len(t['downbeats'])
        le, lr = summarize(est, start), summarize(ref, j)
        matched = set(le['bass']) & set(lr['bass'])
        qbpm = a['tempo'] * (1.5 if t['meter'] == '12/8' else 1.0)
        style, approach = build_style(name, qbpm, t['meter'], est, start)
        fx, _ = style_gen.fixture(style)
        p = os.path.join(outdir, name)
        open(p + '.txt', 'w').write(fx)
        spec, elems = make_pa5x_smf.spec(style)
        open(p + '.spec.txt', 'w').write(spec)
        man.append({'name': name, 'meter': list(style['meter']), 'qbpm': style['qbpm'], 'var_bars': LOOP,
                    'elements': elems, 'drum_src': {e['name']: sorted([round(n['tick'] / 96), n['pitch']] for n in e['notes'] if n['ch'] == 9) for e in elems}})
        res = subprocess.run([tool, p + '.txt', p + '.stg', p + '_dec.txt'], capture_output=True, text=True)
        try:
            l1 = json.loads(res.stdout.strip().splitlines()[-1])
        except (IndexError, ValueError):
            l1 = {'ok': False, 'stderr': res.stderr[-300:]}
        pcs = [int(x.split()[3]) % 12 for x in fx.splitlines() if x.startswith('NOTE')]
        tracks = fx.split('TRACK ')
        pitched = [int(x.split()[3]) % 12 for tr in tracks[1:] if not tr.startswith('2 ') for x in tr.splitlines()
                   if x.startswith('NOTE')]
        fam_feat = family(sep['chord'], sr)
        fam_v3 = str(tmodel.predict([timbre_family.features(sep['chord'], sr)])[0]) if V3 else None
        true_fam = 'guitar' if beat_prior.genre_of(name) == 'bolero' else 'piano'   # make_testset PROGRAMS
        r = {'name': name, 'window_start': start, 'truth_start': j, 'loop_ok': bool(loop_ok), 'window_repeat': rep, 'l1': l1,
             'drum_f1': f1(le['drum'], lr['drum']), 'bass_rhythm_f1': f1(le['bass'], lr['bass']),
             'bass_role_acc': (sum(le['bass'][x] == lr['bass'][x] for x in matched) / len(matched)) if matched else 0.0,
             'chord_rhythm_f1': f1(le['chord'], lr['chord']),
             'cmaj7_ok': all(pc in CMAJ7 for pc in pitched), 'approach_as_root': approach,
             'family_feature': fam_feat, 'family_true': true_fam, 'family_v3': fam_v3,
             'notes': {k: len(le[k]) for k in le}, 'notes_ref': {k: len(lr[k]) for k in lr}, 'n_pcs': len(pcs)}
        rows.append(r)
        print({k: (round(v, 3) if isinstance(v, float) else v) for k, v in r.items() if k != 'l1'}, r['l1'].get('ok'), flush=True)
    json.dump(man, open(os.path.join(outdir, 'manifest.json'), 'w'), indent=1)
    smf = {}
    for m in man:
        sp, mid = os.path.join(outdir, m['name'] + '.spec.txt'), os.path.join(outdir, m['name'] + '.mid')
        rr = json.loads(subprocess.run([smf_tool, sp, mid], capture_output=True, text=True).stdout)
        k1 = not rr['validate_errors'] and rr['written']
        k2 = bool(rr.get('parse_ok') and not rr.get('parse_notes') and not rr.get('differences'))
        bad = smf_check.k34(mid, m) if k1 else ['not written']
        smf[m['name']] = {'K1': bool(k1), 'K2': k2, 'K3_K4': not bad, 'problems': bad[:5]}
    k5 = smf_check.mutants(smf_tool, os.path.join(outdir, man[0]['name'] + '.spec.txt'), outdir)
    smf_ok = all(v['K1'] and v['K2'] and v['K3_K4'] for v in smf.values()) and all(v['refused'] for v in k5.values())
    if fam_thr is None:                                      # dev: midpoint between the two classes' medians
        gf = [r['family_feature'] for r in rows if r['family_true'] == 'guitar']
        pf = [r['family_feature'] for r in rows if r['family_true'] == 'piano']
        fam_thr = {'thr': (float(np.median(gf)) + float(np.median(pf))) / 2,
                   'guitar_above': float(np.median(gf)) > float(np.median(pf))}
    for r in rows:
        if V3:
            r['family_pred'] = r['family_v3']
            continue
        above = r['family_feature'] > fam_thr['thr']
        r['family_pred'] = 'guitar' if above == fam_thr['guitar_above'] else 'piano'
    dm = [r['drum_f1'] for r in rows]
    s = {'set': d, 'songs': rows, 'floors': FLOORS, 'version': 3 if V3 else 2, 'family_threshold': fam_thr, 'drum_cfg': DRUM_CFG,
         'drum_mean': float(np.mean(dm)), 'drum_worst': min(dm),
         'bass_rhythm_mean': float(np.mean([r['bass_rhythm_f1'] for r in rows])),
         'bass_role_mean': float(np.mean([r['bass_role_acc'] for r in rows])),
         'chord_rhythm_mean': float(np.mean([r['chord_rhythm_f1'] for r in rows])),
         'cmaj7_all': all(r['cmaj7_ok'] for r in rows), 'l1_all': all(r['l1'].get('ok') for r in rows),
         'loop_ok': sum(r['loop_ok'] for r in rows), 'smf': smf, 'smf_k5': k5, 'smf_ok': smf_ok,
         'family_correct': sum(r['family_pred'] == r['family_true'] for r in rows)}
    s['pass'] = {'loop': s['loop_ok'] >= 5, 'drum': s['drum_mean'] >= FLOORS['drum_mean'] and s['drum_worst'] >= FLOORS['drum_worst'],
                 'bass_rhythm': s['bass_rhythm_mean'] >= FLOORS['bass_rhythm'],
                 'bass_role': s['bass_role_mean'] >= FLOORS['bass_role'],
                 'chord_rhythm': s['chord_rhythm_mean'] >= FLOORS['chord_rhythm'],
                 'cmaj7': s['cmaj7_all'], 'writer': s['l1_all'] and smf_ok, 'family': s['family_correct'] >= FLOORS['family_min']}
    json.dump(s, open(outp, 'w'), indent=1)
    print(json.dumps({k: v for k, v in s.items() if k not in ('songs',)}, indent=1))


def audio_main(wav, genre, outdir, tool, smf_tool):
    """One recording -> full Style (.stg through the product writer, plus the SMF fallback) and a small JSON sheet.
    Uses the v3 settings. The genre sets the beat prior and the meter (Slow Rock 12/8, the others 4/4)."""
    import librosa
    import timbre_family
    global DRUM_CFG
    DRUM_CFG = DRUM_CFG_V3
    assert genre in ('bolero', 'slow_rock', 'rumba'), genre
    frozen = json.load(open(os.path.join(HERE, 'results_septrans_dev.json')))['chosen']
    y, sr = librosa.load(wav, sr=22050, mono=True)
    mix = y / (np.max(np.abs(y)) + 1e-9)
    meter = '12/8' if genre == 'slow_rock' else '4/4'
    a = e2e.analyse(mix, sr, genre + '_audio', frozen, None)
    sep = e2e.st.separate(mix, **frozen['sep'])
    lat = frozen['drum_inhouse']['latency_s']
    a['drums'] = [(x - lat, c) for x, c in drum_hits(sep['drum'], DRUM_CFG['delta'], DRUM_CFG['thr'], DRUM_CFG['rel'])]
    est = side(a, meter, e2e.GEN[genre])
    start, rep = choose_window(est['drum'], est['nb'])
    qbpm = a['tempo'] * (1.5 if meter == '12/8' else 1.0)
    base = os.path.splitext(os.path.basename(wav))[0]
    style, approach = build_style('AIA_' + base[:12], qbpm, meter, est, start)
    os.makedirs(outdir, exist_ok=True)
    p = os.path.join(outdir, 'AIA_' + base)
    fx, _ = style_gen.fixture(style)
    open(p + '.fixture.txt', 'w').write(fx)
    res = subprocess.run([tool, p + '.fixture.txt', p + '.stg', p + '.decoded.txt'], capture_output=True, text=True)
    try:
        l1 = json.loads(res.stdout.strip().splitlines()[-1])
    except (IndexError, ValueError):
        l1 = {'ok': False, 'stderr': res.stderr[-300:]}
    spec, elems = make_pa5x_smf.spec(style)
    open(p + '.spec.txt', 'w').write(spec)
    rr = json.loads(subprocess.run([smf_tool, p + '.spec.txt', p + '.mid'], capture_output=True, text=True).stdout)
    tmodel = timbre_family.Model.from_json(json.load(open(os.path.join(HERE, 'timbre_model.json'))))
    fam = str(tmodel.predict([timbre_family.features(sep['chord'], sr)])[0])
    sheet = {'input': os.path.basename(wav), 'genre': genre, 'meter': meter, 'tempo_qbpm': round(qbpm, 1),
             'bars_found': est['nb'], 'loop_start_bar': start, 'loop_repeat_score': round(rep, 3),
             'chord_part_family_suggested': fam, 'approach_tones_written_as_root': approach,
             'stg_l1_ok': bool(l1.get('ok')), 'smf_written': bool(rr.get('written')) and not rr.get('validate_errors'),
             'elements': {el['name']: {'bars': el['bars'], 'notes': len(el['notes'])} for el in style['elements'].values()},
             'note': 'Sounds are GM-bank picks (drum 120/0/0, bass 121/0/33, chord 121/0/0), not verified on a Pa5X; '
                     'the suggested family is advice only.'}
    json.dump(sheet, open(p + '.sheet.json', 'w'), indent=1)
    print(json.dumps(sheet))


if __name__ == '__main__':
    if sys.argv[1] == '--audio':
        audio_main(*sys.argv[2:7])
    else:
        main()
