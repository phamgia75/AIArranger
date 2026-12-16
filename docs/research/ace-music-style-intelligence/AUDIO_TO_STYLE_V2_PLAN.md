# Audio-to-Style v2 (Owner decision D-4) — plan and rules, fixed before any build

Owner (2026-12-16): method open (per-track separation or generative re-creation); the measure is how close the Style
is to the original audio and its instruments; a Style has no chord progression: patterns on C maj7, 4/8/16/32 bars.

## What changes from v1 (E-21)
v1 transcribed one bar per song and failed on bass (separation) and drum loop F1 (0.54). v2 does not try to copy every
note. It rebuilds each part as a pattern on C maj7:
1. Frozen front end, reused: beat, downbeat, meter, tempo (E-19), chords v6 (E-20).
2. Section loop: the most repeated 4-bar window (bar-level self-similarity of drum-onset and chroma features); 8 bars
   when the 8-bar window repeats better. Var1 = that loop; Var2-4 = the next most distinct repeated windows, ordered by
   onset density.
3. Drums: onset classes (kick/snare/hat, HPSS or Spleeter drums) quantised to the meter grid, kept when present in at
   least half of the loop's repeats.
4. Bass and chords, re-created: rhythm from low-band and mid-band harmonic onsets; pitch as a chord role (root, 3rd,
   5th, 7th, approach) read against the chord of that bar, then written on C maj7 (P3 role normalisation). Bass pitch
   from transcription only where the role read is confident; else root/5th by rule.
5. Instruments: per part, a family label (e.g. nylon guitar, piano, strings, brass) from timbre features, written as a
   suggested sound family in a sheet. No sound numbers are written (no verified Pa5X table; NATIVE_SOUND_WRITE_HOLD
   untouched).
6. Output: native `.stg` through the product writer (as the D-1 files) and the SMF fallback.

## Measures and floors (synthetic sets with ground-truth MIDI; judged once on a new held-out set made after freezing)
- **Loop choice:** chosen window starts on a downbeat and lies inside one section of the truth: ≥ 5/6 songs.
- **Drum pattern F1** (class + grid position, loop vs truth loop at the same bars): mean ≥ 0.80, worst ≥ 0.65.
- **Bass rhythm F1** (onsets on the grid): mean ≥ 0.70. **Bass role accuracy** (root/3/5/7/other vs truth): ≥ 0.70.
- **Chord-part rhythm F1:** mean ≥ 0.60.
- **C maj7 normalisation:** every pitched note in the Style is a chord tone or a marked approach of C maj7: 100 %.
- **Instrument family:** top-1 family equals the truth program family: ≥ 4/6 parts (one soundfont, so weak evidence).
- **Writer:** 6/6 `.stg` pass the D-1 L1 checks; 6/6 SMF pass K-1..K-5.
Only the Owner can judge "sounds like the original" on real audio; these floors are the software part.
Real recordings stay on the Owner's Mac (no upload); a Mac step comes only after the synthetic floors pass.

## v3 addendum (2026-12-16, written after held-out #9 and before any v3 code)
v2 failed two floors on held-out #9 (E-30): drum F1 0.794 and instrument family 2/6. v3 changes only those two stages;
everything else in v2 stays frozen (b960860). Floors above are unchanged.
- **Dev pool:** the six dev songs plus held-out #1-#9 (60 songs). Those sets were already judged for other stages and
  never used to tune v3, so they serve as dev data now. Nothing is judged on them.
- **Drums:** a gate per class (thr and rel for kick, snare, hat) chosen on the dev pool by mean loop F1, ties to the
  higher worst-song F1. The onset picker and grid are unchanged.
- **Instrument family:** a small classifier (MFCC and spectral statistics, nearest centroid or logistic regression)
  trained only on short phrases rendered from GM programs with FluidSynth in keys and tempi drawn at random (seeded),
  never on the test songs: guitar family (24-27), piano family (0-5), plus strings (48) and organ (16) as distractors.
  Applied to the separated chord-part stem; classifier and features chosen on the dev pool.
- **Judging:** held-out #10 (new tonics, progressions and tempo scales, defined in the freeze commit and generated after
  it), judged once against all floors. If v3 fails again, the result is recorded and the family floor goes to the Owner
  as a scope question (suggested sound family only, not a measured claim).

## v3.1 addendum (2026-12-16, after held-out #10, before held-out #11 exists)
Only the timbre classifier changes (see results, "Found after judging"). Held-out #11 is judged once on all floors with
the standard run, and the instrument-family floor is also checked through the real-audio command on each mix saved as
16-bit WAV: v3.1 passes only if both give ≥ 4/6.
