"""End to end, audio -> Pa5X .stg (synthetic), under PHASE2_TEST_DESIGN.md "End-to-end protocol".
Research prototype: writes one Style per song (Var1, 1 bar) with the repo writer via phase1-native's stg_roundtrip.
  python3 -I e2e_audio_to_stg.py SET_DIR OUT_DIR OUT_JSON STG_ROUNDTRIP AIMT_PROBE SEPTRANS_DEV_JSON
Uses only frozen choices: beat latency (results_p2v4_dev.json), downbeat (results_downbeat_dev.json), chord v6
(constants in chords_v2.py), separation + transcription (SEPTRANS_DEV_JSON)."""
import json
import os
import subprocess
import sys
from collections import Counter
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, '..', 'p3-style-pattern'))
import numpy as np
import beat_prior
import chords_v2
import downbeat
import genres
import sep_trans as st
from baselines import load_mix

PPQ = 384
DRUM_PITCH = {'kick': 36, 'snare': 38, 'hat': 42}
FL = {'drum': 0.80, 'bass': 0.70, 'tempo_pct': 2.0}
PC = {n: i for i, n in enumerate(chords_v2.NAMES)}
GEN = {f().get('name'): f() for f in genres.GENRES}


def beat_ticks(meter):
    return PPQ * 3 // 2 if meter == '12/8' else PPQ


def to_tick(t, beats, bt):
    """Seconds -> ticks on a beat grid (linear inside a beat, extrapolated at the ends)."""
    b = np.asarray(beats)
    if len(b) < 2:
        return None
    i = int(np.clip(np.searchsorted(b, t) - 1, 0, len(b) - 2))
    return (i + (t - b[i]) / (b[i + 1] - b[i])) * bt


def label_root(lbl):
    r, q = lbl.split(':')
    return PC[r], q


def chord_at(chords, t):
    for s, e, l in chords:
        if s <= t < e:
            return l
    return chords[-1][2]


def loop(events, bar, grid, downbeat0, bars_sel):
    """events: (tick, key, extra); bars_sel: bar indexes to overlay. Keeps keys present in >= half of the bars."""
    cnt = Counter()
    for tick, key in events:
        rel = tick - downbeat0
        bi = int(rel // bar)
        if bi in bars_sel:
            cnt[(key, int(round((rel - bi * bar) / grid)) % int(bar // grid))] += 1
    need = max(1, (len(bars_sel) + 1) // 2)
    return {k for k, c in cnt.items() if c >= need}


def f1(a, b):
    tp = len(a & b)
    p = tp / len(a) if a else 0.0
    r = tp / len(b) if b else 0.0
    return 2 * p * r / (p + r) if p + r else 0.0


def analyse(mix, sr, name, frozen, probe):
    g = beat_prior.genre_of(name)
    lat = json.load(open(os.path.join(HERE, 'results_p2v4_dev.json')))['latency_s']
    dbcfg = json.load(open(os.path.join(HERE, 'results_downbeat_dev.json')))['chosen']
    tempo, b = beat_prior.track(mix, sr, g, lat)
    db, _ = downbeat.detect(mix, sr, b, g, **{k: v for k, v in dbcfg.items() if v is not None})
    # Chords run on the tracker's own grid, exactly as in the frozen chord evaluation (a beat at 0.0 s would shift
    # librosa.util.sync's segments by one and misalign the half-bar lock).
    phase0 = int(np.argmin(np.abs(b - db[0]))) % downbeat.BEATS_PER_BAR[g]
    ch = chords_v2.recognize(mix, sr, b, 'v6', json.load(open(os.path.join(HERE, 'results_p2v4_dev.json')))['v4_change_cost'],
                             downbeat_phase=phase0)
    # The tracker never returns the beat at the very start, so the first bar would be lost: extend the grid backwards
    # by whole beats while it stays inside the audio (within a quarter beat of 0). Used for the bar list and ticks only.
    step = float(np.median(np.diff(b)))
    while b[0] - step >= -0.25 * step:
        b = np.concatenate([[max(0.0, b[0] - step)], b])
    m = downbeat.BEATS_PER_BAR[g]
    while db[0] - m * step >= -0.25 * step:
        db = np.concatenate([[max(0.0, db[0] - m * step)], db])
    sep = st.separate(mix, **frozen['sep'])
    dc, bc = frozen['drum_inhouse'], frozen['bp_bass']
    drums = [(t - dc['latency_s'], c) for t, c in st.drums_inhouse(sep['drum'], dc['delta'], dc.get('thr'))]
    bass = [(s - bc['latency_s'], e - bc['latency_s'], p) for s, e, p in
            st.bp_notes(st.bp_output(sep['bass']), bc['onset'], bc['frame'])]
    chord = [(s - bc['latency_s'], e - bc['latency_s'], p) for s, e, p in
             st.bp_notes(st.bp_output(sep['chord']), bc['onset'], bc['frame'])]
    return {'tempo': tempo, 'beats': b, 'downbeats': db, 'chords': ch, 'drums': drums, 'bass': bass, 'chord': chord}


def build(a, g, meter):
    """Loop sets and the writer fixture from an analysis (audio or truth)."""
    bt = beat_ticks(meter)
    bar = 4 * bt
    grid = g['grid'] * PPQ / 480
    d0 = to_tick(a['downbeats'][0], a['beats'], bt)
    beat_s = float(np.median(np.diff(a['beats'])))
    labels = [chord_at(a['chords'], t + 0.5 * beat_s) for t in a['downbeats']]   # inside the bar, not on its edge
    counts = Counter(labels)
    top = max(counts.values())
    tonic = next(l for l in labels if counts[l] == top)   # ties: the earliest bar's chord (songs start on the tonic)
    root, _ = label_root(tonic)
    sel = {i for i, l in enumerate(labels) if l == tonic}
    dk = [(to_tick(t, a['beats'], bt), c) for t, c in a['drums']]
    bk = [(to_tick(s, a['beats'], bt), (p - root) % 12) for s, e, p in a['bass']]
    ck = [(to_tick(s, a['beats'], bt), (p - root) % 12) for s, e, p in a['chord']]
    loops = {'drum': loop(dk, bar, grid, d0, sel), 'bass': loop(bk, bar, grid, d0, sel), 'chord': loop(ck, bar, grid, d0, sel)}
    return loops, {'tonic': tonic, 'bars_used': len(sel), 'grid': grid, 'bar': bar}


def fixture(name, qbpm, meter, loops, info, a):
    """Writer fixture: drum hits by class; pitched notes as pitch class over the tonic root C, in a fixed register,
    velocity 90 (velocity is not transcribed yet)."""
    num, den = map(int, meter.split('/'))
    grid, bar = info['grid'], int(info['bar'])
    lines = [f'STYLE {name} {int(round(qbpm))} {num} {den}', f'ELEM 3 1 {num} {den} 1']
    for track, role, sel, base in (('bass', 1, (121, 0, 33), 36), ('drum', 2, (120, 0, 0), None), ('chord', 4, (121, 0, 0), 60)):
        lines.append(f'TRACK {role} {sel[0]} {sel[1]} {sel[2]}')
        evs = []
        for key, slot in loops[track]:
            t = int(round(slot * grid))
            p = DRUM_PITCH[key] if track == 'drum' else base + key
            evs.append([t, max(1, min(int(grid) - 1, bar - t)), p, 90])
        lines += ['NOTE %d %d %d %d' % tuple(e) for e in sorted(evs)]
    return '\n'.join(lines) + '\n'


def truth_analysis(t):
    return {'beats': t['beats'], 'downbeats': t['downbeats'],
            'chords': [(c['start'], c['end'], c['label'].replace(':7', ':maj')) for c in t['chords']],
            'drums': [(n['on'], st.CLASS[n['pitch']]) for n in t['notes'] if n['track'] == 'drum' and n['pitch'] in st.CLASS],
            'bass': [(n['on'], n['off'], n['pitch']) for n in t['notes'] if n['track'] == 'bass'],
            'chord': [(n['on'], n['off'], n['pitch']) for n in t['notes'] if n['track'] == 'chord']}


def main():
    d, outdir, outp, tool, probe, stdev = sys.argv[1:7]
    frozen = json.load(open(stdev))['chosen']
    os.makedirs(outdir, exist_ok=True)
    rows = []
    for name in json.load(open(os.path.join(d, 'index.json'))):
        t = json.load(open(os.path.join(d, name + '.json')))
        mix, sr, _ = load_mix(d, name)
        gname = beat_prior.genre_of(name)
        g = GEN[gname]
        a = analyse(mix, sr, name, frozen, probe)
        est, info = build(a, g, t['meter'])
        ref, rinfo = build(truth_analysis(t), g, t['meter'])
        qbpm = a['tempo'] * (1.5 if t['meter'] == '12/8' else 1.0)
        fx = os.path.join(outdir, name + '.txt')
        open(fx, 'w').write(fixture(name, qbpm, t['meter'], est, info, a))
        res = subprocess.run([tool, fx, os.path.join(outdir, name + '.stg'), os.path.join(outdir, name + '_dec.txt')],
                             capture_output=True, text=True)
        try:
            verdict = json.loads(res.stdout.strip().splitlines()[-1])
        except (IndexError, ValueError):
            verdict = {'ok': False, 'stderr': res.stderr[-300:]}
        r = {'name': name, 'l1': verdict, 'tempo_err_pct': abs(qbpm - t['qbpm']) / t['qbpm'] * 100,
             'tonic_est': info['tonic'], 'tonic_true': rinfo['tonic'], 'bars_used': info['bars_used'],
             'drum_f1': f1(est['drum'], ref['drum']), 'bass_f1': f1(est['bass'], ref['bass']),
             'chord_f1': f1(est['chord'], ref['chord']),
             'notes_est': {k: len(v) for k, v in est.items()}, 'notes_ref': {k: len(v) for k, v in ref.items()}}
        rows.append(r)
        print(r, flush=True)
    by = {}
    for r in rows:
        by.setdefault(beat_prior.genre_of(r['name']), []).append(r)
    res = {'set': d, 'frozen': frozen, 'songs': rows, 'floors': FL,
           'l1_all_ok': all(r['l1'].get('ok') for r in rows),
           'tempo_ok': all(r['tempo_err_pct'] <= FL['tempo_pct'] for r in rows)}
    for k in ('drum', 'bass', 'chord'):
        res[k] = {'mean': float(np.mean([r[k + '_f1'] for r in rows])), 'worst_song': min(r[k + '_f1'] for r in rows),
                  'genre_means': {gg: float(np.mean([r[k + '_f1'] for r in v])) for gg, v in by.items()}}
        if k in FL:
            res[k]['pass'] = res[k]['mean'] >= FL[k] and min(res[k]['genre_means'].values()) >= FL[k]
    json.dump(res, open(outp, 'w'), indent=1)
    print(json.dumps({k: v for k, v in res.items() if k not in ('songs', 'frozen')}, indent=1))


if __name__ == '__main__':
    main()
