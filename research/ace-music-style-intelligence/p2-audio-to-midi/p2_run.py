"""P2 run under the 2026-12-14 rules (PHASE2_TEST_DESIGN.md: per-genre floors, latency calibration, chord v4 protocol).
  dev:   python3 -I p2_run.py dev DEV_DIR OUT_JSON           -> measures latency, grids CHANGE_COST for v4 (dev only)
  test:  python3 -I p2_run.py test SET_DIR OUT_JSON DEV_JSON -> applies the frozen values, checks floors"""
import json, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import numpy as np
import beat_prior, chords_v2
from baselines import load_mix, f_measure, chord_accuracy

FLOORS = {'chord_mean': 0.75, 'chord_genre_mean': 0.75, 'chord_song': 0.65, 'beat_mean': 0.90, 'beat_song': 0.80}


def songs(d):
    for name in json.load(open(os.path.join(d, 'index.json'))):
        truth = json.load(open(os.path.join(d, name + '.json')))
        mix, sr, _ = load_mix(d, name)
        yield name, truth, mix, sr


def signed_offsets(est, ref, win=0.07):
    ref = np.asarray(ref)
    return [float(e - ref[np.argmin(np.abs(ref - e))]) for e in est if np.min(np.abs(ref - e)) <= win]


def floors(rows, key, fl_mean, fl_song, fl_genre=None):
    by = {}
    for r in rows:
        by.setdefault(beat_prior.genre_of(r['name']), []).append(r[key])
    out = {'mean': float(np.mean([r[key] for r in rows])), 'worst_song': min(r[key] for r in rows),
           'genre_means': {g: float(np.mean(v)) for g, v in by.items()}}
    out['pass'] = out['mean'] >= fl_mean and out['worst_song'] >= fl_song and (fl_genre is None or min(out['genre_means'].values()) >= fl_genre)
    return out


def main():
    mode, d, out = sys.argv[1], sys.argv[2], sys.argv[3]
    rows = []
    if mode == 'dev':
        offs, cache = [], []
        for name, truth, mix, sr in songs(d):
            tempo, bt = beat_prior.track(mix, sr, beat_prior.genre_of(name))
            offs += signed_offsets(bt, truth['beats'])
            cache.append((name, truth, mix, sr, bt, tempo))
        latency = float(np.median(offs))
        grid = {}
        for cc in (0.01, 0.02, 0.05, 0.1, 0.2, 0.4):
            grid[cc] = float(np.mean([chord_accuracy(chords_v2.recognize(m, sr, bt - latency, 'v4', cc), t['chords'], t['duration']) for _, t, m, sr, bt, _ in cache]))
        best = max(grid, key=lambda c: (grid[c], -c))
        for name, truth, mix, sr, bt, tempo in cache:
            b = bt - latency
            rows.append({'name': name, 'tempo_est': tempo, 'beat_f': f_measure(b, truth['beats']),
                         'chord_v2': chord_accuracy(chords_v2.recognize(mix, sr, b, 'v2'), truth['chords'], truth['duration']),
                         'chord_v4': chord_accuracy(chords_v2.recognize(mix, sr, b, 'v4', best), truth['chords'], truth['duration'])})
        res = {'mode': 'dev', 'latency_s': latency, 'v4_change_cost_grid': grid, 'v4_change_cost': best, 'songs': rows}
    else:
        dev = json.load(open(sys.argv[4]))
        latency, cc = dev['latency_s'], dev['v4_change_cost']
        for name, truth, mix, sr in songs(d):
            tempo, b = beat_prior.track(mix, sr, beat_prior.genre_of(name), latency)
            rows.append({'name': name, 'tempo_est': tempo, 'qbpm_true': truth['qbpm'], 'beat_f': f_measure(b, truth['beats']),
                         'chord_v2': chord_accuracy(chords_v2.recognize(mix, sr, b, 'v2'), truth['chords'], truth['duration']),
                         'chord_v4': chord_accuracy(chords_v2.recognize(mix, sr, b, 'v4', cc), truth['chords'], truth['duration']),
                         'chord_v5': chord_accuracy(chords_v2.recognize(mix, sr, b, 'v5', cc), truth['chords'], truth['duration'])})
        res = {'mode': 'test', 'set': d, 'frozen': {'latency_s': latency, 'v4_change_cost': cc}, 'songs': rows}
    res['floors'] = FLOORS
    res['beat'] = floors(rows, 'beat_f', FLOORS['beat_mean'], FLOORS['beat_song'])
    res['chord_v2'] = floors(rows, 'chord_v2', FLOORS['chord_mean'], FLOORS['chord_song'], FLOORS['chord_genre_mean'])
    res['chord_v4'] = floors(rows, 'chord_v4', FLOORS['chord_mean'], FLOORS['chord_song'], FLOORS['chord_genre_mean'])
    if 'chord_v5' in rows[0]:
        res['chord_v5'] = floors(rows, 'chord_v5', FLOORS['chord_mean'], FLOORS['chord_song'], FLOORS['chord_genre_mean'])
    json.dump(res, open(out, 'w'), indent=1)
    print(json.dumps({k: res[k] for k in res if k != 'songs'}, indent=1))
    for r in rows:
        print(r)


if __name__ == '__main__':
    main()
