# AGENTS.md — ACE Music & Style Intelligence research mission

Scope: applies only to work under `docs/research/ace-music-style-intelligence/` and to
isolated prototypes for this mission. Repository-wide rules elsewhere still apply and win.

## Start here (cold start)
1. Read `MISSION.md` (goal, scope, invariants), then `STATE.md` (where we are, next action).
2. Read only the `PLAN.md` section and linked spec for the task you are doing.
3. Do not rely on chat transcripts. Everything needed to continue lives in this folder.

## Rules
- Branch: `research/ace-music-style-intelligence` only. Never merge to `main`, never open a PR to `main`
  without an Owner decision.
- Do not modify product core (`src/`, `include/`, `apps/`, `CMakeLists.txt`, existing `tests/`).
  Prototypes live under `research/ace-music-style-intelligence/` (repo root) with their own build files,
  and call existing code only through public headers.
- Never change or unlock NF-12A (and any NF-12B / NF-13 if later defined), `NATIVE_SOUND_WRITE_HOLD`,
  or Hardware Acceptance status. Never load or write anything to a Pa5X.
- No private audio, owner Pa5X files, Korg factory data or credentials in this repo or in any
  external/cloud service. Fixtures must be synthetic or have documented rights.
- No paid resources, no GPU purchase. Free Claude Code cloud only; local/MLX benchmarks are a separate,
  Owner-run track.
- ACE Music and every model are replaceable providers. Internal Style data must not depend on them.
- Licenses: if unclear, record `COMMERCIAL HOLD`. Missing ground truth: record `UNVERIFIED`.
- Acceptance thresholds are written in the test-design doc BEFORE a benchmark runs.
- The author of a design or implementation is never its final reviewer.
- Stop and report to Owner on any P0, or after two consecutive REJECT/NO GO reviews.

## After every task
1. Write result + evidence in `EVIDENCE.md` (commit SHA, command, output summary).
2. Commit a checkpoint on the branch.
3. Update `STATE.md` (done, blockers, next action).
