# P1 — ABC → MIDI (deterministic, no ACE): results

Status: **VERIFIED against the pre-set P1 thresholds on synthetic data** (author-run; independent review still owed).
Date 2026-12-14. Environment: Claude Code cloud, Linux, Python 3.13, 4 vCPU, no GPU. Code:
`research/ace-music-style-intelligence/p1-abc-to-midi/` on branch `research/ace-music-style-intelligence`.

## Thresholds (fixed in PHASE2_TEST_DESIGN.md before the run) and results

| Check | Threshold | Result |
|---|---|---|
| Notes vs ground truth (pitch, onset, duration), 30 tunes | 100% | **803 / 803**, 0 extra |
| Chord symbols → chord events (text + realized chord track) | 100% of supported vocabulary | **216 / 216** |
| Malformed ABC → located error, no crash | 100%, 0 crashes | **10 / 10 located, 0 crashes** |
| Test the tests (mutants caught) | all | **150 / 150** |

Corpus coverage: meters 3/4, 4/4, 6/8, 12/8; 8 keys incl. flats/sharps and minor; inline key changes (6 tunes);
`|: :|` repeats (10 tunes); ties across bar lines; triplets; rests; explicit accidentals; 14 chord-symbol types incl.
slash chords (`D/F#`), `maj7`, `dim`, `sus4`.

## First run found three converter bugs (fixed, then re-run)
Recorded because the thresholds did their job; thresholds were not changed.
1. Ties written as a separate `-` token were not carried into the next bar (47 notes split in two). Fixed.
2. `A/0` crashed with ZeroDivisionError instead of a located error. Fixed.
3. Bad `K:` and bad chord symbols gave errors without line/column. Fixed.
Also added: `%%` directives (e.g. `%%MIDI program`) now produce a warning instead of being dropped silently.

## Reference oracle: abc2midi 4.88 (GPL, external program, not a pass/fail gate)
- Default mode (accidental applies to the same letter **and octave** for the rest of the bar): 778 / 803 melody notes agree.
- With the converter's `propagate='pitch'` option (accidental applies to the letter in **every octave**, abc2midi's
  behaviour): 803 / 805 agree. The 2 remaining differences are a tied note whose accidental abc2midi carries across
  the bar line.
- **Finding:** ABC accidental propagation is ambiguous between tools. Any ABC from ACE (or elsewhere) must be checked for
  which convention it assumes before its notes can be trusted. This is now a measured item in LOCAL_ACE_BRIEF L2.

## What ABC can and cannot carry (documented limits, by test)
| Feature | Converter behaviour |
|---|---|
| Multiple voices (`V:`) | Supported, one MIDI track per voice (3-voice test passes) |
| Chord symbols | Supported; written as text events and as a block-chord "Chords" track (channel 16) |
| Dynamics (`!p!`, `!f!`) | Rejected with a located error (unsupported) |
| Articulation / staccato (`.c`), decorations, grace notes | Rejected with a located error |
| Instrument / program (`%%MIDI program`) | Warning, ignored; no instrument mapping in ABC core syntax |
| Lyrics (`w:`), voice overlay (`&`) | Rejected with a located error |
| Drums / percussion | Not represented in ABC core syntax |

Conclusion for capability C: a deterministic, license-clean ABC→MIDI path works and does not need ACE. ABC gives a
lead sheet (melody, chord symbols, meter, key, tempo), not a multitrack arrangement: no drums, dynamics, articulation or
instrument assignment. Turning a lead sheet into Style tracks is P3's job, not ABC's.

Correction 2026-12-14 (found in P4): the MIDI time signature was written from the reduced meter (4/4 as 1/1, 12/8 as 3/2,
6/8 as 3/4); 5/30 tunes were right. Fixed; 30/30 now. The floors above did not check it and are unchanged. See
[P4 results](P4_ABC_ACE_LEADSHEET.md).

Correction 2026-12-15 (found on real ACE output, E-25/E-26): the bar check compared every bar with the last meter read,
so a tune that changes meter (inline `[M:]` or an `M:` line) was flagged wrongly. Each bar is now checked against the
meter in force for it; test `p1-abc-to-midi/test_inline_meter.py`. Results above unchanged. MIDI time-signature events
for a meter change inside a tune are still not written (header meter only).

Not claimed: anything about ACE output quality (that is the local Mac track), or anything about Pa5X.
