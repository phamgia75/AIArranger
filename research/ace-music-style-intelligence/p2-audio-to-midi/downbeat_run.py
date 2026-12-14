"""Downbeat run under PHASE2_TEST_DESIGN.md "Downbeat protocol".
  dev:   python3 -I downbeat_run.py dev DEV_DIR OUT_JSON P2_DEV_JSON   -> grids methods/weights on dev only
  test:  python3 -I downbeat_run.py test SET_DIR OUT_JSON DB_DEV_JSON P2_DEV_JSON -> applies the frozen choice once
P2_DEV_JSON is results_p2v4_dev.json: its latency_s is the frozen onset latency (measured on dev only)."""
import itertools
import json
import os
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import numpy as np
import beat_prior
import downbeat
from baselines import f_measure
from p2_run import songs, floors

FLOORS = {'mean': 0.80, 'genre_mean': 0.80, 'song': 0.65}   # fixed in PHASE2_TEST_DESIGN.md before any run
GRID_METHODS = ['global', 'viterbi']
GRID_W = [(1.0, 0.0), (0.0, 1.0), (1.0, 0.5), (1.0, 1.0), (0.5, 1.0)]
GRID_JUMP = [2.0, 4.0, 8.0]


def configs():
    for meth, (wl, wh) in itertools.product(GRID_METHODS, GRID_W):
        for j in (GRID_JUMP if meth == 'viterbi' else [None]):
            yield {'method': meth, 'w_low': wl, 'w_harm': wh, 'jump': j}


def run_cfg(cache, cfg):
    rows = []
    for name, truth, mix, sr, b in cache:
        kw = {k: v for k, v in cfg.items() if v is not None}
        db, conf = downbeat.detect(mix, sr, b, beat_prior.genre_of(name), **kw)
        rows.append({'name': name, 'downbeat_f': f_measure(db, truth['downbeats']), 'confidence': conf,
                     'beat_f': f_measure(b, truth['beats'])})
    return rows


def main():
    mode, d, out = sys.argv[1], sys.argv[2], sys.argv[3]
    latency = json.load(open(sys.argv[-1]))['latency_s']
    cache = []
    for name, truth, mix, sr in songs(d):
        _, b = beat_prior.track(mix, sr, beat_prior.genre_of(name), latency)
        cache.append((name, truth, mix, sr, b))
    if mode == 'dev':
        grid = []
        for cfg in configs():
            rows = run_cfg(cache, cfg)
            v = [r['downbeat_f'] for r in rows]
            grid.append({'cfg': cfg, 'worst': min(v), 'mean': float(np.mean(v))})
        best = max(grid, key=lambda g: (g['worst'], g['mean']))   # rule fixed before the grid
        cfg = best['cfg']
        res = {'mode': 'dev', 'grid': grid, 'chosen': cfg}
    else:
        cfg = json.load(open(sys.argv[4]))['chosen']
        res = {'mode': 'test', 'set': d, 'frozen': {'latency_s': latency, 'downbeat': cfg}}
    rows = run_cfg(cache, cfg)
    res['songs'] = rows
    res['floors'] = FLOORS
    res['downbeat'] = floors(rows, 'downbeat_f', FLOORS['mean'], FLOORS['song'], FLOORS['genre_mean'])
    json.dump(res, open(out, 'w'), indent=1)
    print(json.dumps({k: res[k] for k in res if k not in ('songs', 'grid')}, indent=1))
    for r in rows:
        print(r)


if __name__ == '__main__':
    main()
