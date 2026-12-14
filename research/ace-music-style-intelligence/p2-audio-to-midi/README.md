# P2 — Audio → clean MIDI: synthetic test set and Provider #0 baselines

Research prototype, not product code. Design and thresholds: `docs/research/ace-music-style-intelligence/PHASE2_TEST_DESIGN.md` → P2.
Results: `docs/research/ace-music-style-intelligence/results/P2_BASELINES.md`. License survey: `PHASE2_P2_CANDIDATE_SURVEY.md`.

- `make_testset.py`: builds 6 songs (Bolero, Slow Rock, Rumba × 2 tempos, 8 bars each) from the P3 ground-truth
  templates re-voiced over a chord progression; writes per-stem MIDI with exact microtiming and ground-truth JSON
  (notes, beats, downbeats, chords). Audio rendered with FluidSynth (LGPL, separate program) and the FluidR3_GM
  soundfont (MIT, Debian package `fluid-soundfont-gm` 3.1-5.3). Audio is not committed; regenerate it:
  `python3 -I make_testset.py OUT_DIR /path/FluidR3_GM.sf2`
- `baselines.py`: Provider #0 using only OK-licensed parts (librosa 0.11.0, ISC): beat tracking and in-house chroma
  template chord recognition. `python3 -I baselines.py OUT_DIR results_p2_dev.json` (held-out: `results_p2_heldout.json`)

This set is the **development** set. Any algorithm change made while looking at it must be confirmed on a held-out
set generated with different progressions and tempi before a result is called VERIFIED.
