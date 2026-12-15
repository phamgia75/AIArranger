"""P2 separation + transcription benchmark under PHASE2_TEST_DESIGN.md "Separation and transcription protocol".
Runs in a venv with librosa, mir_eval, soundfile, onnxruntime and basic-pitch (ONNX model).
  dev:  python3 -I sep_trans.py dev  SET_DIR OUT_JSON AIMT_PROBE
  test: python3 -I sep_trans.py test SET_DIR OUT_JSON AIMT_PROBE DEV_JSON
  ext:  python3 -I sep_trans.py ext  SET_DIR OUT_JSON AIMT_PROBE DEV_JSON SEP_DIR   (stems made elsewhere, e.g. by
        spleeter_sep.py: SEP_DIR/{name}.{drum,bass,chord}.wav; transcription settings frozen from DEV_JSON)"""
import itertools
import json
import logging
import os
import subprocess
import sys
import tempfile
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
logging.disable(logging.WARNING)
import numpy as np
import librosa
import mir_eval
import soundfile as sf
import beat_prior
import downbeat
from baselines import load_mix
from p2_run import floors

SR = 22050
KICK, SNARE, HAT = (35, 36), (37, 38, 39, 40), (42, 44, 46, 54, 69, 70)
CLASS = {**{p: 'kick' for p in KICK}, **{p: 'snare' for p in SNARE}, **{p: 'hat' for p in HAT}}
FL = {'sep_db': 6.0, 'drum_mean': 0.85, 'drum_genre': 0.85, 'drum_song': 0.70,
      'bass_mean': 0.80, 'bass_genre': 0.80, 'bass_song': 0.65}
GRID_SEP = [{'margin': m, 'cutoff': c} for m in (1.0, 2.0, 4.0) for c in (150.0, 250.0)]
GRID_DRUM = [{'delta': d} for d in (0.05, 0.1, 0.2, 0.4)] + [{'delta': d, 'thr': t} for d in (0.05, 0.1, 0.2) for t in (0.3, 0.5, 0.7)]
GRID_BP = [{'onset': o, 'frame': f} for o in (0.3, 0.5, 0.7) for f in (0.2, 0.3, 0.5)]
BANDS = {'kick': (20.0, 150.0), 'snare': (150.0, 4000.0), 'hat': (5000.0, 11000.0)}


# ---------- separation ----------
def separate(mix, margin, cutoff):
    D = librosa.stft(mix, n_fft=2048, hop_length=512)
    H, P = librosa.decompose.hpss(D, margin=margin)
    low = (librosa.fft_frequencies(sr=SR, n_fft=2048) < cutoff)[:, None]
    n = len(mix)
    return {'drum': librosa.istft(P, hop_length=512, length=n), 'bass': librosa.istft(H * low, hop_length=512, length=n),
            'chord': librosa.istft(H * ~low, hop_length=512, length=n)}


def si_sdr(est, ref):
    ref = ref - ref.mean()
    est = est - est.mean()
    a = (est @ ref) / (ref @ ref + 1e-12)
    t = a * ref
    return float(10 * np.log10((t @ t) / ((est - t) @ (est - t) + 1e-12) + 1e-12))


# ---------- drums ----------
def drums_inhouse(y, delta, thr=None):
    """thr None: each band picks its own peaks (first dev run). thr set (second dev run, after the first showed every
    band firing on every hit): onsets from the summed flux, then a class is given where that band's flux at the onset
    reaches thr of the band's 95th-percentile onset flux."""
    S = np.abs(librosa.stft(y, n_fft=2048, hop_length=256))
    fr = librosa.fft_frequencies(sr=SR, n_fft=2048)
    fl = {}
    for cls, (lo, hi) in BANDS.items():
        band = S[(fr >= lo) & (fr < hi)]
        fl[cls] = np.maximum(0, np.diff(np.log1p(100 * band), axis=1)).sum(axis=0)
    hits = []
    if thr is None:
        for cls, flux in fl.items():
            flux = flux / (flux.max() + 1e-9)
            pk = librosa.util.peak_pick(flux, pre_max=3, post_max=3, pre_avg=10, post_avg=10, delta=delta, wait=8)
            hits += [(float(librosa.frames_to_time(p + 1, sr=SR, hop_length=256)), cls) for p in pk]
        return hits
    tot = sum(f / (f.max() + 1e-9) for f in fl.values())
    tot = tot / (tot.max() + 1e-9)
    pk = librosa.util.peak_pick(tot, pre_max=3, post_max=3, pre_avg=10, post_avg=10, delta=delta, wait=8)
    if not len(pk):
        return hits
    ref = {c: np.percentile([f[max(0, p - 2):p + 3].max() for p in pk], 95) + 1e-9 for c, f in fl.items()}
    for p in pk:
        t = float(librosa.frames_to_time(p + 1, sr=SR, hop_length=256))
        for c, f in fl.items():
            if f[max(0, p - 2):p + 3].max() / ref[c] >= thr:
                hits.append((t, c))
    return hits


def drums_aimt(y, probe, beats, downbeats):
    with tempfile.TemporaryDirectory() as td:
        w = os.path.join(td, 'd.wav')
        g = os.path.join(td, 'g.txt')
        sf.write(w, y / (np.max(np.abs(y)) + 1e-9) * 0.9, SR, subtype='PCM_16')
        with open(g, 'w') as f:
            f.write('beats: ' + ' '.join(f'{t:.6f}' for t in beats) + '\ndownbeats: ' + ' '.join(f'{t:.6f}' for t in downbeats) + '\n')
        out = subprocess.run([probe, w, g], capture_output=True, text=True, check=True).stdout.splitlines()
    head = json.loads(out[0])
    return [(json.loads(l)['onset_s'], CLASS[json.loads(l)['pitch']]) for l in out[1:]], head['ok']


def drum_f1(hits, truth, lat=0.0, win=0.05):
    ref = [(n['on'], CLASS.get(n['pitch'])) for n in truth['notes'] if n['track'] == 'drum']
    scored = [r for r in ref if r[1]]
    other = np.array([t for t, c in ref if c is None])
    hits = [(t - lat, c) for t, c in hits]
    kept = []
    for t, c in hits:
        near_scored = any(abs(t - r) <= win for r, _ in scored)
        near_other = len(other) and np.min(np.abs(other - t)) <= win
        if near_other and not near_scored:
            continue
        kept.append((t, c))
    tp, offs = 0, []
    for cls in ('kick', 'snare', 'hat'):
        r = np.array([t for t, c in scored if c == cls])
        e = np.array([t for t, c in kept if c == cls])
        if len(r) and len(e):
            m = mir_eval.util.match_events(r, e, win)
            tp += len(m)
            offs += [e[j] - r[i] for i, j in m]
    p = tp / len(kept) if kept else 0.0
    rc = tp / len(scored) if scored else 0.0
    return (2 * p * rc / (p + rc) if p + rc else 0.0), offs


# ---------- pitched ----------
_BP = {}


def bp_output(y):
    from basic_pitch import ICASSP_2022_MODEL_PATH
    from basic_pitch.inference import Model, run_inference
    if 'm' not in _BP:
        _BP['m'] = Model(ICASSP_2022_MODEL_PATH)
    with tempfile.TemporaryDirectory() as td:
        w = os.path.join(td, 'x.wav')
        sf.write(w, y / (np.max(np.abs(y)) + 1e-9) * 0.9, SR, subtype='PCM_16')
        return run_inference(w, _BP['m'])


def bp_notes(out, onset, frame, fmax=None):
    from basic_pitch.note_creation import model_output_to_notes
    _, ev = model_output_to_notes(out, onset, frame, max_freq=fmax, include_pitch_bends=False)
    return [(s, e, int(p)) for s, e, p, *_ in ev]


def pyin_bass(y):
    f0, vf, _ = librosa.pyin(y, fmin=30.0, fmax=300.0, sr=SR, frame_length=2048, hop_length=256)
    t = librosa.times_like(f0, sr=SR, hop_length=256)
    ons = set(librosa.onset.onset_detect(y=y, sr=SR, hop_length=256, backtrack=True).tolist())
    notes, cur = [], None
    for i, (f, v) in enumerate(zip(f0, vf)):
        p = int(round(librosa.hz_to_midi(f))) if v and np.isfinite(f) else None
        if cur and (p != cur[2] or i in ons):
            if t[i] - cur[0] >= 0.06:
                notes.append((cur[0], t[i], cur[2]))
            cur = None
        if p is not None and cur is None:
            cur = [t[i], None, p]
    if cur and t[-1] - cur[0] >= 0.06:
        notes.append((cur[0], t[-1], cur[2]))
    return notes


def note_f1(est, truth, track, lat=0.0):
    ref = [n for n in truth['notes'] if n['track'] == track]
    ri = np.array([[n['on'], max(n['off'], n['on'] + 0.01)] for n in ref])
    rp = np.array([librosa.midi_to_hz(n['pitch']) for n in ref])
    if not est:
        return 0.0, []
    ei = np.array([[max(0.0, s - lat), max(0.01, max(e, s + 0.01) - lat)] for s, e, _ in est])
    ep = np.array([librosa.midi_to_hz(p) for *_, p in est])
    _, _, f, _ = mir_eval.transcription.precision_recall_f1_overlap(ri, rp, ei, ep, onset_tolerance=0.05, offset_ratio=None)
    m = mir_eval.transcription.match_notes(ri, rp, ei, ep, onset_tolerance=0.1, offset_ratio=None)
    return float(f), [ei[j, 0] + lat - ri[i, 0] for i, j in m]


# ---------- run ----------
def load(d):
    lat_b = json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'results_p2v4_dev.json')))['latency_s']
    dbcfg = json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'results_downbeat_dev.json')))['chosen']
    out = []
    for name in json.load(open(os.path.join(d, 'index.json'))):
        truth = json.load(open(os.path.join(d, name + '.json')))
        mix, _, stems = load_mix(d, name)
        g = beat_prior.genre_of(name)
        _, b = beat_prior.track(mix, SR, g, lat_b)
        db, _ = downbeat.detect(mix, SR, b, g, **{k: v for k, v in dbcfg.items() if v is not None})
        out.append({'name': name, 'truth': truth, 'mix': mix, 'stems': dict(zip(('drum', 'bass', 'chord'), stems)),
                    'beats': b, 'downbeats': db})
    return out


def best(grid_rows):
    return max(range(len(grid_rows)), key=lambda i: (round(grid_rows[i]['worst'], 9), round(grid_rows[i]['mean'], 9), -i))


def main():
    mode, d, outp, probe = sys.argv[1:5]
    songs = load(d)
    res = {'mode': mode, 'set': d}
    if mode == 'ext':
        res['sep_dir'] = sys.argv[6]
    if mode == 'dev':
        # 1. separation params: worst song of min(drum, bass) SI-SDR improvement
        g = []
        for cfg in GRID_SEP:
            v = []
            for s in songs:
                sep = separate(s['mix'], **cfg)
                v.append(min(si_sdr(sep[k], s['stems'][k]) - si_sdr(s['mix'], s['stems'][k]) for k in ('drum', 'bass')))
            g.append({'cfg': cfg, 'worst': min(v), 'mean': float(np.mean(v))})
        sep_cfg = g[best(g)]['cfg']
        res['grid_sep'] = g
        for s in songs:
            s['sep'] = separate(s['mix'], **sep_cfg)
        # 2. in-house drum delta and latency on separated drums
        g = []
        for cfg in GRID_DRUM:
            hs = [drums_inhouse(s['sep']['drum'], cfg['delta'], cfg.get('thr')) for s in songs]
            offs = sum((drum_f1(h, s['truth'], 0.0, 0.1)[1] for h, s in zip(hs, songs)), [])
            lat = float(np.median(offs)) if offs else 0.0
            v = [drum_f1(h, s['truth'], lat)[0] for h, s in zip(hs, songs)]
            g.append({'cfg': dict(cfg, latency_s=lat), 'worst': min(v), 'mean': float(np.mean(v))})
        drum_cfg = g[best(g)]['cfg']
        res['grid_drum'] = g
        # 3. aimt latency (no tuning of aimt itself)
        offs = []
        for s in songs:
            h, _ = drums_aimt(s['sep']['drum'], probe, s['beats'], s['downbeats'])
            offs += drum_f1(h, s['truth'], 0.0, 0.1)[1]
        aimt_lat = float(np.median(offs)) if offs else 0.0
        # 4. Basic Pitch thresholds for bass on separated bass
        outs = [bp_output(s['sep']['bass']) for s in songs]
        g = []
        for cfg in GRID_BP:
            ns = [bp_notes(o, cfg['onset'], cfg['frame']) for o in outs]
            offs = sum((note_f1(n, s['truth'], 'bass')[1] for n, s in zip(ns, songs)), [])
            lat = float(np.median(offs)) if offs else 0.0
            v = [note_f1(n, s['truth'], 'bass', lat)[0] for n, s in zip(ns, songs)]
            g.append({'cfg': dict(cfg, latency_s=lat), 'worst': min(v), 'mean': float(np.mean(v))})
        bp_cfg = g[best(g)]['cfg']
        res['grid_bp'] = g
        offs = sum((note_f1(pyin_bass(s['sep']['bass']), s['truth'], 'bass')[1] for s in songs), [])
        pyin_lat = float(np.median(offs)) if offs else 0.0
        frozen = {'sep': sep_cfg, 'drum_inhouse': drum_cfg, 'aimt_latency_s': aimt_lat, 'bp_bass': bp_cfg,
                  'pyin_latency_s': pyin_lat}
        res['chosen'] = frozen
    else:
        frozen = json.load(open(sys.argv[5]))['chosen']
        res['frozen'] = frozen
        for s in songs:
            if mode == 'ext':
                n = len(s['mix'])
                ys = [librosa.load(os.path.join(sys.argv[6], f"{s['name']}.{k}.wav"), sr=SR, mono=True)[0]
                      for k in ('drum', 'bass', 'chord')]
                s['sep'] = {k: np.pad(y, (0, max(0, n - len(y))))[:n] for k, y in zip(('drum', 'bass', 'chord'), ys)}
            else:
                s['sep'] = separate(s['mix'], **frozen['sep'])
    rows = []
    dc, bc = frozen['drum_inhouse'], frozen['bp_bass']
    for s in songs:
        t = s['truth']
        r = {'name': s['name']}
        for k in ('drum', 'bass', 'chord'):
            r[f'sisdr_imp_{k}'] = si_sdr(s['sep'][k], s['stems'][k]) - si_sdr(s['mix'], s['stems'][k])
        for src in ('sep', 'stems'):
            y = s[src]
            r[f'drum_inhouse_{src}'] = drum_f1(drums_inhouse(y['drum'], dc['delta'], dc.get('thr')), t, dc['latency_s'])[0]
            h, ok = drums_aimt(y['drum'], probe, s['beats'], s['downbeats'])
            r[f'drum_aimt_{src}'] = drum_f1(h, t, frozen['aimt_latency_s'])[0] if ok else 0.0
            r[f'bass_bp_{src}'] = note_f1(bp_notes(bp_output(y['bass']), bc['onset'], bc['frame']), t, 'bass', bc['latency_s'])[0]
            r[f'bass_pyin_{src}'] = note_f1(pyin_bass(y['bass']), t, 'bass', frozen['pyin_latency_s'])[0]
            r[f'chord_bp_{src}'] = note_f1(bp_notes(bp_output(y['chord']), bc['onset'], bc['frame']), t, 'chord', bc['latency_s'])[0]
        rows.append(r)
        print(r, flush=True)
    res['songs'] = rows
    res['floors'] = FL
    res['sep'] = {k: float(np.mean([r[f'sisdr_imp_{k}'] for r in rows])) for k in ('drum', 'bass', 'chord')}
    res['sep']['pass'] = res['sep']['drum'] >= FL['sep_db'] and res['sep']['bass'] >= FL['sep_db']
    for k in ('drum_inhouse_sep', 'drum_aimt_sep', 'drum_inhouse_stems', 'drum_aimt_stems'):
        res[k] = floors(rows, k, FL['drum_mean'], FL['drum_song'], FL['drum_genre'])
    for k in ('bass_bp_sep', 'bass_pyin_sep', 'bass_bp_stems', 'bass_pyin_stems'):
        res[k] = floors(rows, k, FL['bass_mean'], FL['bass_song'], FL['bass_genre'])
    for k in ('chord_bp_sep', 'chord_bp_stems'):
        res[k] = {'mean': float(np.mean([r[k] for r in rows])), 'worst_song': min(r[k] for r in rows)}
    json.dump(res, open(outp, 'w'), indent=1)
    print(json.dumps({k: v for k, v in res.items() if k not in ('songs',) and not k.startswith('grid')}, indent=1))


if __name__ == '__main__':
    main()
