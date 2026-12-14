# PLAN — phases, dependencies, acceptance gates

Status legend: VERIFIED / PARTIAL / BLOCKED / OWNER_DECISION_REQUIRED / NOT STARTED.

## Phase 0 — Baseline & Knowledge Audit — PARTIAL (gate report sent 2026-12-14)
- 0.1 Repo survey, research branch, context files — VERIFIED.
- 0.2 Cloud environment check (build + full CTest at base) — VERIFIED, see EVIDENCE E-2.
- 0.3 Native Style Knowledge Matrix — VERIFIED (doc): [PHASE0_NATIVE_STYLE_KNOWLEDGE_MATRIX.md](PHASE0_NATIVE_STYLE_KNOWLEDGE_MATRIX.md)
- 0.4 ACE Music V1 Flash audit (pinned, license) — PARTIAL: [PHASE0_ACE_MUSIC_AUDIT.md](PHASE0_ACE_MUSIC_AUDIT.md).
  Open: license text must be re-read at the pinned HF revision; legal reading of §4.2/§4.3/§5.3.
- Gate 0 exit: Owner reads the two docs; decision on ACE commercial posture (see STATE → decisions).

## Phase 1 — Native Style Ground Truth — DESIGN DRAFTED: [PHASE1_TEST_DESIGN.md](PHASE1_TEST_DESIGN.md)
Depends on: Phase 0. Reuse existing panative code and docs; no inference from other Korg lines.
- 1.1 Close the top unknowns from the matrix §6 using only synthetic / rights-cleared data:
  chord table + Chord Variations 2-6 encoding, NTT/NTR/key-range/guitar values, Korg SysEx blocks,
  loop/length semantics, Program Change base. Most need owner-file observation → Owner-run, private, local.
- 1.2 Define three validity levels: structurally valid / imports on Pa5X / plays correctly on Pa5X.
- 1.3 Design golden fixtures, semantic round-trip tests, negative tests (doc first: `PHASE1_TEST_DESIGN.md`).
- Gate 1: test design reviewed; no hardware step without Owner approval.

## Phase 2 — Isolated prototypes — DESIGN DRAFTED, thresholds fixed: [PHASE2_TEST_DESIGN.md](PHASE2_TEST_DESIGN.md)
Acceptance thresholds written in `PHASE2_TEST_DESIGN.md` before any run.
- P1 ABC-to-MIDI — deterministic path VERIFIED 2026-12-14 ([results](results/P1_ABC_TO_MIDI.md)); ACE part runs locally per [LOCAL_ACE_BRIEF.md](LOCAL_ACE_BRIEF.md). Original plan: deterministic ABC→MIDI path (ACE not required), plus ACE score-only only if license posture
  allows and compute exists. Measure structure preservation on synthetic ABC with known MIDI.
- P2 — candidate license survey done 2026-12-14 ([survey](PHASE2_P2_CANDIDATE_SURVEY.md)); dev set and first Provider #0 baselines PARTIAL ([results](results/P2_BASELINES.md)). Original plan: Audio-to-Clean-MIDI: compare candidates (separation, transcription, drum transcription, beat/downbeat, chord)
  on audio rendered from known MIDI. Check each candidate's license first (e.g. SheetSage2 is CC BY-NC).
  Existing `src/aimt` (zero-ML) is the baseline.
- P3 — groundwork PARTIAL 2026-12-14 ([results](results/P3_GROUNDWORK.md)): extraction, loopability, re-voicing and groove VERIFIED on synthetic data; element mapping + L1 waits for Phase 1 harness. Original plan: Style Pattern Generator: MIDI → normalized, loopable, chord-adaptable patterns → Style Elements.
- Gate 2: each prototype VERIFIED or rejected with evidence.

## Phase 3 — End-to-end reference pipeline — NOT STARTED (after Gate 2)
## Phase 4 — Architecture & independent review — NOT STARTED (reviewer ≠ author; Owner approves the gate)
