# STATE — updated 2026-12-14

- Branch: `research/ace-music-style-intelligence`, base `main` @ `0eb6d098409aee1710dd18a892782a79be630d49`.
- Phase: 0 (Baseline & Knowledge Audit) — PARTIAL, gate report sent to Owner.
- Last done: context files; build + CTest at base in cloud; Knowledge Matrix; ACE Music audit.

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
1. ACE weights: resolved 2026-12-14 — Owner runs ACE locally on the Mac via [LOCAL_ACE_BRIEF.md](LOCAL_ACE_BRIEF.md), not in the cloud.
2. Phase 1 unknowns need observation of owner Pa5X files, which must stay private and local → Owner-run task on the Mac.
3. Legal reading of ACE §4.2/§4.3 for the intended commercial entity, if ACE is to stay a candidate beyond research.

## Next action
Done 2026-12-14: Phase 1/2 test designs; LOCAL_ACE_BRIEF.md; P1 deterministic ABC→MIDI VERIFIED
([results](results/P1_ABC_TO_MIDI.md)); P3 groundwork PARTIAL ([results](results/P3_GROUNDWORK.md)).
New requirement from P3: P2 onset timing error ≲ 10 ms, or ≥ 8 repetitions of the pattern.
Waiting on: Owner's local Claude Code run of LOCAL_ACE_BRIEF (API billing) → results/local-ace/ on this branch;
fold its RESULTS.md into EVIDENCE/STATE when it lands.
P2 survey done ([survey](PHASE2_P2_CANDIDATE_SURVEY.md)): no commercial-safe drum transcriber or chord model, so
drums/chords go deterministic in-house (Provider #0) with ML as challengers.
P2 dev set + first baselines done ([results](results/P2_BASELINES.md)): chords below threshold (Bolero 0.50).
Chord v2 frozen and run on held-out: mean 0.815 (meets), Rumba 0.61 (regression vs v1). Beat needs a genre tempo prior.
Rumba cause found: rootless D7 voicing (F#-A-C) with no 7th templates. Held-out #1 now seen; v3 needs held-out #2.
Held-out #2: v2 = 0.929 (clean check, v2 frozen before it existed). v3 (7th/dim templates) FAILED: cosine on
log-chroma favours 4-note templates; fix = correlation scoring (v4) judged on a new held-out #3.
Next in cloud: add a per-genre floor to the design BEFORE the next run;
ADR for genre tempo prior; calibrate render latency; then downbeat, separation (Spleeter, umxhq) and
transcription (Basic Pitch, in-house drums) benchmarks. Do not tune against the held-out set.
Owed: independent review of Phase 0 docs, test designs, P1 and P3 (author cannot self-approve).
