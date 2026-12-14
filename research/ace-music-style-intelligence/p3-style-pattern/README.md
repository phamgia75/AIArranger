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
