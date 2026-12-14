# P1 — ABC → MIDI prototype (no ACE)

Research prototype for the ACE Music & Style Intelligence mission. Not product code; nothing here is linked into
the AIArranger build. Design and thresholds: `docs/research/ace-music-style-intelligence/PHASE2_TEST_DESIGN.md` → P1.
Results: `docs/research/ace-music-style-intelligence/results/P1_ABC_TO_MIDI.md`.

- `abc2smf.py` — in-house ABC subset → Standard MIDI File (format 1, PPQ 480). Standard library only.
- `make_corpus.py` — deterministic synthetic corpus (seed 20261214): 30 tunes with ground-truth JSON, 10 malformed files.
- `evaluate.py` — scores the converter against ground truth; compares melody notes with `abc2midi` as a reference oracle.
- `mutation_check.py` — "test the tests": every perturbed output must be caught.

Run (Python ≥ 3.11; `mido` (MIT) is used only by the evaluation to read MIDI; `abc2midi` optional, oracle only):

```
python3 -I make_corpus.py corpus
python3 -I evaluate.py corpus results_p1.json
python3 -I mutation_check.py corpus
python3 -I abc2smf.py tune.abc tune.mid
```

abc2midi (abcMIDI) is GPL: it is called as a separate program for comparison only and must never be bundled or linked.
