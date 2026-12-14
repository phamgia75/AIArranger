# Phase 1 L2: 12 real Pa5X Style files (Owner-run, 2026-12-14)

Status: VERIFIED as a structural read of the Owner's files on the Owner's Mac (`phase1-native/l2_inspect.py`,
af9a41b). Files never left the Mac; the repo holds only the aggregate
(`phase1-native/results_l2/L2_SUMMARY_AGGREGATE.json`). Not a Pa5X playback test (L3). Review PENDING.

## Headline

| Measure | Value |
|---|---|
| Files parsed with the Root-tree rules in `root_tree.h` | 12 / 12, no error |
| Var1 present | 12 / 12 (check S1 holds) |
| Files with a same-pitch overlap | 11 / 12, 89 tracks (Drum 23, Acc1 17, Acc5 13, Acc2 11, Acc3 8, Acc4 8, Perc 6) |
| SMF division | 384 in all 1 490 SMF leaves (matches the writer) |
| Node paths in real files that the writer never emits | 189 |
| XML elements or attributes the writer never emits | 808 |
| Writer paths not seen in real files | 76 (mostly KbdSet/Pad naming) |

Elements: Intro1, Var1-4, Fill1-2, End1-2 in 12/12; Intro2, CountIn, Fill3-4, Break, End3 in 11/12. Tracks per element:
mostly 6-8 (83 elements have 8).

## Findings

- **R-1 same-pitch overlap is normal Pa5X content.** So check S2 is a warning, not a refusal (PR 113 changed), and
  the research decoder must accept overlaps (pair note-offs first-in first-out) instead of refusing them (F-4).
- **R-2 track parameters live in each PadClip's `ClipDescription.xml` under `/CLIP/PARAMS`** (870 track clips):
  `NTT value` 0-3 (1: 429, 0: 239, 3: 146, 2: 56); `NTR value` 0/1; `KeyRange enabled` with `KeyLow` / `KeyHigh value`
  (MIDI notes, e.g. 21-108); `WrapAroundDegree value` 2-11; `ReTrigger mode` 1/2; `Tension enabled`;
  `ORIGINAL_CHORD/CV1..CV4` with `root` (C, E, Fs, A ...) and `chord` (Min7, Maj7, Min, Maj, Dom7, Sus2);
  `Pattern type` (Accompaniment, Drum, Bass, Guitar); `DrumMap`; guitar-only `Capo`, `StringLow/High`,
  `HumanizeGuitar`. The writer emits none of these: this is the encoding gap behind check S3.
- **R-3 chord following is Style-level, not track-level.** `/CLIP/PARAMS/ChordFollow value` sits in the StyleClip
  (`.stc`) `ClipDescription.xml`, values 262143 (6 files), 0 (3), 32767 (2), 14335 (1): a bitmask (262143 = 18 bits
  set). What each bit means is UNVERIFIED. The canonical model keeps `chordFollow` per track; that needs a decision
  before it can be written.
- **R-4 Style-level params the writer omits:** `Initial styleelement / variation`, `LimitKeyRange` per part,
  `<Part>Params trackroute`, `FillMode fill1..4`, `Sync`.
- **R-5 extra clip types inside elements:** `Chords.csc` (ChordClip, 24) and `Tempo.msc` (MetaEventsClip, 2); a
  Style-level `ChordSequence.scn` in 1 file; `SessionDescription` `NextClips` / `NextScenes`.
- **R-6 Loop encoding differs:** real PadClips mostly carry `Loop length` -1 (740) or 0 (376) and `number` 0 or -1;
  the writer always writes the element length. Meaning of -1 / 0 is UNVERIFIED (likely "use the scene length").
- **R-7 Korg SysEx is everywhere:** 11 286 `F0 42` messages (lengths 8, 9, 84, 87) in the SMFs, plus key-signature
  meta (FF59) in every SMF. `patchStgTemplate` (NF-12A) refuses unverified Korg SysEx, so real Pa5X files cannot be
  used as templates today. NF-12A is not changed here; this is input for the Owner.
- **R-8 scene time signature** carries `beatsubdivisions` (always 1), which the writer omits.

## What this drives (Priority 1)

1. Research decoder: accept same-pitch overlaps (R-1). Done: note-offs pair first-in first-out, research S2 is a
   warning. Harness overlap probe: 200/200 decode (was 0/200 refused); 180/200 re-write byte-identical; 0/200 give back
   the exact original durations, because one MIDI channel cannot say which re-struck note an off belongs to. Design
   negatives: 9/10 refused, the overlap case is accepted with a warning.
2. Research writer prototype for the per-track PadClip params in R-2, written only from Known canonical values,
   checked against the value ranges above, L1-validated; lifting check S3 field by field is a later product change.
3. R-3 decided by the Owner (14/12): Style level. Canonical schema 2 carries the mask (PR 114); writing it waits
   until a Pa5X test shows what the bits mean.
4. L3 on a Pa5X stays an Owner decision (Hardware Acceptance unchanged, NATIVE_SOUND_WRITE_HOLD unchanged).
