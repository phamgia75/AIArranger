"""Provider #0 baselines on the P2 synthetic set, using only OK-licensed parts (librosa ISC, numpy BSD) and in-house
code: beat tracking (librosa) and chord recognition (in-house chroma template matching, maj/min).
Usage: python3 -I baselines.py SET_DIR OUT_JSON"""
import json
import os
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import librosa
import chords_v2
import numpy as np

NAMES = ['C', 'C#', 'D', 'Eb', 'E', 'F', 'F#', 'G', 'Ab', 'A', 'Bb', 'B']
THRESH = {'beat_f': 0.90, 'chord_majmin': 0.75}   # fixed in PHASE2_TEST_DESIGN.md


def load_mix(d, name):
    ys = []
    for t in ('drum', 'bass', 'chord'):
        y, sr = librosa.load(os.path.join(d, f'{name}.{t}.wav'), sr=22050, mono=True)
        ys.append(y)
    n = max(len(y) for y in ys)
    mix = sum(np.pad(y, (0, n - len(y))) for y in ys)
    ys = [np.pad(y, (0, n - len(y))) for y in ys]
    return mix / (np.max(np.abs(mix)) + 1e-9), 22050, ys


def f_measure(est, ref, win=0.07):
    est, ref = list(est), list(ref)
    used, hit = set(), 0
    for r in ref:
        best = None
        for i, e in enumerate(est):
            if i not in used and abs(e - r) <= win and (best is None or abs(e - r) < abs(est[best] - r)):
                best = i
        if best is not None:
            used.add(best)
            hit += 1
    p = hit / len(est) if est else 0.0
    rc = hit / len(ref) if ref else 0.0
    return 2 * p * rc / (p + rc) if p + rc else 0.0


def majmin(label):
    root, q = label.split(':')
    return root + (':min' if q == 'min' else ':maj')     # 7 -> maj (standard majmin reduction)


TEMPLATES = []
for r in range(12):
    for q, ivs in (('maj', (0, 4, 7)), ('min', (0, 3, 7))):
        v = np.zeros(12)
        for i in ivs:
            v[(r + i) % 12] = 1
        TEMPLATES.append((f'{NAMES[r]}:{q}', v / np.linalg.norm(v)))


def chords(y, sr, beat_times):
    """Beat-synchronous chroma, template match, then majority over 2-beat windows (simple smoothing)."""
    hop = 512
    ch = librosa.feature.chroma_cqt(y=y, sr=sr, hop_length=hop)
    frames = librosa.time_to_frames(beat_times, sr=sr, hop_length=hop)
    sync = librosa.util.sync(ch, frames, aggregate=np.median)
    edges = np.concatenate([[0.0], beat_times, [len(y) / sr]])
    labs = []
    for k in range(sync.shape[1]):
        v = sync[:, k]
        v = v / (np.linalg.norm(v) + 1e-9)
        labs.append(max(TEMPLATES, key=lambda t: float(v @ t[1]))[0])
    return [(edges[k], edges[k + 1], labs[k]) for k in range(len(labs))]


def chord_accuracy(est, ref, dur, step=0.05):
    ok = tot = 0
    t = 0.0
    while t < dur:
        r = next((c['label'] for c in ref if c['start'] <= t < c['end']), None)
        e = next((lab for s, en, lab in est if s <= t < en), None)
        if r is not None:
            tot += 1
            ok += (e == majmin(r))
        t += step
    return ok / tot


def main(d, out):
    res = {'thresholds': THRESH, 'songs': []}
    for name in json.load(open(os.path.join(d, 'index.json'))):
        truth = json.load(open(os.path.join(d, name + '.json')))
        mix, sr, stems = load_mix(d, name)
        _, bt = librosa.beat.beat_track(y=mix, sr=sr, units='time', start_bpm=truth['qbpm'] if truth['meter'] != '12/8' else truth['qbpm'] / 1.5)
        bt_free = librosa.beat.beat_track(y=mix, sr=sr, units='time')[1]
        harm = stems[1] + stems[2]
        harm = harm / (np.max(np.abs(harm)) + 1e-9)
        c_mix = chord_accuracy(chords(mix, sr, bt), truth['chords'], truth['duration'])
        c_oracle_beats = chord_accuracy(chords(mix, sr, np.array(truth['beats'][1:])), truth['chords'], truth['duration'])
        c_harm = chord_accuracy(chords(harm, sr, np.array(truth['beats'][1:])), truth['chords'], truth['duration'])
        c_v2 = chord_accuracy(chords_v2.recognize(mix, sr, bt), truth['chords'], truth['duration'])
        c_v3 = chord_accuracy(chords_v2.recognize(mix, sr, bt, 'v3'), truth['chords'], truth['duration'])
        res['songs'].append({'name': name, 'chord_v2_majmin_mix_est_beats': c_v2, 'chord_v3_majmin_mix_est_beats': c_v3, 'beat_f_tempo_hint': f_measure(bt, truth['beats']),
                             'beat_f_no_hint': f_measure(bt_free, truth['beats']),
                             'chord_majmin_mix_est_beats': c_mix, 'chord_majmin_mix_true_beats': c_oracle_beats,
                             'chord_majmin_harmonic_stems_true_beats': c_harm})
        print(res['songs'][-1])
    s = res['songs']
    res['summary'] = {k: float(np.mean([x[k] for x in s])) for k in s[0] if k != 'name'}
    res['summary']['worst_beat_f_no_hint'] = min(x['beat_f_no_hint'] for x in s)
    json.dump(res, open(out, 'w'), indent=1)
    print('SUMMARY', res['summary'])


if __name__ == '__main__':
    main(sys.argv[1], sys.argv[2])
