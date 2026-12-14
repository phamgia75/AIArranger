# P3 groundwork — Style pattern extraction, normalization and re-voicing

Research prototype for the ACE Music & Style Intelligence mission. Not product code, not linked into the build.
Design and thresholds: `docs/research/ace-music-style-intelligence/PHASE2_TEST_DESIGN.md` → P3.
Results: `docs/research/ace-music-style-intelligence/results/P3_GROUNDWORK.md`.

- `genres.py`: synthetic 4-bar ground-truth sources (Bolero Việt Nam, Slow Rock, Rumba) and a seeded humanized performance.
- `p3.py`: quantize-free loop extraction (median over repetitions), chord-relative normalization, re-voicing to any
  chord with declared track rules, and the checks (loopability, rule compliance, groove).
- `run_p3.py`: runs 3 genres × loop lengths 1/2/4 bars × 36 target chords. `python3 -I run_p3.py results_p3.json`
- `mutation_check.py`: 90 injected faults, all of which must be caught. `python3 -I mutation_check.py`

Standard library only. Element mapping to Pa5X Style elements and L1 validation are not part of this step.

## AI Style Generator, provider #0 (Priority 3)
- `style_gen.py`: seeded genre grammar that writes a whole Style (Intro1, Var1-4, Fill1-4, Break, End1) with chord roles,
  and its writer fixture (PPQ 384).
- `style_gen_check.py`: the protocol checks on 3 genres x seeds 1-5, through the repo writer.
  `python3 -I style_gen_check.py ../phase1-native/out/stg_roundtrip <out dir>` → `results_style_gen.json`
- `render_listen.py`: MIDI listening render through a chord progression (needs pretty_midi).
Results: `docs/research/ace-music-style-intelligence/results/P3_STYLE_GEN.md`.
