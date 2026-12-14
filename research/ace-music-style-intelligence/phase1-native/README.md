# Phase 1 native harness (L1, synthetic)

Research-only. Writes synthetic Styles with the repo's own `.stg` writer, checks them with the repo's validator, reads
them back with a research decoder, and compares. Changes nothing in `src/`, `include/`, `apps/`, CMake or tests.
No Pa5X action; NATIVE_SOUND_WRITE_HOLD untouched.

- `stg_decode.{h,cpp}` — `.stg` → `CanonicalStyle` decoder (uses the repo's header-only `roottree` and `stgxml`).
  Fails closed on anything ambiguous (same-pitch overlap, unmatched note-off, missing Loop/Tempo).
- `make_fixtures.py` — golden fixtures from the P3 genre templates (Bolero, Slow Rock, Rumba): Intro1, Var1 (4 bars), Var2, Fill1, End1.
- `harness.cpp` — golden + 500 seeded random styles, tempo probe, overlap probe, 10 000 byte mutations,
  12 semantic mutants, information-loss audit.
- `run.sh <build dir> [asan]` — builds and runs; output is `results_phase1.json`.

Spec and findings: `docs/research/ace-music-style-intelligence/PHASE1_STG_STRUCTURE_SPEC.md`.
Results: `docs/research/ace-music-style-intelligence/results/PHASE1_HARNESS.md`.
