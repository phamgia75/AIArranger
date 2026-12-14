"""Beat tracking with the genre tempo range prior of ADR-P2-1 (no oracle tempo). librosa (ISC) only."""
import librosa
import numpy as np
import scipy.stats

RANGES = {'bolero': (55, 95), 'slow_rock': (45, 85), 'rumba': (85, 135)}   # ADR-P2-1, fixed before the run


def genre_of(name):
    return 'slow_rock' if name.startswith('slow_rock') else name.split('_')[0]


def track(y, sr, genre, latency_s=0.0):
    lo, hi = RANGES[genre]
    oenv = librosa.onset.onset_strength(y=y, sr=sr)
    tempo = float(librosa.feature.tempo(onset_envelope=oenv, sr=sr, prior=scipy.stats.uniform(lo, hi - lo))[0])
    _, bt = librosa.beat.beat_track(onset_envelope=oenv, sr=sr, bpm=tempo, units='time')
    return tempo, np.asarray(bt) - latency_s
