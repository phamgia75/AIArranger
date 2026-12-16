# STATE — updated 2026-12-15

- Branch: `research/ace-music-style-intelligence`, base `main` @ `0eb6d098409aee1710dd18a892782a79be630d49`.
- Phase: 0 PARTIAL; Phase 1 L1 harness PARTIAL (E-11); P1 done (deterministic); P3 VERIFIED author-run (E-6, E-12); P2 PARTIAL. Execution model updated by Owner
  2026-12-14 07:28 (see MISSION): **current priority = native Pa5X Style structure (Phase 1 harness).**
- Last done: Phase 1 L1 harness (E-11); P3 → native `.stg` (E-12); P2 tempo prior PASS, chord v4 FAIL on Rumba (E-13); chord v5 front end PASS on held-out #4 (E-14). Owner said yes (2026-12-14) to the 3 strict checks in the product writer: branch feat/stg-writer-strict-preflight (ebe3b00, 236/240 tests, the 4 failures exist on main), not merged; and to an Owner-run L2 read of real files: LOCAL_L2_BRIEF.md + l2_inspect.py, waiting for the Owner's run.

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
Priority 1: P3 element mapping → `.stg` done (E-12). Owner said yes to both decisions: product writer checks in draft
PR 113 (S2 is a warning after L2), and L2 on 12 real files is done (E-16, [results](results/PHASE1_L2_REAL_FILES.md)).
Done: (1) research decoder accepts same-pitch overlaps; (2) research prototype that writes the per-track PadClip
params NTT, NTR, KeyRange, WrapAroundDegree, ReTrigger, ORIGINAL_CHORD (E-17, L1 verified, L3 not done). (3) Owner chose Style level for chord following (R-3, 14/12): canonical schema 2 adds a Style-level 18-bit mask,
the writer refuses a set mask until the bits are verified; draft PR 114 stacked on PR 113, product test 237/241 (same
4 pre-existing failures). Not merged; NF-12A, NATIVE_SOUND_WRITE_HOLD, Hardware Acceptance unchanged.
Priority 2 (Audio-to-Style), next: (1) done 2026-12-14: chord v5 front end PASS on held-out #4 (E-14); (2) done 2026-12-14: downbeat PASS on held-out #5 (E-19), chord v5 FAIL on the same set; chord v6 (harmonic-aware templates, half-bar lock) PASS on held-out #6 (E-20);
(3) done 2026-12-14: separation and transcription FAIL on held-out #7 (bass separation +0.7 dB is the bottleneck; Spleeter/umxhq not runnable here) (E-21); (4) done: end-to-end audio → `.stg` prototype, 6/6 L1-valid, drum and bass loops FAIL the floors (E-21); chord v6 FAIL on #7. Next for P2 needs an Owner decision on environment (Python 3.11 for Spleeter, or the umxhq weights host).
Beat tracking with the genre tempo prior already passes (E-13).
Priority 3 (AI Style Generator): done 2026-12-14: provider #0, a seeded genre grammar that writes whole Styles (Intro1, Var1-4, Fill1-4, Break, End1); 15/15 pass every check of the protocol fixed first (E-22, [results](results/P3_STYLE_GEN.md)). Sound quality UNVERIFIED until the Owner listens.
Spleeter (Owner chose Python 3.11, 2026-12-15): bass separation still fails, −14.8 dB on held-out #8; not adopted (E-24).
Owner 2026-12-15 on the backing renders: "Nghe tạm được" (acceptable for now). On ACE: "Không được bỏ qua" (must not be skipped).
ACE local run (2026-12-15, Owner's Mac, E-25, [results](results/local-ace/RESULTS.md)): done L0, setup, L2, L4, L7 on MLX 4-bit. Licence byte-exact, COMMERCIAL HOLD unchanged; ABC valid 15/15 in abc2midi (14/15 in P1: P1 bar check ignores inline `M:` changes, fix with a test in cloud); controllability 20 %, NOT controllable (Slow Rock never 12/8; plan obeys, ABC drifts); 9/9 eligible scores drive a passing Style backing. Next on the Mac (fresh session, from RESULTS.md + metrics.json): L1 (latency/memory, 4- vs 8-bit; `lm-mlx-8bit` already downloaded), L3, L5, L6. Setup note: the HTTP service needs `dit/` and `decoder/` for its warm-up, even for score-only. Billing plan for this block: Owner to confirm (API or Max).
Cloud 2026-12-15: E-25 numbers cross-checked against metrics.json (they agree); P1 inline-meter bar check fixed with a test (E-26).
Priority 4 (ABC-to-MIDI/ACE): done 2026-12-14 without running ACE: the P1 converter reads ACE's documented score layout (21/21), a P1 time-signature defect was found and fixed, and a lead sheet now drives a generated Style (24/24 renders pass) (E-23, [results](results/P4_ABC_ACE_LEADSHEET.md)).
Cloud 2026-12-15: P4 Part C done on synthetic tunes: ACE scores in 6/8 and 2/4 now pair into 12/8 Slow Rock and 4/4 Bolero/Rumba bars, with a header guard (accept/pair/refuse, key and tempo notes); 22/22 renders, 12/12 guard cases, 4/4 mutants (E-27). Running it on real ACE scores is a Mac step.
Owner 2026-12-15 22:24: "Chạy nốt trên Mac". LOCAL_ACE_BRIEF §7 now covers the second Mac block (L1, L3, L5, L6 and L8 = Part C on real ACE scores), with ready scripts `inventory.py`, `sample_mem.py`, `pair_real.py` (tested in the cloud on synthetic runs). Waiting on the Mac run.
ACE Mac second block (2026-12-16, E-28, [results](results/local-ace/RESULTS.md)): L1, L3, L5, L6, L8 done; 8-bit also through L2/L4/L7. 4-bit is enough (8-bit: same speed/validity, ~1 GB more); ACE deterministic per seed; Part C guard on real scores PASS (13/13, 14/14). Next (cloud): P1 meter line under `V:` (4-bit Slow Rock s4) needs a fix with a test. Launch needs `ACEMUSIC_PYTHON`. Billing plan for this block: Owner to record.
Cloud 2026-12-16: E-28 cross-checked against metrics_block2.json (L8 13/13 and 14/14, L5 3/3 identical; agree). P1 "meter line under V:" case not reproducible in 3 cloud layouts; needs a ≤ 8-bar excerpt of 4-bit Slow Rock s4. Author draft of Phase 4: [ARCHITECTURE_PROPOSAL.md](ARCHITECTURE_PROPOSAL.md) (5 Owner decisions listed, none taken).
Owed: independent review of everything above (PENDING, reviewer access needed — see PLAN).
Owner 2026-12-16 21:21: 5 decisions answered (ARCHITECTURE_PROPOSAL §4b, D-1..D-5). PRs 113/114 ready for review; review prompt for Codex/GPT Astra 6.3 ready. Next: Korg-readable test Style (Owner loads it), then generator PR, then Audio-to-Style on Cmaj7 4/8/16/32-measure patterns. ACE research-only.
Cloud 2026-12-16 (D-1): Pa5X test Style built: 3 Styles (Bolero, Slow Rock 12/8, Rumba) as Korg SMF with markers via the product's unchanged korg::write; K-1..K-5 PASS (E-29, [results](results/PA5X_TEST_STYLE.md)). Files + Vietnamese loading guide in project folder aiarranger-pa5x-test/. Waiting on the Owner's Pa5X import (K-6). Next in parallel: generator PR for product review.
Cloud 2026-12-16 (D-2): PR 115 opened (generator as tools/aiarranger_style_gen.py writing Korg SMF with markers; bytes identical to korg::write; 2 ctests). Review prompt REVIEW_PROMPT_PR115.md. Not merged.
Owner 2026-12-16 21:35: Pa5X reads .stg directly. Native .stg test files (product writer, L1 3/3, decode-equal) added to aiarranger-pa5x-test/; SMF kept as fallback. Waiting on the Owner's load test.
Cloud 2026-12-16 (D-4): Audio-to-Style v2 built (full Style: Intro, Var1-4, Fill1-4, End on C maj7; native .stg + SMF). Held-out #9: 6 of 8 floors pass; drum 0.794 < 0.80 and instrument family 2/6 FAIL (E-30, [results](results/AUDIO_TO_STYLE_V2.md)). Next: v3 (timbre classifier, per-class drum gates) with held-out #10.
Cloud 2026-12-16 (D-4): v3 passes all 8 floors on held-out #10 (E-31); v3.1 (timbre fix) passes 6/8 on held-out #11: bass fails on Rumba in G# minor (chord v6 and bass front end, E-32). Real-audio command `a2s_v2.py --audio` ready. Next: Owner decides between a Mac run on real recordings now or a new bass/chord front end first.
