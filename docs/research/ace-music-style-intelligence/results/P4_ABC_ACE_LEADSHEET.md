# P4 — ABC from ACE and lead sheet → Style backing (2026-12-14)

Protocol: [PHASE2_TEST_DESIGN.md](../PHASE2_TEST_DESIGN.md) → "P4", committed in 88e2697 before any code.
ACE itself was not run: its weights are on a host this session cannot reach, there is no GPU, and the licence is on
COMMERCIAL HOLD. What was tested is the licence-clean path around it.

## Part A — the P1 converter on ACE's documented score layout: PASS (21/21)
Corpus: the fixture quoted in PHASE0_ACE_MUSIC_AUDIT.md §3.2 plus 20 synthetic tunes in that layout
(`p1-abc-to-midi/make_ace_corpus.py`, seed 20261214; 4/4, 3/4, 6/8, 12/8; 16 keys; Z/Zn rests; ties across bar
lines; mid-bar chord changes; 6 tunes with 13 `w:` lines). Results `p1-abc-to-midi/results_p4_ace_layout.json`.

| Check | Floor | Result |
|---|---|---|
| Notes (voice, pitch, onset, duration) | 100% | **996 / 996**, 0 extra |
| Chord symbols | 100% | **135 / 135** |
| Bad bars | 0 | **0** |
| `w:` lines with `lyrics='ignore'` | located warning each, no text kept | **13 / 13**, no lyric text kept |
| `w:` lines by default | located error | yes, in all 6 tunes |
| P1 results unchanged | 803/803, 216/216, 10/10, 150/150 | unchanged |

First run (`results_p4_ace_layout_run1.json`): 4 tunes failed only the bar check, because a `Zn` multi-bar rest was
counted as one bar of n bars. Fixed in the converter (a `Zn` bar now counts as n bars); notes were already right.

## A defect in P1 found by Part B (fixed)
The converter wrote the MIDI time signature from the reduced meter fraction: 4/4 became 1/1, 12/8 became 3/2, 6/8 became
3/4. Notes and chords were right, and the P1 floors did not check the time signature, so P1 passed with it. Before the
fix 5/30 P1 tunes had the right time signature; after it 30/30, and 21/21 ACE-layout tunes (now reported in Part A as an
added check, not a frozen floor). P1's frozen results are unchanged.

## Part B — lead sheet → Style backing: PASS
`p4-leadsheet-backing/backing.py`, checks `backing_check.py`, results `results_backing.json`. Every 4/4 tune with Bolero and
Rumba, every 12/8 tune with Slow Rock (P3 generator, seed 1): 24 renders, **24 / 24 pass** all four checks: melody notes
equal the conversion shifted by exactly the 2-bar intro; every bass and chord-part note follows the declared rule for
the chord sounding at its onset; no bass or chord-part note across a chord change; every tune bar on a backing bar
start and tempo = `Q:`. 3/4 and 6/8: **6 / 6 refused** with a message naming the meter.
Test the test: 5/5 faults caught (wrong chord at one bar, note across a change, melody shifted one tick, slash bass
ignored, refused meter accepted). The corpus has a slash chord only in a refused 6/8 tune, so the slash check uses a
small 4/4 tune written in the checker; that tune itself passes.
Two demo lead sheets written for this test (`demo/`, 16 bars each, 4/4 and 12/8 with a slash chord and a mid-bar
change) also pass all checks; their renders are in the project files, folder `aiarranger-leadsheet`.

## Part C — after ACE: header guard and bar pairing: PASS (synthetic tunes)
Protocol fixed first (PHASE2_TEST_DESIGN.md, Part C, commit 2848d47). `backing.py --adapt` adds a header guard and bar
pairing behind a switch; checks `pair_check.py`, corpus `make_pair_corpus.py` (seed 20261215), results
`results_pair.json`. The request tempo in every render is the score's `Q:` + 10 %, so the tempo rule is exercised.
- Renders: the 4 Part A 6/8 tunes and 6 new 6/8 tunes with Slow Rock (as 12/8), 6 new 2/4 tunes with Bolero and
  Rumba (as 4/4): **22 / 22 pass** melody, rules, chord changes and (4') tune bar k on a backing bar start for even k
  and its exact middle for odd k, tempo = render tempo. 5 tunes have an odd bar count and get the padding bar.
- Guard table: **12 / 12** cases decide as fixed (4 accept, 4 pair, 4 refuse, key and tempo notes).
- Test the test: **4 / 4** faults caught (odd bar on a bar start, padding dropped, guard pairing 4/4 into 12/8, tempo
  left at the score's `Q:`).
- Part B unchanged with the switch off: `results_backing.json` byte-identical, 24/24 + 6/6.
- Not claimed: real ACE scores (they stay on the Owner's Mac; running Part C on them is a later Mac step). Sound UNVERIFIED.

## Limits
- How it sounds is **UNVERIFIED** until the Owner listens. GM soundfont, placeholder instruments.
- The form is fixed (Intro1, Var2 verse, Var3 chorus, Fill1, End1); no Var choice by melody density, no Break.
- Chord vocabulary: 9 → 7 and add9 → maj (extensions dropped, declared). 3/4 and 6/8 have no genre in the first slice.
- The ABC layout is taken from ACE's documented fixture; no real ACE output was read.
- Author-run only; independent review PENDING.
