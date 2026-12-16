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
