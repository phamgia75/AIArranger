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

## Update 2026-12-14: chord Provider #0 v2 and held-out check
v2 (`chords_v2.py`): treble chroma (≥ C3) template match + Viterbi over beats with a change penalty. Two parameters
were picked on a 3 × 4 grid on the dev set (bass-root weight 0, change cost 0.05), then **frozen before** a held-out
set was generated: same three genres, new progressions (Bolero in E minor, Slow Rock in D, Rumba in G minor) and new
tempi (×0.9 and ×1.25). The held-out set reuses the same drum/bass/chord patterns, so it is still optimistic.

| Chord majmin, mix, estimated beats | Dev set (6) | Held-out (6) |
|---|---|---|
| v1 per-beat templates | 0.741 | 0.747 |
| v2 smoothed (frozen) | 0.940 | **0.815** (meets ≥ 0.75 on the mean) |
| v2 worst song | 0.84 (Bolero) | **0.61 (Rumba 130)** |

| Beat F (±70 ms) | Dev | Held-out |
|---|---|---|
| librosa with tempo hint | 0.981 | 0.981 (worst 0.968) |
| librosa, no hint | 0.927 (worst 0.660) | **0.778 (worst 0.405)** |

Reading:
- v2 fixes Bolero (0.50 → 0.81 on held-out) but makes Rumba worse than v1 on held-out (0.89 → 0.61–0.68).
  The dev-to-held-out drop (0.94 → 0.81) is the overfitting the held-out split was there to expose. Chords stay
  **PARTIAL**: the mean passes, but a per-genre floor is not met and the cause of the Rumba regression is not yet
  understood.
- Beat tracking without a tempo prior is not usable for these genres (tempo-octave errors on 3 of 12 songs).
  A genre tempo prior is needed; since the user chooses the style family, this is a reasonable input, but it is a
  design decision to record in an ADR.
- Bass-root evidence made results worse in this simple form (kick-drum energy and bass playing the 5th). A bass
  line from P2 transcription, not raw low-band chroma, is the better root signal; to test once transcription runs.
Next: diagnose the Rumba regression, then a per-genre floor in the design (proposed: each genre ≥ 0.70) to be fixed
**before** the next run; do not tune further against the held-out set.

### Rumba regression: diagnosis (looked at once on held-out Rumba 130; no parameter changed)
- The Rumba montuno voices D7 mostly as F#–A–C, without the root D. With only major/minor templates, v2 reads it as
  F# minor and the smoothing then holds that wrong label for the whole bar; v1 jumped between A minor and D major
  and was right about half the time by chance.
- The beat tracker also started one beat late (first beat at 0.98 s instead of 0.0 s) on this song.
- So the failure is a missing-vocabulary problem (rootless 7th voicings), not a smoothing problem. Planned v3, from
  theory not from tuning: add dom7 / min7 / maj7 / dim templates (scored, then reduced to majmin) and take the root
  from the transcribed bass line once P2 transcription exists. v3 must be judged on a **new** held-out set
  (held-out #2), since held-out #1 has now been looked at.

### Chord v3 attempt and held-out #2 (2026-12-14)
Held-out #2 was generated after held-out #1 was looked at (Bolero in D minor, Slow Rock in A, Rumba in C minor,
tempi ×0.95 and ×1.1). v2 was frozen before held-out #2 existed, so v2's held-out #2 score is a clean check.

| Chord majmin, mix, estimated beats | Dev | Held-out #1 | Held-out #2 |
|---|---|---|---|
| v1 per-beat triads | 0.741 | 0.747 | 0.766 |
| v2 smoothed triads (frozen) | 0.940 | 0.815 | **0.929** (worst 0.78, Bolero 68) |
| v3 + 7th/dim templates | 0.331 | 0.441 | 0.412 |

- **v2 meets the ≥ 0.75 threshold on both held-out sets** (0.815 and 0.929). The weak spot is a Rumba progression
  with a rootless D7 voicing (held-out #1, 0.61–0.68).
- **v3 failed** and is not adopted. Cause: the chroma is log-compressed, so every pitch class carries some energy,
  and 4-note templates then out-score 3-note templates under cosine similarity whatever is played (Am read as Fmaj7).
  The fix is to score by correlation (mean-centred chroma and templates) so template size does not matter. That
  would be v4, and it must be judged on a **new** held-out #3. Per the stop rules, it is not run in this session.
