# Phase 1 native harness (L1, synthetic)

Research-only. Writes synthetic Styles with the repo's own `.stg` writer, checks them with the repo's validator, reads
them back with a research decoder, and compares. Changes nothing in `src/`, `include/`, `apps/`, CMake or tests.
No Pa5X action; NATIVE_SOUND_WRITE_HOLD untouched.

- `stg_decode.{h,cpp}` — `.stg` → `CanonicalStyle` decoder (uses the repo's header-only `roottree` and `stgxml`).
  Pairs re-struck notes first-in first-out (real Pa5X files have them, L2); fails closed on unmatched note-off,
  missing Loop/Tempo. Reads the per-track parameters written by `track_params`.
- `make_fixtures.py` — golden fixtures from the P3 genre templates (Bolero, Slow Rock, Rumba): Intro1, Var1 (4 bars), Var2, Fill1, End1.
- `harness.cpp` — golden + 500 seeded random styles, tempo probe, overlap probe, 10 000 byte mutations,
  12 semantic mutants, information-loss audit.
- `track_params.{h,cpp}` — writes per-track PadClip parameters (NTT, NTR, key range, wrap, retrigger, opt-in CV1
  ORIGINAL_CHORD) where L2 found them in real files; refuses what it cannot write. `track_params_test.cpp` checks it;
  output `results_track_params.json`.
- `l2_inspect.py` — read-only structural survey of real `.stg` files, run by the Owner on his own machine.
- `run.sh <build dir> [asan]` — builds and runs; output is `results_phase1.json`.

Spec and findings: `docs/research/ace-music-style-intelligence/PHASE1_STG_STRUCTURE_SPEC.md`.
Results: `docs/research/ace-music-style-intelligence/results/PHASE1_HARNESS.md`.
