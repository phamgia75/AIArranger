# STATE — updated 2026-12-14

- Branch: `research/ace-music-style-intelligence`, base `main` @ `0eb6d098409aee1710dd18a892782a79be630d49`.
- Phase: 0 PARTIAL; Phase 1 L1 harness PARTIAL (E-11); P1 done (deterministic); P3 groundwork PARTIAL; P2 PARTIAL. Execution model updated by Owner
  2026-12-14 07:28 (see MISSION): **current priority = native Pa5X Style structure (Phase 1 harness).**
- Last done: Phase 1 L1 harness (`.stg` spec, decoder, round trip, negatives, loss audit) — E-11.

## Key findings (detail in the linked docs)
- No AIArranger-written Style has ever been loaded or played on a Pa5X (0 VERIFIED-hardware topics).
  11 topics are verified by round-trip against owner Pa5X files; 4 inferred; 4 unknown.
- Biggest Style unknowns: Chord Variations 2-6 / chord table encoding, NTT/NTR/key-range values,
  Korg SysEx blocks in every track, loop/length semantics, sound mapping (0/32 verified).
- Existing `src/aimt` Audio-to-STG is zero-ML and drum-only, one element; tests use synthetic audio.
- NF-12B and NF-13 are not defined anywhere in the repo. NF-12A and NATIVE_SOUND_WRITE_HOLD are active and untouched.
- Repo inconsistency: `native_binary_write_authorized=false` and UI "HOLD" text vs CLI tools that do write `.stg`.
  Recorded only; not changed.
- ACE Music V1 Flash: COMMERCIAL HOLD (revenue/affiliate threshold §4.2, music-generation-service clause §4.3,
  no-training-on-outputs §5.3, attribution). Score-only gives melody + chord symbols only; ABC→MIDI is done by
  external abc2midi (GPL), not by the model. Fit: A low, B low (SheetSage2 is CC BY-NC), C medium as lead-sheet source.
- Cloud: 4 vCPU, 15 GB RAM, no GPU. ACE needs ≥8 GB GPU per vendor; a CPU backend exists, speed unpublished.

## Blockers / Owner decisions pending
1. ACE weights: Owner may run ACE locally via [LOCAL_ACE_BRIEF.md](LOCAL_ACE_BRIEF.md); optional input, nothing waits on it.
2. Phase 1 unknowns need observation of owner Pa5X files, which must stay private and local → Owner-run task on the Mac.
3. Legal reading of ACE §4.2/§4.3 for the intended commercial entity, if ACE is to stay a candidate beyond research.

## Done so far (detail in EVIDENCE.md)
Phase 0 docs; Phase 1/2 test designs; LOCAL_ACE_BRIEF.md; P1 deterministic ABC→MIDI VERIFIED (E-5); P3 groundwork
PARTIAL (E-6: element mapping not run; P2 timing must be ≲ 10 ms or ≥ 8 reps); P2 licence survey (E-7: no
commercial-safe drum transcriber or chord model → Provider #0 deterministic); P2 dev set + baselines (E-8);
chord v2 frozen, held-out #1 0.815 / held-out #2 0.929, v3 failed (E-9, E-10); beat needs a genre tempo prior.
Phase 1 L1 harness (E-11): `.stg` spec from the code, research decoder, golden 3/3 + random 500/500 byte-exact round
trip, mutants 12/12, fuzz clean; repo writer rejects 7/10 design negatives (F-5: missing Var1, same-key overlap,
chord-follow request written silently) — research preflight closes them; adoption = product-team/Owner decision.

## Next action
Priority 1 remaining: (1) P3 element mapping → L1-valid `.stg` through `phase1-native` (P3 loops → Var1-4/Fill/Intro/End,
PPQ 480 → 384), so Audio-to-Style output can land in a native file; (2) Owner-local L2 step later: decode real Pa5X
files on the Mac with `phase1-native` (files stay private) — needs Owner go-ahead, not blocking.
Then priority 2 (Audio-to-Style): per-genre floors in PHASE2_TEST_DESIGN before the next P2 run; ADR genre tempo
prior; render-latency calibration; chord v4 (correlation scoring) on a new held-out #3; Spleeter / umxhq / Basic
Pitch / in-house drum benchmarks; P3 element mapping into L1-valid `.stg` through the Phase 1 harness.
Owed: independent review of everything above (PENDING, reviewer access needed — see PLAN).
