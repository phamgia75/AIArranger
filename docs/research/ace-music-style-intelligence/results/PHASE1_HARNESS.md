# Phase 1 harness results — L1, synthetic only (2026-12-14)

Status: **PARTIAL.** Round trip and mutation checks pass; 3 of the 10 negative cases in PHASE1_TEST_DESIGN §3.3 are
written silently by the repo writer (they pass only with the research preflight prototype). L2/L3 NOT_TESTED.
Author-run; **independent review PENDING** (reviewer access needed). No src/ change, no Pa5X action, hold unchanged.

Code: `research/ace-music-style-intelligence/phase1-native/` (`run.sh <build dir> [asan]`). Raw output: `results_phase1.json`.
Built against main `0eb6d098` libraries (cloud, gcc, 4 vCPU). Clean under ASan + UBSan (`run.sh … asan`).

## Results
| Check | Result |
|---|---|
| Golden fixtures (P3 Bolero, Slow Rock, Rumba → Intro1, Var1, Var2, Fill1, End1) | built 3/3, validator OK 3/3, decoded = intent 3/3, byte-exact fixed point 3/3 |
| Seeded random styles (meters 2/4…12/8, 1-8 tracks, notes/CC/PB, 2-decimal tempos) | built 500/500, validator OK 500, decoded = intent 500, fixed point 500 |
| Semantic mutants (pitch, velocity, duration, tick, tempo ±1 and ±0.01, program, drop track/element/note, loop→one-shot, role) | detected 12/12 |
| Byte mutations of one file (flip, overwrite, delete, insert) | 10000 cases, no crash; validator rejected 8557, decoder rejected 7169; 96 accepted by both yet changed the music (F-3) |
| Tempo with more than 2 decimals | Stage tempo equals SMF tempo in 7/200 (F-1) |
| Same-pitch overlapping notes | writer writes 200/200; decoder refuses all 200 as ambiguous (F-4) |
| Design negatives §3.3 | rejected by repo 7/10; with research preflight 10/10 |
| Research preflight on accepted inputs | flagged 129/503, all for missing Var1 (random styles without Var1); no false S2/S3 flags |

## Design negatives (§3.3)
| Case | Verdict |
|---|---|
| user-bank sound | rejected (writer): native sound write hold |
| missing Var1 | WRITTEN SILENTLY; research preflight: S1 Var1 missing |
| same-key overlapping notes | WRITTEN SILENTLY; research preflight: S2 Var1 role 1: pitch 40 re-struck at tick 50 while sounding |
| element length 0 | rejected (canonical): invalid element meter, length, or CVs |
| tempo 2 BPM | rejected (canonical): invalid tempo, meter, or timebase |
| tempo 1200 BPM | rejected (canonical): invalid tempo, meter, or timebase |
| meter 4/3 | rejected (canonical): invalid element meter |
| meter 0/4 | rejected (canonical): invalid element meter |
| CV2 request | rejected (writer): native CV mapping unresolved |
| chord following requested | WRITTEN SILENTLY; research preflight: S3 Var1 role 1: chordFollow is set but cannot be written (NF-12A pending) |

## Information-loss audit (field set → written → decoded)
| Field | Verdict |
|---|---|
| identity | dropped silently |
| provenance | dropped silently |
| loopStart>0 | dropped silently |
| event channel | dropped silently |
| track chordFollow/NTR/limits | dropped silently |
| referenceRoot/Chord | dropped silently |
| Sustain kind | dropped silently |
| tempo 3 decimals | dropped silently |
| second CV | writer refuses: native CV mapping unresolved |
| user bank sound | writer refuses: native sound write hold |
| unknown sound selection | writer refuses: sound bank and program are unresolved |
| keyswitch | writer refuses: unsupported track event |
| CC0 in events | writer refuses: unsupported track event |

"dropped silently" means the writer accepted the style and the field did not survive; most are by design
(identity → "Synthetic", channel → 1). Track parameters (chordFollow/NTR/limits) are the risky ones: a caller can set
them and get a file without them and no warning.

## Findings (detail in PHASE1_STG_STRUCTURE_SPEC.md §6)
- F-1 tempo stored twice with different precision (Stage 2-decimal string vs SMF microseconds).
- F-2 validator accepts files with unmatched note-offs, missing PadClip Loop or missing Stage Tempo.
- F-3 no integrity check; 1 % of random byte edits change music undetected.
- F-4 same-pitch overlap cannot be represented; written silently, read back ambiguous.
- F-5 three §3.3 negatives (missing Var1, same-key overlap, chord following requested) are written silently.
  `strict_preflight.{h,cpp}` shows the three checks (S1-S3) that close them; adopting them means changing the
  product writer → Owner / product-team decision, not done here.

## What this does not show
Nothing about how a Pa5X reads these files. The writer is the repo's; the decoder is new research code written by
the same author as this report, so agreement between them is not independent evidence. Real Pa5X-saved files
(STAGE v2 r0, PadClip r3) are not covered and stay an Owner-local step.

## P3 element mapping → native `.stg` (added 2026-12-14, thresholds fixed in PHASE2_TEST_DESIGN.md first, commit cbe4e44)
Input: P3 extraction from the humanized performance (8 reps). Per genre one Style: Intro1, Var1 (4 bars), Var2,
Fill1, End1 → repo writer → `validateNativeStg` → research preflight → decode → scored against the template.
All 15 elements pass the pipeline and every threshold; injected faults in the scoring caught 18/18
(drop/add note, one onset +20 ms, pitch +1, flat velocities, all onsets +6 ms). Slow Rock needed 4 same-pitch note
ends shortened (one MIDI channel, see F-4). Script: `phase1-native/p3_to_stg.py`; raw: `results_p3_mapping.json`.

| Genre | Element | Notes matched | Mean ms | Max ms | Vel corr | Verdict |
|---|---|---|---|---|---|---|
| bolero | Intro1 | 48/48 | 1.191 | 4.0 | 0.982 | PASS |
| bolero | Var1 | 98/98 | 1.279 | 4.34 | 0.9802 | PASS |
| bolero | Var2 | 48/48 | 1.191 | 4.0 | 0.982 | PASS |
| bolero | Fill1 | 26/26 | 1.45 | 4.0 | 0.9784 | PASS |
| bolero | End1 | 24/24 | 1.06 | 4.0 | 0.9839 | PASS |
| slow_rock | Intro1 | 110/110 | 1.308 | 4.891 | 0.9922 | PASS |
| slow_rock | Var1 | 222/222 | 1.323 | 4.891 | 0.9916 | PASS |
| slow_rock | Var2 | 110/110 | 1.308 | 4.891 | 0.9922 | PASS |
| slow_rock | Fill1 | 57/57 | 1.211 | 4.578 | 0.9911 | PASS |
| slow_rock | End1 | 55/55 | 1.337 | 4.891 | 0.9926 | PASS |
| rumba | Intro1 | 62/62 | 1.164 | 4.507 | 0.9868 | PASS |
| rumba | Var1 | 123/123 | 1.259 | 4.507 | 0.9876 | PASS |
| rumba | Var2 | 62/62 | 1.164 | 4.507 | 0.9868 | PASS |
| rumba | Fill1 | 30/30 | 1.153 | 4.507 | 0.9915 | PASS |
| rumba | End1 | 32/32 | 1.081 | 4.507 | 0.9884 | PASS |

Thresholds: note set 100 %, onset ≤ 5 ms mean / ≤ 15 ms max, velocity corr ≥ 0.95. L1 only; nothing about Pa5X playback.
