# Pa5X test Style (Owner decision D-1): a Style file the Pa5X can read

Status: rules fixed before the build (2026-12-16, 18a5657). Software checks PASS; Pa5X import (K-6) is the Owner's step.

## Which file, and why
The only Pa5X Style format with a public Korg description is the **Style as SMF separated by Markers**, loaded in
Style Edit > Menu > Import/Export > Import SMF (docs/exporters/pa5x-format-evidence.md §1). The product already writes
it (`src/exporters/korg/korg_style_smf.{h,cpp}`, `korg::validate` / `write` / `parse`). The native `.stg`/KST container
has no public description, real files carry Korg SysEx whose meaning is unknown (L2 R-7), and no native file from this
repo has ever been loaded on a Pa5X. So the first test file is the documented one: the Pa5X turns it into its own
native Style when the Owner imports and saves it. That saved Style, read back read-only on the Owner's Mac like the
L2 files, is then ground truth for a native `.stg` writer later.

Nothing is written to the Pa5X by Duet. The Owner imports the file himself. NATIVE_SOUND_WRITE_HOLD, NF-12A, NF-12B,
NF-13 and Hardware Acceptance are unchanged. No product code changes: the research tool compiles the product's
`korg_style_smf.cpp` as it is.

## Content (D-4)
Three Styles from the P3 generator (seed 1): Bolero 4/4, Slow Rock 12/8, Rumba 4/4. Patterns on the C major 7
reference chord. Variation 1-4 are 4 measures (the generator's 2-bar phrase, played twice), Intro 1 and Ending 1 are
2 measures, Fill 1-4 are 1 measure. Tracks: Bass (MIDI ch 9), Drum (ch 10), Acc1 chords (ch 12). Break is left out
(its marker form `br` has no Korg example; the product does not export it either). No sound numbers are written
(no verified Pa5X sound table in the repo): the Owner picks the sounds after import.

## Acceptance rules (fixed before the build)
- **K-1 product validator:** `korg::validate` returns no error for each file; `korg::write` succeeds.
- **K-2 independent read-back:** `korg::parse` of the written bytes succeeds with no notes, and
  `korg::compareStyles(written, read)` reports 0 differences.
- **K-3 layout:** markers exactly `i1cv1 v1cv1 v2cv1 v3cv1 v4cv1 f1cv1 f2cv1 f3cv1 f4cv1 e1cv1`; each element starts
  with its time signature; lengths are whole bars: Variations 4, Intro 2, Fill 1, Ending 2 bars; SMF format 0.
- **K-4 content checks (separate reader, mido):** only channels 9, 10, 12; no note at or past an element end; no
  same-pitch overlap on a channel; no note 0-11 on Bass/Acc1 (would import as a chord event); every Variation has
  notes on all three tracks; Drum notes do not change between the generator and the file (pitch, order).
- **K-5 the gate is live:** 4 broken copies (uppercase marker, missing time signature, note past the element end,
  note 5 on Bass) are each refused by `korg::validate`.
- **K-6 (Owner, on the Pa5X):** Import SMF accepts each file; Variation 1-4, Intro 1, Fill 1-4 and Ending 1 appear;
  after Key/Chord C Maj7 and Chord Table CV1, Variation 1-4 play and loop at 4 bars; bass and chords follow C, Am,
  G7; Slow Rock shows 12/8 with no extra measure. Then save as a User Style and Export SMF for the round trip
  (pa5x-hardware-validation.md §6). K-1..K-5 are software only and do not show that a Pa5X accepts the file; K-6 does.

PASS for the software part = K-1..K-5 on all three files. A failure is reported, not worked around.

---

## Results (2026-12-16, cloud, author-run)
Tool: `research/ace-music-style-intelligence/pa5x-smf/` (`run.sh`, `make_pa5x_smf.py`, `pa5x_smf_tool.cpp`,
`check.py`), product `korg_style_smf.cpp` compiled unchanged. Results: `pa5x-smf/results_pa5x_smf.json`.

| File | Meter | Tempo (quarter BPM) | Bytes | Notes Var1/2/3/4 | K-1 | K-2 | K-3/K-4 |
|---|---|---|---|---|---|---|---|
| bolero_s1 | 4/4 | 77 | 5 138 | 56/92/112/136 | pass | pass | pass |
| slow_rock_s1 | 12/8 | 103 | 10 260 | 124/224/252/288 | pass | pass | pass |
| rumba_s1 | 4/4 | 107 | 7 284 | 66/130/182/250 | pass | pass | pass |

K-5: 4/4 broken copies refused (uppercase marker, missing time signature, note past the element end, note 5 on Bass).
The checker itself was shown to fail on a changed drum list and a wrong Variation length. Two runs give byte-identical
files (sha256 bolero `1fe04e30…`, slow rock `d5651fd4…`, rumba `d2465abc…`).

Extra check, added after the rules (not a rule change): the product's own offline validator `aiarranger-smf-validate`
(KSV-001..020) on each file. First build: 0 FAIL, 2 WARN (KSV-015 no tick-0 CC7/CC11, KSV-019 no Bank/PC). The
exporter now writes CC7 (Bass/Drum 100, Acc1 90) and CC11 127 at tick 0 of each track in each element; K-1..K-5 re-run
PASS; KSV: 0 FAIL, 1 WARN (KSV-019, expected: no sound numbers by design, the Owner picks sounds).
**Software part PASS.** K-6 (Pa5X import and playback) is the Owner's step: files and a Vietnamese loading guide are in
the project folder `aiarranger-pa5x-test/` (not in the repo, like other `.mid` outputs).

Generator change: `style_gen.generate(genre, seed, var_bars=2)`; `var_bars` 4 repeats the 2-bar phrase. Default output
is unchanged (15 Styles x 20 seeds compared, generate() and fixture() identical).
Not verified: whether the Pa5X accepts the files, how they sound with Pa5X sounds, PPQN 384 on import (the product
default is the source PPQN), and the Pa5X default Key/Chord after Initialize.

## Owner correction (2026-12-16 21:35 VN) and native `.stg` files
Owner: "File style của pa5x là .stg korg pa5x có thể đọc trực tiếp file style .stg". So the main test files are now
native `.stg`, written by the product's `buildStructuralStg` (research `phase1-native/out/stg_roundtrip`, unchanged
product writer), from the same three Styles (`style_gen.fixture`, Var 4 bars, plus Break). Checks (L1 only): canonical
validation, research strict preflight, writer, `validateNativeStg` strict, research decoder: 3/3 pass, decoded
fixture equal to the input 3/3. sha256 bolero `0c3390aa…`, slow rock `b22de45f…`, rumba `20b1eba9…`
(71 326 / 76 556 / 73 457 bytes). The SMF files stay as a fallback.
Holds: NATIVE_SOUND_WRITE_HOLD is not hit (GM-bank selections, no user bank). Not written, so unknown on the Pa5X:
Korg SysEx and ~800 XML items that real files carry (L2 R-7, R-2), Style-level ChordFollow (R-3; Known masks are refused
until verified), per-track NTT/NTR/KeyRange. Sound numbers 121/0/33, 121/0/0, 120/0/0 are not verified on a Pa5X.
Internal Style name is always "Synthetic". Whether the Pa5X loads these files is exactly what the Owner's test answers.
