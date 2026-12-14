"""Chord Provider #0 v2 (in-house, librosa ISC for CQT only): beat-synchronous treble chroma (>= C3) template match,
plus bass chroma (< C3) as root evidence, decoded with Viterbi over beats with a penalty for changing chord.
Parameters below were chosen on the development set and are frozen before the held-out run."""
import librosa
import numpy as np

NAMES = ['C', 'C#', 'D', 'Eb', 'E', 'F', 'F#', 'G', 'Ab', 'A', 'Bb', 'B']
BASS_W = 0.0        # bass-root evidence: hurt on the dev set (kick energy, bass on the 5th), disabled
CHANGE_COST = 0.05  # frozen 2026-12-14 from a 3x4 grid on the dev set, before the held-out run
# v2 vocabulary: major/minor triads. v3 adds 7ths and the diminished triad, each reduced to major/minor by theory:
# 7 and maj7 -> maj, m7 -> min, dim on r -> major on r-4 (a diminished triad is a dominant 7th without its root,
# e.g. F#-A-C = D7 without D). Chosen from theory on 2026-12-14, not tuned on any test set.
QUALITIES = {'v2': (('maj', (0, 4, 7)), ('min', (0, 3, 7))),
             'v3': (('maj', (0, 4, 7)), ('min', (0, 3, 7)), ('7', (0, 4, 7, 10)), ('m7', (0, 3, 7, 10)),
                    ('maj7', (0, 4, 7, 11)), ('dim', (0, 3, 6)))}
VERSION = 'v2'


def _reduce(r, q):
    if q == 'dim':
        return NAMES[(r - 4) % 12] + ':maj'
    return NAMES[r] + (':min' if q in ('min', 'm7') else ':maj')


def _vocab(version):
    labels, tpl, roots = [], [], []
    for r in range(12):
        for q, ivs in QUALITIES[version]:
            v = np.zeros(12)
            v[[(r + i) % 12 for i in ivs]] = 1
            labels.append(_reduce(r, q))
            tpl.append(v / np.linalg.norm(v))
            roots.append(r)
    return labels, np.array(tpl), roots


def _chroma_from_cqt(C, midi_lo):
    ch = np.zeros((12, C.shape[1]))
    for i in range(C.shape[0]):
        ch[(midi_lo + i) % 12] += C[i]
    return ch


def recognize(y, sr, beat_times, version=None):
    LABELS, TPL, ROOTS = _vocab(version or VERSION)
    hop = 512
    lo = 28                                        # E1
    C = np.abs(librosa.cqt(y, sr=sr, hop_length=hop, fmin=librosa.midi_to_hz(lo), n_bins=72, bins_per_octave=12))
    C = np.log1p(10 * C)
    bass = _chroma_from_cqt(C[:20], lo)            # E1..B2
    treb = _chroma_from_cqt(C[20:], lo + 20)       # C3 and up
    frames = librosa.time_to_frames(beat_times, sr=sr, hop_length=hop)
    bs = librosa.util.sync(bass, frames, aggregate=np.mean)
    ts = librosa.util.sync(treb, frames, aggregate=np.mean)
    n = ts.shape[1]
    score = np.zeros((n, len(LABELS)))
    for k in range(n):
        t = ts[:, k] / (np.linalg.norm(ts[:, k]) + 1e-9)
        b = bs[:, k] / (bs[:, k].max() + 1e-9)
        score[k] = TPL @ t + BASS_W * b[ROOTS]
    acc = score[0].copy()
    back = np.zeros((n, len(LABELS)), dtype=int)
    for k in range(1, n):
        stay = acc
        best = acc.max() - CHANGE_COST
        back[k] = np.where(stay >= best, np.arange(len(LABELS)), acc.argmax())
        acc = np.maximum(stay, best) + score[k]
    path = [int(acc.argmax())]
    for k in range(n - 1, 0, -1):
        path.append(back[k][path[-1]])
    path.reverse()
    edges = np.concatenate([[0.0], beat_times, [len(y) / sr]])
    return [(edges[k], edges[k + 1], LABELS[path[k]]) for k in range(n)]
