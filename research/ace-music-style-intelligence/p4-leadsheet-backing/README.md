# P4 — lead sheet (ABC) → Style backing

Research prototype for the ACE Music & Style Intelligence mission. Offline MIDI render only: not the realtime engine,
not product code, not linked into the build. Protocol: `docs/research/ace-music-style-intelligence/PHASE2_TEST_DESIGN.md`
→ P4. Results: `docs/research/ace-music-style-intelligence/results/P4_ABC_ACE_LEADSHEET.md`.

- `backing.py`: reads a tune with the P1 converter (ACE layout supported, lyrics ignored), plans Intro1 / Var2 (verse) /
  Var3 (chorus) / Fill1 / End1 from the P3 generator, re-voices bass and chord parts per chord symbol, writes a MIDI file.
  `python3 -I backing.py tune.abc bolero out.mid`
- `backing_check.py`: the Part B checks on the ACE-layout corpus. Needs `mido` (MIT) to read the MIDI back.
  `python3 -I backing_check.py ../p1-abc-to-midi/ace_corpus <out dir>` → `results_backing.json`
- `demo/`: two short lead sheets written for this test (4/4 and 12/8) used for the listening renders.
