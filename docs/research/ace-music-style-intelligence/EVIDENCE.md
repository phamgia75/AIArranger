# EVIDENCE

| ID | Date | What | Commit / ref | Result |
|---|---|---|---|---|
| E-1 | 2026-12-14 | Repo reachable from Claude Code cloud; shallow clone of `phamgia75/AIArranger` | main `0eb6d098409aee1710dd18a892782a79be630d49` | VERIFIED |
| E-2 | 2026-12-14 | Cloud build + full CTest at base: `cmake -G Ninja` + `cmake --build -j4` + `ctest -j4 --timeout 300` (Linux, gcc, 4 vCPU, 15 GB, no GPU; macOS app and CoreMIDI parts not built) | `0eb6d09` | 239 tests: 230 pass, 5 skipped (need private corpus), 4 failed only because the container runs as root (permission-denied tests); the same 4 pass when re-run as a non-root user → effectively all non-skipped pass |
| E-3 | 2026-12-14 | Native Style Knowledge Matrix (read-only audit, author: Claude subagent) | this branch | [doc](PHASE0_NATIVE_STYLE_KNOWLEDGE_MATRIX.md) — not independently reviewed |
| E-4 | 2026-12-14 | ACE Music V1 Flash audit. GitHub `ACE-Music/ACE-Music-V1-Flash` @ `f2a5da7254dd8721c67af88935448150e75cb853`; HF revision `24af681c6be59f85cca8213a898de2e0b854ea04` | this branch | [doc](PHASE0_ACE_MUSIC_AUDIT.md) — license text came from a cached page dated 2026-12-11; must be re-read at the pinned revision (UNVERIFIED) |
| E-5 | 2026-12-14 | P1 ABC→MIDI (no ACE) on synthetic corpus: notes 803/803, chords 216/216, malformed 10/10 located, mutants 150/150; abc2midi oracle 803/805 in pitch-propagation mode | this branch, `research/ace-music-style-intelligence/p1-abc-to-midi/` | [results](results/P1_ABC_TO_MIDI.md) — VERIFIED vs pre-set thresholds, author-run, not independently reviewed |
| E-6 | 2026-12-14 | P3 groundwork on synthetic Bolero/Slow Rock/Rumba: loops 9/9, re-voicing 324/324, groove 1.49 ms mean / 5.33 ms max, velocity corr 0.980, mutants 90/90; element mapping NOT RUN | this branch, `research/ace-music-style-intelligence/p3-style-pattern/` | [results](results/P3_GROUNDWORK.md) — PARTIAL, author-run, not independently reviewed |
| E-7 | 2026-12-14 | P2 candidate license survey: 28 tools across separation/transcription/beat/chords; no commercial-safe drum transcriber or chord model; 12 pins re-confirmed | web reading, `git ls-remote` | [survey](PHASE2_P2_CANDIDATE_SURVEY.md) — PARTIAL, not legal advice, not independently reviewed |
| E-8 | 2026-12-14 | P2 synthetic dev set (6 songs) + Provider #0 baselines: beat F 0.981 with tempo hint (worst no-hint 0.660); chord majmin 0.741 < 0.75 (Bolero 0.50); render latency +10 ms median | this branch, `research/ace-music-style-intelligence/p2-audio-to-midi/` | [results](results/P2_BASELINES.md) — PARTIAL, below threshold for chords, author-run |
| E-9 | 2026-12-14 | Chord Provider #0 v2 frozen on dev (0.940), held-out 0.815 mean but Rumba 0.61; beat no-hint held-out worst 0.405 | same dir, `chords_v2.py`, `results_p2_heldout.json` | [results](results/P2_BASELINES.md#update-2026-12-14-chord-provider-0-v2-and-held-out-check) — PARTIAL, author-run |

| E-10 | 2026-12-14 | Chord v2 on held-out #2 (made after v2 was frozen): 0.929 majmin; v3 with 7th/dim templates failed (0.41) and is not adopted | same dir, `results_p2_heldout2.json` | [results](results/P2_BASELINES.md#chord-v3-attempt-and-held-out-2-2026-12-14) — author-run |

Reviewer verdicts: none yet. Resource use: cloud session time only; no paid resources, no GPU; credit consumption not measurable from inside the session.
