# P3 groundwork — pattern extraction, normalization, re-voicing: results

Status: **VERIFIED (author-run; review pending), updated 2026-12-14 — see the update at the end.** Originally three of the four P3 checks were VERIFIED against the pre-set thresholds on synthetic data
(author-run, independent review still owed). Element mapping + Phase 1 L1 validation is **NOT RUN**: it needs the
Phase 1 golden harness first, and Pa5X element conventions are still UNKNOWN (U-items in PHASE1_TEST_DESIGN).
Date 2026-12-14, Claude Code cloud, Python 3.13. Code: `research/ace-music-style-intelligence/p3-style-pattern/`.

## Setup
- Sources: Bolero Việt Nam (4/4, 72 BPM, over A minor), Slow Rock (12/8, 99 quarter-BPM, over G major), Rumba
  (4/4, 104 BPM, 3-2 son clave, over D7). Each is a 4-bar drum + bass + chord sketch written for testing (not
  transcribed from any recording or Korg data) with built-in microtiming (laid-back backbeat, pushed congas).
- Performance: 8 repetitions with timing jitter N(0, 4 ms) clipped at ±10 ms, velocity ±6, duration ±5%.
- Extraction: loops of 1, 2 and 4 bars from bar 1; median timing, velocity and duration per (track, pitch, grid slot).
- Re-voicing: every loop rendered for 12 roots × maj/min/7 = 36 chords. Rules: drums never transposed; bass and
  chord notes keep their chord role (R/3/5/7, or a fixed offset from R for approach notes), a 7 on a triad becomes R;
  bass kept in E1–G3, chord track in E3–G5, nearest to the source register. Reference chord is a parameter (the Korg
  CMaj7 convention is not assumed).

## Thresholds (fixed in PHASE2_TEST_DESIGN.md before the run) and results
| Check | Threshold | Result (worst case over 9 loops) |
|---|---|---|
| Loopability: no hung note, no new wrap gap > 1/16 | 100% | **9 / 9** |
| Re-voicing rule compliance (range, role, chord tones, drums fixed, timing untouched) | 100% | **324 / 324 renders** |
| Groove: onset error vs ground truth | ≤ 5 ms mean, ≤ 15 ms max | **1.49 ms mean, 5.33 ms max** |
| Velocity correlation vs ground truth | ≥ 0.95 | **0.980** |
| Test the tests (injected faults caught) | all | **90 / 90** |

The mutation run found one bug in the checks themselves: velocity correlation divided by zero when all velocities
were equal. Fixed (correlation 0, so the check fails); thresholds unchanged.

## Robustness probe (not a gate; worst case over the 3 genres, 4-bar loop)
| Timing spread of source | 1 rep | 2 reps | 4 reps | 8 reps |
|---|---|---|---|---|
| sd 4 ms | 3.3 / 10.0 ms | 2.5 / 9.0 | 1.9 / 7.1 | 1.4 / 4.8 |
| sd 10 ms | 8.1 / 25.0 | 5.9 / 19.6 | 4.7 / 18.5 | 3.7 / 12.5 |
| sd 20 ms | 16.3 / 40.0 | 11.1 / 40.0 | 8.5 / 27.3 | 6.5 / 21.3 |
(mean / max onset error.) Velocity correlation stays ≥ 0.95 from 2 repetitions up.

**Finding for P2 → P3:** the groove thresholds hold only when the onsets that reach P3 vary by about 10 ms or less
and the pattern repeats about 8 times. That sets a requirement on P2: its onset timing error on clean MIDI needs to stay
around 10 ms or better, or the source needs more repetitions. Above about 20 ms the thresholds cannot be met.

## Other findings
- A 1-bar Rumba loop passes every check yet breaks the 2-bar son clave. Loop length must respect the clave period;
  this needs a genre rule, not a generic check. Recorded as a P3 rule to add.
- The fixed rule "7 on a triad becomes R" is a design choice. Korg's own chord-table behaviour is UNKNOWN (U-items)
  and must not be inferred from other Korg lines.

Not claimed: anything about Pa5X import or playback (L2/L3), or anything about real recordings.

## Update 2026-12-14: element mapping run
Element mapping now VERIFIED (author-run) through the Phase 1 harness: 15/15 elements L1-valid, groove kept through `.stg` (worst 4.89 ms max, corr ≥ 0.978). Detail: [PHASE1_HARNESS.md](PHASE1_HARNESS.md#p3-element-mapping--native-stg-added-2026-12-14-thresholds-fixed-in-phase2_test_designmd-first-commit-cbe4e44).
