# Pa5X test Style (Owner decision D-1): a Style file the Pa5X can read

Status: rules fixed before the build (2026-12-16). Results are added below the line once the build runs.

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
