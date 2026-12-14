"""Dev-only grid for the v5 chord front end (HPSS margin x treble start); prints and saves the choice. No test set read."""
import json, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import numpy as np
import beat_prior, chords_v2
from baselines import chord_accuracy
from p2_run import songs

d, out, devjson = sys.argv[1], sys.argv[2], sys.argv[3]
dev = json.load(open(devjson))
cache = []
for name, truth, mix, sr in songs(d):
    _, b = beat_prior.track(mix, sr, beat_prior.genre_of(name), dev['latency_s'])
    cache.append((name, truth, mix, sr, b))
grid = {}
for margin in (0, 1.0, 3.0, 8.0):
    for lo in (48, 52, 55, 60):
        accs = [chord_accuracy(chords_v2.recognize(m, sr, b, 'v5', dev['v4_change_cost'], margin, lo), t['chords'], t['duration']) for _, t, m, sr, b in cache]
        grid[f'{margin}/{lo}'] = {'mean': float(np.mean(accs)), 'worst': float(min(accs))}
        print(margin, lo, grid[f'{margin}/{lo}'], flush=True)
best = max(grid, key=lambda k: (grid[k]['worst'], grid[k]['mean']))   # rule fixed before the grid: maximise the worst dev song, then the mean
json.dump({'grid': grid, 'choice': best, 'rule': 'max worst dev song, then mean'}, open(out, 'w'), indent=1)
print('choice', best)
