"""Chord v6 under PHASE2_TEST_DESIGN.md "Chord v6 protocol".
  dev:  python3 -I chord_v6_run.py dev OUT_JSON P2_DEV_JSON DB_DEV_JSON SET_DIR...  -> grid on the pool, choose
  test: python3 -I chord_v6_run.py test OUT_JSON P2_DEV_JSON DB_DEV_JSON V6_DEV_JSON SET_DIR -> frozen choice, once
P2_DEV_JSON (results_p2v4_dev.json) gives the frozen latency and change cost; DB_DEV_JSON the frozen downbeat choice."""
import json
import os
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import numpy as np
import beat_prior
import chords_v2
import downbeat
from baselines import chord_accuracy
from p2_run import songs, floors

# Second grid (protocol amended before held-out #6): tie order s ascending, then lock, then bass_w.
GRID = [{'harm_s': hs, 'half_lock': hl, 'bass_w': bw}
        for hs in (0.0, 0.4, 0.6, 0.8) for hl in (False, True) for bw in (0.0, 0.1, 0.2)]
FLOORS = {'mean': 0.75, 'genre_mean': 0.75, 'song': 0.65}


def prepare(dirs, latency, dbcfg, cc):
    cache = []
    for d in dirs:
        for name, truth, mix, sr in songs(d):
            g = beat_prior.genre_of(name)
            _, b = beat_prior.track(mix, sr, g, latency)
            kw = {k: v for k, v in dbcfg.items() if v is not None}
            db, _ = downbeat.detect(mix, sr, b, g, **kw)
            phase = int(np.argmin(np.abs(b - db[0]))) % downbeat.BEATS_PER_BAR[g] if len(db) else 0
            v5 = chord_accuracy(chords_v2.recognize(mix, sr, b, 'v5', cc), truth['chords'], truth['duration'])
            cache.append((os.path.basename(d.rstrip('/')) + '/' + name, truth, mix, sr, b, phase, v5))
    return cache


def run(cache, cfg, cc):
    rows = []
    for name, truth, mix, sr, b, phase, v5 in cache:
        est = chords_v2.recognize(mix, sr, b, 'v6', cc, downbeat_phase=phase, **cfg)
        rows.append({'name': name, 'chord_v6': chord_accuracy(est, truth['chords'], truth['duration']),
                     'chord_v5': v5})
    return rows


def main():
    mode, out = sys.argv[1], sys.argv[2]
    p2dev = json.load(open(sys.argv[3]))
    latency, cc = p2dev['latency_s'], p2dev['v4_change_cost']
    dbcfg = json.load(open(sys.argv[4]))['chosen']
    if mode == 'dev':
        cache = prepare(sys.argv[5:], latency, dbcfg, cc)
        grid = []
        for cfg in GRID:
            rows = run(cache, cfg, cc)
            v = [r['chord_v6'] for r in rows]
            grid.append({'cfg': cfg, 'worst': min(v), 'mean': float(np.mean(v))})
            print(grid[-1], flush=True)
        best = max(range(len(grid)), key=lambda i: (round(grid[i]['worst'], 9), round(grid[i]['mean'], 9), -i))
        cfg = grid[best]['cfg']
        res = {'mode': 'dev', 'pool': sys.argv[5:], 'grid': grid, 'chosen': cfg}
    else:
        cfg = json.load(open(sys.argv[5]))['chosen']
        cache = prepare(sys.argv[6:], latency, dbcfg, cc)
        res = {'mode': 'test', 'set': sys.argv[6:], 'frozen': {'latency_s': latency, 'change_cost': cc, 'v6': cfg}}
    rows = run(cache, cfg, cc)
    res['songs'] = rows
    res['floors'] = FLOORS
    for k in ('chord_v6', 'chord_v5'):
        res[k] = floors([dict(r, name=r['name'].split('/')[-1]) for r in rows], k,
                        FLOORS['mean'], FLOORS['song'], FLOORS['genre_mean'])
    json.dump(res, open(out, 'w'), indent=1)
    print(json.dumps({k: res[k] for k in res if k not in ('songs', 'grid')}, indent=1))
    for r in rows:
        print(r)


if __name__ == '__main__':
    main()
