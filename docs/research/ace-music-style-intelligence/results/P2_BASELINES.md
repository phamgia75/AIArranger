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


## Update 2026-12-14: tempo prior (ADR-P2-1), latency calibration, chord v4, held-out #3
Rules fixed first (PHASE2_TEST_DESIGN.md, commit 7b4d5d4); v4 and the prior tuned on dev only and frozen (fd6c76f);
held-out #3 generated after the freeze (new keys B min / F maj / E min, tempi ×0.85 and ×1.2).
Frozen from dev: latency 38.9 ms (median beat offset), v4 change cost 0.2
(dev grid {'0.01': 0.7452962913432635, '0.02': 0.8029467241998433, '0.05': 0.8654713775466569, '0.1': 0.8959594126709974, '0.2': 0.957342812731267, '0.4': 0.9360092997699452}).

| Held-out #3 song | Tempo est (beat unit) | Beat F | Chord v2 | Chord v4 |
|---|---|---|---|---|
| bolero_61 | 61.5 | 0.984 | 0.876 | 0.970 |
| bolero_86 | 86.1 | 0.984 | 0.937 | 1.000 |
| slow_rock_84 | 56.2 | 0.984 | 1.000 | 1.000 |
| slow_rock_119 | 78.3 | 0.984 | 0.998 | 0.998 |
| rumba_88 | 89.1 | 0.984 | 0.156 | 0.156 |
| rumba_125 | 123.0 | 0.984 | 0.127 | 0.127 |

- **Beat with genre prior, no oracle tempo: PASS** (mean 0.984, every song 0.984; the floor is 0.80).
  The tempo-octave failures of held-out #1 (worst 0.405 without a hint) are gone for these tempi.
- **Chord: FAIL on the per-genre floor.** v4 mean 0.708 (v2 0.682); Bolero improved
  0.906 → 0.985 and Slow Rock stays 0.999, but Rumba (E minor / B7) is 0.13-0.16 with both v2 and v4.
- Diagnosis (no tuning on held-out #3): on rumba_88 the chord stem alone scores 0.717, bass + chord 0.280, the full mix
  0.156. The bass part and the pitched congas leak into the treble chroma (drum-stem chroma peaks at C / C#) and pull
  every beat to C minor. The fault is the front end, not the chord vocabulary, so a further template change would not fix it.
- Not adopted for P2 yet: v4 replaces v2 only after it passes the floors. Next attempt changes the front end
  (harmonic/percussive separation and a bass register limit, both available in librosa, ISC), tuned on dev and judged
  once on a new held-out #4. No more template iterations on the current front end.


## Chord v5 front end and held-out #4 (2026-12-14)

Change: the treble chroma starts at E3 (MIDI 52) instead of C3 (48), so bass overtones in C3-D#3 no longer vote for the
chord; HPSS (harmonic/percussive separation) was the other candidate. Both were gridded on the dev set only
(`p2_v5_dev.py`, `results_p2v5_dev.json`; rule fixed before the grid: highest worst dev song, then highest mean).
Choice: no HPSS, treble from 52 (dev mean 0.983, worst 0.936; v4 at 48 was 0.957 / 0.876). Frozen in commit e706da8
together with the definition of held-out #4 (new keys, progressions, tempo scales 0.8 and 1.05); the set was generated
after the commit and judged once (`results_p2v5_heldout4.json`).

| Held-out #4 | Mean | Worst song | Bolero | Slow Rock | Rumba | Floors |
|---|---|---|---|---|---|---|
| chord v2 | 0.905 | 0.685 | 0.749 | 0.968 | 0.997 | FAIL |
| chord v4 | 0.863 | 0.622 | 0.623 | 0.968 | 0.997 | FAIL |
| chord v5 | 0.906 | 0.813 | 0.814 | 0.968 | 0.935 | PASS |
| beat (prior) | 0.979 | 0.968 | | | | PASS |

Diagnostic on held-out #3, which was already seen and so is not a test (`results_p2v5_heldout3_diagnostic.json`):
v5 mean 0.932, Rumba 0.156 → 1.000 and 0.127 → 0.815, Bolero 0.97-1.00 → 0.84-0.94.

Limits: 6 synthetic songs per set, one soundfont, three genres; Rumba on held-out #4 was easy for every version, so the
held-out evidence that v5 fixes the Rumba leak is the diagnostic, not the test. Slow Rock tempo is reported in dotted
quarters (52.7 = 79.2 quarter ÷ 1.5), as the prior intends. Status: chord v5 adopted as the P2 Provider #0 chord stage,
VERIFIED author-run on synthetic data; independent review PENDING.


## Downbeat and held-out #5 (2026-12-14)

Rule and floors fixed first (PHASE2_TEST_DESIGN.md "Downbeat protocol", commit ca70f6e): downbeat F 70 ms, mean ≥ 0.80,
every genre ≥ 0.80, every song ≥ 0.65; meter from the genre; choice on dev only by worst dev song, then mean.
Method (`downbeat.py`): on the latency-corrected beat grid, each beat gets a low-band onset cue (< 200 Hz) and a
harmonic-change cue (treble chroma before vs after); one bar phase per song, or a Viterbi bar position with a jump cost.
Dev grid (`results_downbeat_dev.json`, 20 configs): every config using the harmonic cue at weight ≥ the low cue scored
0.933 on every dev song; the low-band cue alone failed (worst 0.0: bass and kick do not mark the bar in these
patterns). Eight configs tied; the tie was broken by grid order, simplest first, a tie rule not written in advance:
**global phase, harmonic cue only**. Frozen in commit c59d857 with the definition of held-out #5 (new keys, progressions,
tempo scales 0.92 and 1.18); the set was generated after that commit and judged once.

| Held-out #5 | Mean | Worst song | Bolero | Slow Rock | Rumba | Floors |
|---|---|---|---|---|---|---|
| downbeat (global, harmonic) | 0.933 | 0.933 | 0.933 | 0.933 | 0.933 | PASS |
| beat (prior) | 0.981 | 0.968 | | | | PASS |
| chord v2 | 0.792 | 0.626 | 0.750 | 0.999 | 0.626 | FAIL |
| chord v4 | 0.833 | 0.626 | 0.873 | 0.999 | 0.626 | FAIL |
| chord v5 | 0.792 | 0.626 | 0.750 | 0.999 | 0.626 | FAIL |

- **Downbeat: PASS.** 0.933 everywhere is 7 of 8 downbeats with no false ones: the tracker never returns the beat at
  0.0 s, so the first downbeat is always missed. Every downbeat it does place is in the right bar phase.
- **Chord v5: FAIL on held-out #5** (`results_p2v5_heldout5.json`), after PASS on held-out #4. Seen without tuning:
  on Rumba in D minor every A7 bar (rootless voicing C#-E-G in the template) is read as C# minor; on Bolero in G minor
  the D7 bars drift to A major / F# minor. With the bass cut out of the treble chroma (the v5 change) a rootless
  dominant has no root to vote for it. v5's status goes from adopted to **PARTIAL**: two fresh sets, one PASS, one FAIL.
- Next for chords (not tuned on held-out #5): a bass-root cue from the low register combined with the treble chroma,
  chosen on dev plus the already-judged sets, judged once on a new held-out #6.


## Chord v6 and held-out #6 (2026-12-14)

Protocol fixed before any v6 run (PHASE2_TEST_DESIGN.md "Chord v6 protocol", commit 6333159), amended once before
held-out #6 existed (commit d79e8d3). Choice pool: dev + held-outs #1-#5 (36 songs, all already judged).
- First grid (bass-root cue × half-bar lock, `results_chord_v6_dev.json`): worst pool song stayed 0.626. Neither cue
  fixes the failure.
- Cause seen on the pool: the piano's 3rd harmonic of the chord's third (C# in A7) sounds G#, so C#-E-G# (C# minor)
  outscores A7. Second grid adds harmonic-aware templates (each chord note also votes for harmonics 2-5 with weights
  s, s², s³, s⁴), `results_chord_v6_dev2.json`, 24 configs.
- Choice by the rule: **s = 0.6, half-bar lock on, no bass cue**. Pool mean 0.999, worst 0.995 (v5 on the same pool:
  worst 0.626). Frozen in commit b93d5c5 with the definition of held-out #6 (new keys, progressions, tempo scales 0.87
  and 1.22). The set was generated after that commit and judged once.

| Held-out #6 | Mean | Worst song | Bolero | Slow Rock | Rumba | Floors |
|---|---|---|---|---|---|---|
| chord v6 | 0.895 | 0.812 | 0.997 | 0.875 | 0.812 | PASS |
| chord v5 | 0.883 | 0.715 | 0.935 | 0.999 | 0.716 | FAIL |
| downbeat | 0.933 | 0.933 | | | | PASS |
| beat (prior) | 0.984 | 0.984 | | | | PASS |

- **Chord v6: PASS on held-out #6** (`results_chord_v6_heldout6.json`). v6 replaces v5 as Provider #0 chords.
- Where it still errs (seen, not tuned): Slow Rock in E reads the G# minor bar as E major (iii read as I; they share two
  notes), costing 0.12 that v5 did not lose; Rumba in A minor reads the first half of each E7 bar as Ab major.
- Caution: v5 passed held-out #4 and then failed #5. One fresh PASS is evidence, not proof; every later P2 run on a new
  set re-reports chord v6 against the same floors.
