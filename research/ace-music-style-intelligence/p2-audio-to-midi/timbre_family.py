"""D-4 v3: instrument family of the chord part (AUDIO_TO_STYLE_V2_PLAN.md, v3 addendum, a214dc5).
Training data is rendered here, never taken from the test songs: short seeded phrases of GM programs (guitar 24-27,
piano 0-5, strings 48, organ 16) in random keys, tempi and voicings, mixed with a random drum and bass phrase, then
passed through the same frozen separation as the pipeline so the classifier sees separated chord-part stems.
Audio is rendered with FluidSynth (separate program) and FluidR3_GM; nothing rendered is committed.
  python3 -I timbre_family.py render OUT_DIR SOUNDFONT [N_PER_PROGRAM] [SEED]
The shipped timbre_model.json is trained on two renders (seed 7 and seed 11, 12 phrases per program each), C 0.2.
"""
import json
import os
import subprocess
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
FAMILY = {24: 'guitar', 25: 'guitar', 26: 'guitar', 27: 'guitar',
          0: 'piano', 1: 'piano', 2: 'piano', 4: 'piano', 5: 'piano',
          48: 'strings', 16: 'organ'}
PPQ = 480


def _midi(path, tracks, bpm):
    import mido
    mf = mido.MidiFile(ticks_per_beat=PPQ)
    for ch, prog, notes in tracks:
        tr = mido.MidiTrack()
        mf.tracks.append(tr)
        tr.append(mido.MetaMessage('set_tempo', tempo=int(60e6 / bpm), time=0))
        if ch != 9:
            tr.append(mido.Message('program_change', channel=ch, program=prog, time=0))
        evs = []
        for t, d, p, v in notes:
            evs.append((t, 1, p, v))
            evs.append((t + d, 0, p, 0))
        evs.sort(key=lambda e: (e[0], e[1]))
        now = 0
        for t, on, p, v in evs:
            tr.append(mido.Message('note_on' if on else 'note_off', channel=ch, note=p, velocity=v, time=t - now))
            now = t
    mf.save(path)


def phrase(rng, bars=4):
    """Chord part, bass and drums for one random 4/4 phrase."""
    root = int(rng.integers(0, 12))
    qual = [0, 4, 7, 11] if rng.random() < 0.5 else [0, 3, 7, 10]
    base = 48 + root
    style = rng.choice(['block', 'arp', 'offbeat'])
    chord = []
    for b in range(bars):
        r = base + [0, 5, 7, 0][b % 4]
        tones = [r + q for q in qual]
        for s in range(0, 16, 2 if style == 'arp' else 4):
            t = (b * 16 + s) * PPQ // 4
            if style == 'offbeat' and s % 8 == 0:
                continue
            v = int(rng.integers(60, 110))
            if style == 'arp':
                chord.append((t, PPQ // 2 - 10, tones[(s // 2) % 4] + 12, v))
            else:
                chord += [(t, PPQ - 20, p, v) for p in tones]
    bass = [((b * 16 + s) * PPQ // 4, PPQ - 20, 36 + root + [0, 5, 7, 0][b % 4] + (7 if s == 8 else 0), 90)
            for b in range(bars) for s in (0, 8)]
    kit = rng.choice([[36, 38, 42], [36, 37, 70], [36, 63, 75]])
    drum = [((b * 16 + s) * PPQ // 4, 60, kit[0 if s in (0, 8) else 1 if s in (4, 12) else 2], 90)
            for b in range(bars) for s in range(0, 16, 2)]
    return chord, bass, drum


def render(out, sf2, n_per=12, seed=7):
    """Renders n_per phrases per program; writes OUT/index.json [{name, program, family, bpm}]."""
    rng = np.random.default_rng(seed)
    os.makedirs(out, exist_ok=True)
    idx = []
    for prog in sorted(FAMILY):
        for i in range(n_per):
            bpm = float(rng.integers(60, 131))
            chord, bass, drum = phrase(rng)
            name = 'p%03d_%02d' % (prog, i)
            for part, ch, pg, notes in (('chord', 2, prog, chord), ('bass', 1, int(rng.choice([32, 33, 34])), bass),
                                        ('drum', 9, 0, drum)):
                mid = os.path.join(out, f'{name}.{part}.mid')
                _midi(mid, [(ch, pg, notes)], bpm)
                subprocess.run(['fluidsynth', '-ni', '-q', '-g', '0.6', '-r', '44100', '-F',
                                os.path.join(out, f'{name}.{part}.wav'), sf2, mid], check=True,
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            idx.append({'name': name, 'program': prog, 'family': FAMILY[prog], 'bpm': bpm})
    json.dump(idx, open(os.path.join(out, 'index.json'), 'w'), indent=0)
    return idx


def features(y, sr):
    """Timbre statistics of a stem over its loud frames: MFCC 1-19 mean and std, spectral contrast mean, centroid
    mean and std. Found after held-out #10: the input's 16-bit rounding flipped the class through the top contrast
    band (near-silent in rendered audio, so ruled by the noise floor) and spectral flatness (spread ~2e-4). Both are
    gone, and a fixed -70 dB noise floor is added to the peak-normalised stem before the analysis."""
    import librosa
    y = np.asarray(y, float)
    y = y / (np.max(np.abs(y)) + 1e-9)
    y = y + np.random.default_rng(0).normal(0.0, 10 ** (-70 / 20), len(y))   # fixed -70 dB floor: near-silent bands
    S = np.abs(librosa.stft(y, n_fft=2048, hop_length=512))
    rms = librosa.feature.rms(S=S)[0]
    keep = rms > 0.1 * (rms.max() + 1e-9)
    if keep.sum() < 5:
        keep[:] = True
    mf = librosa.feature.mfcc(S=librosa.power_to_db(librosa.feature.melspectrogram(S=S ** 2, sr=sr)), n_mfcc=20)[1:]
    con = librosa.feature.spectral_contrast(S=S, sr=sr)
    cen = librosa.feature.spectral_centroid(S=S, sr=sr)[0] / 4000.0
    parts = [mf[:, keep].mean(1), mf[:, keep].std(1), con[:-1, keep].mean(1),
             [cen[keep].mean(), cen[keep].std()]]
    return np.concatenate([np.asarray(p, float) for p in parts])


class Model:
    def __init__(self, kind='logreg', classes=('guitar', 'piano', 'strings', 'organ'), C=0.2):
        self.kind, self.classes, self.C = kind, list(classes), C

    def fit(self, X, y):
        X = np.asarray(X)
        self.mu, self.sd = X.mean(0), np.maximum(X.std(0), 1e-3 * np.abs(X.mean(0)) + 1e-6)
        Z = (X - self.mu) / self.sd
        if self.kind == 'centroid':
            self.c = {k: Z[np.array(y) == k].mean(0) for k in self.classes}
        else:
            from sklearn.linear_model import LogisticRegression
            self.m = LogisticRegression(max_iter=4000, C=self.C).fit(Z, y)
        return self

    def predict(self, X):
        Z = (np.asarray(X) - self.mu) / self.sd
        if self.kind == 'centroid':
            return [min(self.c, key=lambda k: float(np.sum((z - self.c[k]) ** 2))) for z in Z]
        return list(self.m.predict(Z))

    def to_json(self):
        d = {'kind': self.kind, 'classes': self.classes, 'mu': self.mu.tolist(), 'sd': self.sd.tolist()}
        if self.kind == 'centroid':
            d['c'] = {k: v.tolist() for k, v in self.c.items()}
        else:
            d['coef'] = self.m.coef_.tolist()
            d['intercept'] = self.m.intercept_.tolist()
            d['m_classes'] = list(self.m.classes_)
        return d

    @staticmethod
    def from_json(d):
        m = Model(d['kind'], d['classes'])
        m.mu, m.sd = np.array(d['mu']), np.array(d['sd'])
        if m.kind == 'centroid':
            m.c = {k: np.array(v) for k, v in d['c'].items()}
        else:
            class _L:
                pass
            m.m = _L()
            W, b, cl = np.array(d['coef']), np.array(d['intercept']), d['m_classes']

            def pred(Z):
                s = Z @ W.T + b
                if s.ndim == 2 and s.shape[1] == 1:
                    return [cl[1] if v > 0 else cl[0] for v in s[:, 0]]
                return [cl[i] for i in np.argmax(s, 1)]
            m.m.predict = pred
        return m


if __name__ == '__main__':
    if sys.argv[1] == 'render':
        render(sys.argv[2], sys.argv[3], int(sys.argv[4]) if len(sys.argv) > 4 else 12,
               int(sys.argv[5]) if len(sys.argv) > 5 else 7)
