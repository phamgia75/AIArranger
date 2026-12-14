# P2 — synthetic test set and Provider #0 baselines: first results

Status: **PARTIAL.** Harness built; beat tracking meets its threshold only with a tempo hint; chord recognition is
**below** its threshold. Separation, note/drum transcription and downbeat are **NOT RUN** yet.
Date 2026-12-14, Claude Code cloud (CPU). Code: `research/ace-music-style-intelligence/p2-audio-to-midi/`.

## Test set (development set)
6 songs: Bolero Việt Nam (72, 83 BPM), Slow Rock 12/8 (99, 114 quarter-BPM), Rumba (104, 120 BPM), 8 bars each, drums +
bass + chord stems, built from the P3 ground-truth templates re-voiced over a genre progression (e.g. Bolero
Am Am Dm Dm E7 E7 Am Am). Ground truth is exact (generated, not annotated). Rendered with FluidSynth + FluidR3_GM
(MIT soundfont). Harness calibration: the first drum onsets detected in the rendered drum stem sit a median **+10 ms**
after the MIDI times (soundfont attack + detector latency). This matters for the ≲10 ms timing requirement that P3
puts on P2, and must be calibrated before any onset-timing claim.

## Results vs thresholds (fixed in PHASE2_TEST_DESIGN.md before the run)
| Check | Threshold | Result | Verdict |
|---|---|---|---|
| Beat F-measure (±70 ms), librosa with tempo hint | ≥ 0.90 | mean 0.981, worst 0.968 | meets (with hint) |
| Beat F-measure, no tempo hint | ≥ 0.90 | mean 0.927, **worst 0.660** (Bolero 72: double tempo) | **fails** on 1/6 |
| Chord majmin, mix, estimated beats | ≥ 0.75 | **0.741** | **fails** |
| Chord majmin, mix, true beats | ≥ 0.75 | 0.750 | borderline |
| Chord majmin, bass + chord stems only, true beats | (diagnostic) | 0.798 | — |
| Downbeat F, separation SI-SDR, note F1, drum F1 | see design | NOT RUN | — |

Per genre (mix, estimated beats): Slow Rock 0.90 / 0.90, Rumba 0.84 / 0.74, **Bolero 0.50 / 0.57**.

## Diagnosis (author's reading)
- Bolero fails because the per-beat decision hears beats 3–4 of an A-minor bar as E major: the bass plays the 5th
  (E) there and the arpeggio stresses E, whose harmonics add G# and B. A per-beat template matcher has no notion that
  the chord usually lasts the bar. Expected fixes, in order: decide on bar or half-bar windows, temporal smoothing
  (HMM/Viterbi with a stay prior), and weighting the bass note as root evidence.
- The no-hint beat failure is the usual tempo-octave error on a slow ballad (72 BPM read as 144). Bolero tempo
  range (60–90) can be given as a prior because the user picks the genre/style family; to be decided in design.

## Method note
These six songs are now the development set. Fixes chosen by looking at them must be confirmed on a held-out set
(different progressions, tempi and voicings) before a VERIFIED claim. Thresholds are not changed.
