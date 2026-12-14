"""Downbeat detection on a tracked beat grid (P2, Priority 2). librosa (ISC) and numpy (BSD) only, in-house logic.

The meter is not estimated: it comes from the genre (4 beats per bar for Bolero and Rumba in 4/4, and for Slow Rock in
12/8 counted in dotted quarters). Each beat gets two cues:
  low   - onset strength in the low band (< 200 Hz): bass notes and kick tend to start the bar;
  harm  - harmonic change: cosine distance between the mean treble chroma of the beats before and after it, since
          chords in these styles change on the bar line.
Methods:
  global  - one bar phase for the whole song: the phase whose beats score highest on w_low*low + w_harm*harm.
  viterbi - bar position per beat by Viterbi; position k -> k+1 (mod meter) unless a jump (cost `jump`) re-phases,
            so one inserted or dropped beat does not shift every later downbeat.
Both report a confidence: the margin between the best and the second-best phase, in units of the score's spread."""
import librosa
import numpy as np

BEATS_PER_BAR = {'bolero': 4, 'slow_rock': 4, 'rumba': 4}
SR = 22050
HOP = 512


def _z(x):
    x = np.asarray(x, float)
    s = x.std()
    return (x - x.mean()) / s if s > 1e-9 else x * 0.0


def cues(y, sr, beats, ctx=2):
    """Per-beat low-band onset and harmonic-change cues, z-scored within the song."""
    S = np.abs(librosa.stft(y, n_fft=2048, hop_length=HOP))
    freqs = librosa.fft_frequencies(sr=sr, n_fft=2048)
    low = S[freqs < 200]
    flux = np.maximum(0.0, np.diff(np.log1p(low), axis=1)).sum(axis=0)
    flux = np.concatenate([[0.0], flux])
    frames = librosa.time_to_frames(beats, sr=sr, hop_length=HOP)
    w = max(1, int(round(0.05 * sr / HOP)))
    lowc = [flux[max(0, f - w):f + w + 1].max() if f < len(flux) else 0.0 for f in frames]
    C = librosa.feature.chroma_cqt(y=y, sr=sr, hop_length=HOP, fmin=librosa.midi_to_hz(52), n_octaves=4)
    edges = np.concatenate([frames, [C.shape[1]]])
    seg = np.array([C[:, a:max(a + 1, b)].mean(axis=1) for a, b in zip(edges[:-1], edges[1:])])
    harm = []
    for i in range(len(beats)):
        a = seg[max(0, i - ctx):i].mean(axis=0) if i > 0 else None
        b = seg[i:i + ctx].mean(axis=0)
        if a is None:
            harm.append(0.0)
            continue
        harm.append(1.0 - float(a @ b / (np.linalg.norm(a) * np.linalg.norm(b) + 1e-9)))
    return _z(lowc), _z(harm)


def detect(y, sr, beats, genre, method='global', w_low=1.0, w_harm=1.0, jump=4.0):
    beats = np.asarray(beats)
    m = BEATS_PER_BAR[genre]
    if len(beats) < m:
        return np.array([]), 0.0
    lo, ha = cues(y, sr, beats)
    score = w_low * lo + w_harm * ha
    phase_scores = np.array([score[p::m].mean() for p in range(m)])
    order = np.sort(phase_scores)[::-1]
    conf = float((order[0] - order[1]) / (score.std() + 1e-9))
    if method == 'global':
        p = int(np.argmax(phase_scores))
        return beats[p::m], conf
    # Viterbi over bar position 0..m-1 (0 = downbeat); emission favours a high score at position 0.
    n = len(beats)
    emit = np.zeros((n, m))
    emit[:, 0] = score
    emit[:, 1:] = (-score / (m - 1))[:, None]
    dp = np.full((n, m), -np.inf)
    bp = np.zeros((n, m), int)
    dp[0] = emit[0]
    for i in range(1, n):
        for k in range(m):
            prev_k = (k - 1) % m
            cand = dp[i - 1] - jump
            cand[prev_k] = dp[i - 1, prev_k]
            j = int(np.argmax(cand))
            dp[i, k] = cand[j] + emit[i, k]
            bp[i, k] = j
    k = int(np.argmax(dp[-1]))
    path = [k]
    for i in range(n - 1, 0, -1):
        k = bp[i, k]
        path.append(k)
    path = path[::-1]
    return beats[[i for i, k in enumerate(path) if k == 0]], conf
