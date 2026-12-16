# PLAN — phases, dependencies, acceptance gates

Status legend: VERIFIED / PARTIAL / BLOCKED / OWNER_DECISION_REQUIRED / NOT STARTED.

## Priority order (Owner, 2026-12-14 07:28) — work is scheduled in this order inside the phases below
1. **Native Pa5X Style structure** (Phase 1): spec from the codebase, synthetic golden / round-trip / negative /
   mutation tests at L1 on the repo's own reader, writer and validator, in a research-only harness.
2. **Audio-to-Style** (P2 → P3 → Style Elements): separation, transcription, MIDI cleanup, pattern extraction,
   element mapping, L1-valid `.stg`.
3. **AI Style Generator** (P3 generator).
4. **ABC-to-MIDI / ACE score-only** (P1 done for the deterministic path; ACE local run is optional input).

Independent review: PENDING for every result so far. Gemini 4 Carbon is not reachable from this cloud session (no
tool or credential); review needs either reviewer access granted by the Owner or another non-author reviewer.

## Phase 0 — Baseline & Knowledge Audit — PARTIAL (gate report sent 2026-12-14)
- 0.1 Repo survey, research branch, context files — VERIFIED.
- 0.2 Cloud environment check (build + full CTest at base) — VERIFIED, see EVIDENCE E-2.
- 0.3 Native Style Knowledge Matrix — VERIFIED (doc): [PHASE0_NATIVE_STYLE_KNOWLEDGE_MATRIX.md](PHASE0_NATIVE_STYLE_KNOWLEDGE_MATRIX.md)
- 0.4 ACE Music V1 Flash audit (pinned, license) — PARTIAL: [PHASE0_ACE_MUSIC_AUDIT.md](PHASE0_ACE_MUSIC_AUDIT.md).
  Open: license text must be re-read at the pinned HF revision; legal reading of §4.2/§4.3/§5.3.
- Gate 0 exit: Owner reads the two docs; decision on ACE commercial posture (see STATE → decisions).

## Phase 1 — Native Style Ground Truth — L1 harness PARTIAL 2026-12-14 ([results](results/PHASE1_HARNESS.md), [spec](PHASE1_STG_STRUCTURE_SPEC.md)); design: [PHASE1_TEST_DESIGN.md](PHASE1_TEST_DESIGN.md)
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
- P2 — candidate license survey done 2026-12-14 ([survey](PHASE2_P2_CANDIDATE_SURVEY.md)); Provider #0 PARTIAL ([results](results/P2_BASELINES.md)): beat with genre tempo prior PASS on held-out #3; chord v4 FAIL on Rumba (front-end leak, E-13); chord v5 front end PASS all floors on held-out #4 (E-14). Original plan: Audio-to-Clean-MIDI: compare candidates (separation, transcription, drum transcription, beat/downbeat, chord)
  on audio rendered from known MIDI. Check each candidate's license first (e.g. SheetSage2 is CC BY-NC).
  Existing `src/aimt` (zero-ML) is the baseline.
- P3 — VERIFIED author-run 2026-12-14 ([results](results/P3_GROUNDWORK.md), [mapping](results/PHASE1_HARNESS.md)): extraction, loopability, re-voicing, groove and element mapping into L1-valid `.stg` on synthetic data; review pending. Original plan: Style Pattern Generator: MIDI → normalized, loopable, chord-adaptable patterns → Style Elements.
- Gate 2: each prototype VERIFIED or rejected with evidence.

## Phase 3 — End-to-end reference pipeline — NOT STARTED (after Gate 2)
## Phase 4 — Architecture & independent review — author draft 2026-12-16: [ARCHITECTURE_PROPOSAL.md](ARCHITECTURE_PROPOSAL.md); review NOT STARTED (reviewer ≠ author; Owner approves the gate)
