# EVIDENCE

| ID | Date | What | Commit / ref | Result |
|---|---|---|---|---|
| E-1 | 2026-12-14 | Repo reachable from Claude Code cloud; shallow clone of `phamgia75/AIArranger` | main `0eb6d098409aee1710dd18a892782a79be630d49` | VERIFIED |
| E-2 | 2026-12-14 | Cloud build + full CTest at base: `cmake -G Ninja` + `cmake --build -j4` + `ctest -j4 --timeout 300` (Linux, gcc, 4 vCPU, 15 GB, no GPU; macOS app and CoreMIDI parts not built) | `0eb6d09` | 239 tests: 230 pass, 5 skipped (need private corpus), 4 failed only because the container runs as root (permission-denied tests); the same 4 pass when re-run as a non-root user → effectively all non-skipped pass |
| E-3 | 2026-12-14 | Native Style Knowledge Matrix (read-only audit, author: Claude subagent) | this branch | [doc](PHASE0_NATIVE_STYLE_KNOWLEDGE_MATRIX.md) — not independently reviewed |
| E-4 | 2026-12-14 | ACE Music V1 Flash audit. GitHub `ACE-Music/ACE-Music-V1-Flash` @ `f2a5da7254dd8721c67af88935448150e75cb853`; HF revision `24af681c6be59f85cca8213a898de2e0b854ea04` | this branch | [doc](PHASE0_ACE_MUSIC_AUDIT.md) — license text came from a cached page dated 2026-12-11; must be re-read at the pinned revision (UNVERIFIED) |

Reviewer verdicts: none yet. Resource use: cloud session time only; no paid resources, no GPU; credit consumption not measurable from inside the session.
