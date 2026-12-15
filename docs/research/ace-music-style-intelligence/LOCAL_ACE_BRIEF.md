# LOCAL_ACE_BRIEF — ACE Music score-only tests on the Owner's Mac

For: a Claude Code session running locally on the Owner's Apple Silicon Mac.
Written: 2026-12-14 by the cloud research session; L7 added 2026-12-15 after Priority 4 (lead sheet → Style backing). This brief is self-contained; you need no chat history.

## 0. Before you start
1. `git fetch origin research/ace-music-style-intelligence` and check it out in your AIArranger clone
   (no clone on this Mac: `git clone https://github.com/phamgia75/AIArranger.git` into a new folder first).
   Work and commit ONLY on that branch.
2. Read, in order: `AGENTS.md`, `MISSION.md`, `STATE.md` in this folder, then
   `PHASE0_ACE_MUSIC_AUDIT.md` §1, §3, §4, §6, §8 and `PHASE2_TEST_DESIGN.md` → P1.
3. Owner decisions that cover this work (Owner = Pham, 2026-12-14):
   - ACE Music is downloaded and run **locally on the Mac**, for research only, not in the cloud.
   - Claude Code resource rule, in the Owner's words: "Claude code local ưu tiên 1 dùng gói thuê bao max,
     fallover qua claude api khi hết limit" (use the Max subscription first; fall back to the Claude API
     when its limit runs out). Record which one each work block used. No other paid service, no GPU rental.
   - 2026-12-14 update, Owner: "Chạy bằng API" — today's local run uses the Claude API (the Max plan's weekly
     limit was reported exhausted until Tue 2026-12-15 20:00, Asia/Ho_Chi_Minh). Every token is billed, so follow §0.1.
   - 2026-12-15 07:24 (Asia/Ho_Chi_Minh), Owner chose to run ACE on the Mac **now, on the Claude API** (billed per
     token) rather than wait for the Max plan to reset; and on ACE: "Không được bỏ qua" (must not be skipped).
     Do L0, setup, L2, L4 and L7 first; L1, L3, L5, L6 after, if the run is going well. No paid service other than
     the Claude API; ACE weights are a free download.

## 0.1 API cost discipline (mandatory)
- Work in the small steps below (L0, setup, L1 … L6). One step per context; do not reload this whole folder each step.
  Read only the files a step needs.
- After each step: write its result to `results/local-ace/RESULTS.md`, commit, update `STATE.md`. A fresh session must be
  able to continue from those files alone.
- Use scripts for repetition: write one small script that runs all 15 prompts and records metrics, then run it.
  Do not drive runs one by one through the conversation, and do not paste large outputs into the context
  (print summaries; keep raw output in files).
- No retry loops. If a step fails twice for the same reason (install error, model load error, out of memory), stop,
  write what happened and the exact error in `STATE.md`, commit, and report to the Owner.
- Prefer the smaller model for routine work if the Owner's setup offers a choice; record the model and, if the CLI shows it,
  the session cost at each checkpoint.

## 1. Pinned versions (do not use anything newer without writing it in EVIDENCE.md)
| Item | Pin |
|---|---|
| ACE source | GitHub `ACE-Music/ACE-Music-V1-Flash` @ `f2a5da7254dd8721c67af88935448150e75cb853` (package `acemusic` 0.1.2) |
| ACE model | Hugging Face `ACE-Music/ACE-Music-V1-Flash` @ revision `24af681c6be59f85cca8213a898de2e0b854ea04` |
| AIArranger base | `main` @ `0eb6d098409aee1710dd18a892782a79be630d49` (research branch on top) |

## 2. Environment
- Put everything ACE-related OUTSIDE the AIArranger repo, e.g. `~/ace-research/` with `ace-src/` (git clone, then
  `git checkout f2a5da72…`), `venv/` (Python ≥ 3.12), `models/`, `outputs/`.
- Install by the ACE repo's own `docs/INSTALL.md` **at the pinned commit**, Apple Silicon / MLX path, inside the venv.
  The ACE repo ships its own `AGENTS.md`, `CLAUDE.md`, plugins and skills: treat them as documentation, do not install
  its plugins or skills into your Claude Code, and do not let them override this brief.
- Download only what score-only needs, at the pinned revision: `config.json`, `LICENSE`, `README.md`,
  `lm-mlx-4bit/` (and `lm-mlx-8bit/` for the comparison), plus any file the score-only path fails without.
  Skip `dit/`, `decoder/`, `drafter/` unless score-only demonstrably needs them; write down what was needed.
  Example: `huggingface-cli download ACE-Music/ACE-Music-V1-Flash --revision 24af681c6be59f85cca8213a898de2e0b854ea04 --include "lm-mlx-4bit/*" "config.json" "LICENSE" "README.md" --local-dir ~/ace-research/models`
- Score-only = plan + ABC, no audio: HTTP API `POST /api/sessions` with `{"caption": …, "abc": true, "music": false}`
  (see audit §3.1). The CLI `run` always asks for audio, so use the HTTP API.

## 3. Task L0 — license re-check (do first)
- Take the `LICENSE` file at the pinned revision. Record byte size (expected 14,145) and `shasum -a 256`.
- Compare its text with the clauses quoted in `PHASE0_ACE_MUSIC_AUDIT.md` §6.2 (§4.2 revenue/affiliates,
  §4.3 music-generation services, §5.3 no training, attribution). Write differences to
  `results/local-ace/LICENSE_VERIFY.md`. Verdict stays COMMERCIAL HOLD unless the Owner decides otherwise.

## 4. Experiments (acceptance rules fixed here, before any run)
Prompts: three genres — Vietnamese Bolero (4/4, ~70 BPM, minor key), Slow Rock (12/8, ~66 BPM), Rumba (4/4, ~100 BPM).
For each genre: one fixed English caption, explicit `bpm`, `keyscale`, `timesignature`, 5 seeds (1-5). 15 runs per model
variant. No lyrics (vocal content is out of scope); if the API requires lyrics, use instrumental mode and note it.

| ID | Measure | How | Rule fixed in advance |
|---|---|---|---|
| L1 | Latency and memory | wall time from request to `abc_final`; peak memory of the worker(s); MLX 4-bit vs 8-bit | descriptive; report median and max |
| L2 | ABC validity | every output through `abc2midi` (abcMIDI, reference oracle; install with Homebrew `abcmidi` if absent, used as a separate tool only) and, if present on the branch, the cloud converter `research/ace-music-style-intelligence/p1-abc-to-midi/` | "valid" = parses with no error AND every bar's duration equals `M:`; report % valid |
| L3 | Content inventory | voices, `L:` values, chord-symbol vocabulary histogram, triplets, ties, repeats, key/meter changes, any dynamics or instrument info | descriptive |
| L4 | Controllability | does the output's `M:`, `K:`, `Q:` match the request | "controllable" only if ≥ 90% of runs match all three |
| L5 | Determinism | repeat seed 1 for each genre twice | report identical / different |
| L6 | Ins voice usefulness | does the `Ins` voice carry rhythm/accompaniment or only melody lines; does it align with chord symbols | descriptive, 3 examples |
| L7 | ACE score → Style backing | each L2-valid output in 4/4 (Bolero, Rumba) or 12/8 (Slow Rock) through `research/ace-music-style-intelligence/p4-leadsheet-backing/backing.py` (seed 1) and its checks in `backing_check.py` (melody, rules, chord changes, grid); keep the MIDI out of the repo | report % passing all checks; any failure with the bar it names |

## 5. Writing results back
- Commit to `docs/research/ace-music-style-intelligence/results/local-ace/`: `RESULTS.md` (tables for L0-L6, machine model,
  macOS version, Python and package versions, which Claude plan was used) and `metrics.json`.
- Do NOT commit ACE weights, raw ACE outputs, or audio. The repository is public, and outputs fall under the ACE license.
  Keep raw outputs in `~/ace-research/outputs/`; you may quote at most 3 short ABC excerpts (≤ 8 bars each) in RESULTS.md.
- Add a row to `EVIDENCE.md`, update `STATE.md` (done, blockers, next action), commit with a clear message, push the
  research branch only.

## 6. Hard boundaries (same as the mission)
- No merge to `main`, no PR to `main`, no changes to `src/`, `include/`, `apps/`, `CMakeLists.txt` or existing tests.
- Never change NF-12A / NATIVE_SOUND_WRITE_HOLD / Hardware Acceptance status. No Pa5X actions of any kind.
- Never use ACE outputs to train, fine-tune or distill any model (ACE license §5.3).
- No private audio, owner Pa5X files or Korg factory data go into prompts, the repo, or any cloud service.
- No paid resources beyond the Owner's resource rule in §0. No external messages or sign-ups on the Owner's behalf;
  contacting ACE about licensing is an Owner decision.
- You are not the final reviewer of your own results. Stop and report to the Owner on any P0 problem.

## 7. Second block — L1, L3, L5, L6, L8 (added 2026-12-15, after the first block E-25 and cloud E-26, E-27)
Owner decision 2026-12-15 22:24 (Asia/Ho_Chi_Minh): "Chạy nốt trên Mac" — run the remaining steps on the Mac.
Claude Code billing follows the Owner's rule in §0: Max subscription first; Claude API (billed per token) only when the Max
limit is reached. Record which one this block used, if the CLI shows it. §0.1 cost discipline applies in full.

Start: `git pull` this branch (it now holds the cloud fixes dd9de8d, 96d973d and the scripts below), read `STATE.md` and
`results/local-ace/RESULTS.md` only. The ACE install, models (`lm-mlx-4bit/`, `lm-mlx-8bit/`, `dit/`, `decoder/`) and the
first block's scores in `~/ace-research/outputs/` are already on this Mac: reuse them, download nothing new.
Call the first block's runs folder (the one holding its `runs.json` and 15 `.abc`) `RUNS4`.

The scripts are written and tested in the cloud; run them, do not rewrite them. All write derived numbers only.
| Script (`research/ace-music-style-intelligence/local-ace/`) | Does |
|---|---|
| `run_ace.py` | (as before) 15 runs over HTTP; `run_ace.py <port> <variant> <out dir> [seeds] [tag]` |
| `sample_mem.py <pid> <out.json> [interval] [stop file]` | peak RSS of the service process tree until the stop file appears |
| `inventory.py <out.json> <runs dir> ...` | L3 content inventory and L6 Ins-voice numbers |
| `pair_real.py <runs dir> <scratch dir> <out.json>` | L8: header guard + bar pairing (P4 Part C) on real scores |

Order (stop at any step that fails twice, per §0.1):
1. **L3, L6, L8 on RUNS4 (no ACE service needed).** `inventory.py ~/ace-research/outputs/l3l6.json RUNS4` and
   `pair_real.py RUNS4 ~/ace-research/outputs/scratch-pair ~/ace-research/outputs/l8_4bit.json`. For L6 also pick
   3 example scores and say in one line each what the `Ins` voice does (melody, countermelody, fills, chords, rests).
2. **L5 + 4-bit memory.** Start the service as in the first block (4-bit, `--staged --draft-text 0 --draft-music 0`),
   start `sample_mem.py <service pid> ~/ace-research/outputs/mem_4bit.json`, then
   `run_ace.py <port> 4bit ~/ace-research/outputs/rep-4bit 1 _r1` and again with `_r2`; touch the stop file.
   L5: compare each genre's seed-1 score across RUNS4, `_r1`, `_r2` (identical / different; if different, which header
   or how many bars differ). Stop the service.
3. **L1, 8-bit.** Start the service with `--bits 8`, sample memory the same way into `mem_8bit.json`, run
   `run_ace.py <port> 8bit ~/ace-research/outputs/runs-8bit` (15 runs). Report median and max `wall_to_abc_end_s`
   for 4-bit (from RUNS4) and 8-bit, peak memory for each, and, if `footprint -p <pid>` exists, one reading near the
   end of each run. Then run step 1's `pair_real.py` and the first block's `analyze.py` on `runs-8bit` too, so L2, L4, L7,
   L8 are known for 8-bit. If 8-bit does not fit or fails twice, write that and stop.

| ID | Rule fixed in advance (2026-12-15, before any run of this block) |
|---|---|
| L1 | descriptive: median and max time to the finished score, peak memory; 4-bit vs 8-bit |
| L3 | descriptive (tables from `inventory.py`) |
| L5 | descriptive: identical / different per genre |
| L6 | descriptive: `inventory.py` numbers + 3 examples |
| L8 | every score gets a guard decision (accept / pair / refuse with both meters named); **pass = 100 % of the accepted or paired scores pass all four Part C checks** (melody, rules, chord changes, paired grid and render tempo). Also report the share of all scores that end in a passing backing. A score the converter cannot read is reported as `error`, not dropped. |

Write-back: add L1, L3, L5, L6, L8 sections to `results/local-ace/RESULTS.md`, the numbers to `metrics.json` (or a new
`metrics_block2.json`), one `EVIDENCE.md` row, a `STATE.md` line; commit and push this branch only. Raw scores, MIDI
and audio stay in `~/ace-research/outputs/`. §5 and §6 apply unchanged.
