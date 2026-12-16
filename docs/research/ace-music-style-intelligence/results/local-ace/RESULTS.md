# Local ACE run — results (L0, setup, L2, L4, L7)

Date: 2026-12-15, 20:50–21:45 Asia/Ho_Chi_Minh, on the Owner's Mac. Brief: [LOCAL_ACE_BRIEF.md](../../LOCAL_ACE_BRIEF.md).
Steps done in this block: **L0, setup, L2, L4, L7** (the Owner's first set). Not done yet: L1 (proper, with memory and 8-bit),
L3, L5, L6. Machine-readable numbers: [metrics.json](metrics.json). Raw ACE scores stay in `~/ace-research/outputs/`
(not committed: ACE licence, public repo).

## Environment
| Item | Value |
|---|---|
| Machine | Apple M1 Max, 64 GB unified memory |
| macOS | 27.0.1 (26A434) |
| ACE source | `ACE-Music/ACE-Music-V1-Flash` @ `f2a5da7254dd8721c67af88935448150e75cb853` (`git describe`: v0.1.2-15), package `acemusic` 0.1.2 |
| ACE weights | HF revision `24af681c6be59f85cca8213a898de2e0b854ea04` |
| Python env | `~/ace-research/venv`, CPython 3.12.15, `uv sync --extra mlx --locked`: mlx 0.32.5, mlx-lm 0.32.2, mlx-dspark 0.21.3, transformers 5.20.2, huggingface_hub 2.5.0 |
| CLI / service | `acemusic` 0.1.2 built from the pinned commit, `cargo build --release --locked` (Homebrew rustc 1.100.1) |
| Service launch | `acemusic serve --backend mlx --bits 4 --staged --draft-text 0 --draft-music 0 --models ~/ace-research/models` |
| LM | `lm-mlx-4bit` (MLX affine int4), loaded in 3.9 s; plan stage ~63 tok/s |
| ABC oracle | abc2midi 5.17 (Homebrew `abcmidi`, GPL; separate program, not bundled) |
| Our converter | P1 `research/ace-music-style-intelligence/p1-abc-to-midi/abc2smf.py`; P4 `p4-leadsheet-backing/` checks; mido (MIT) via `uv run --with mido` |
| Scripts | [`local-ace/run_ace.py`](../../../../../research/ace-music-style-intelligence/local-ace/run_ace.py) (15 runs over HTTP), [`local-ace/analyze.py`](../../../../../research/ace-music-style-intelligence/local-ace/analyze.py) (L2, L4, L7) |
| Claude Code | CLI, model Opus 5.5. The billing plan is not visible from inside the session. The Owner chose the Claude API at 07:24; the Max limit was due to reset at 20:00, before this block started, so **the Owner should record which one was billed**. Session cost is not shown to the session. |

## Setup findings
1. **Score-only through the HTTP API needs the audio models after all.** The service will not accept a session until a
   warm-up song has passed the DiT and the decoder (`engine.py` `bootstrap`/`check_warmup`); without them every
   `POST /api/sessions` answers `{"error":"Model warmup failed; …"}`. So `dit/` (5.5 GB) and `decoder/` (0.69 GB)
   were downloaded too. The warm-up audio goes to a temporary folder the service deletes. `drafter/` (3.1 GB) was
   **not** needed: drafting turned off with `--draft-text 0 --draft-music 0`. `lm-mlx-8bit/` is downloaded for L1.
2. **No `abc_final` event** in this build, although `docs/API.md` lists it. The finished score is the last `abc` event,
   ending at `stage_end` `stage: "abc"`. Cross-check: the service's stored score (`POST /api/sessions/{id}/score`,
   `source: "song"`) equals it in 15/15 runs (whitespace aside); the stored copy is what was analysed.
3. `hf download --include A B C` silently skipped `lm-mlx-4bit/*` once; a second call with one pattern fetched it.
4. The request's `timesignature` is the bar's numerator (12 for 12/8). `bpm` is quarter notes per minute
   (`acemusic/options.py`), so Slow Rock's "~66" (dotted-quarter beats) was requested as **99**. Prompts, fixed before
   the runs, are in `run_ace.py`: Bolero 70 / A minor / 4; Slow Rock 99 / C major / 12; Rumba 100 / D minor / 4;
   no lyrics (instrumental), `duration` 90 s, seeds 1–5, `abc: true`, `music: false`.

## L0 — licence
14,145 bytes, SHA-256 `a1a67b8b…16a4f16`; the clauses quoted in the audit match the text word for word. Verdict:
**COMMERCIAL HOLD**, unchanged. Detail: [LICENSE_VERIFY.md](LICENSE_VERIFY.md).

## L2 — ABC validity (rule: parses with no error AND every bar's duration equals `M:`)
| Check | Runs (of 15) |
|---|---|
| Score returned | 15 |
| abc2midi: exit 0, no error | 15 |
| abc2midi: no bar-length warning | 15 |
| P1 converter parses | 15 |
| P1 converter: every bar = meter | 14 |
| **Valid, both tools as run** | **14 / 15 = 93.3 %** |
| Valid by the rule, after review of the one flag | 15 / 15 (author's call, needs review) |

The one flag is slow_rock seed 4. It changes meter inline (`M:6/8` → `M:5/8` for one bar per voice → `M:6/8`), and
its 5/8 bars equal their own `M:`. Our P1 `bar_check` compares every bar with a single meter and ignores inline `M:`
changes; abc2midi follows them and reports nothing. **This is a P1 converter limit, not an ACE error.** P1 was not
changed in this block (the cloud session should handle it, with a test).

## L4 — controllability (rule: "controllable" only if ≥ 90 % of runs match `M:`, `K:` and `Q:`)
**Result: 3 / 15 = 20 % → NOT controllable.**

| Genre (request) | `M:` match | `K:` match | `Q:` match | all three |
|---|---|---|---|---|
| Bolero (4/4, A minor, 70) | 5/5 | 3/5 (2× `K:C`, the relative major) | 3/5 (71, 69) | 1/5 |
| Slow Rock (12/8, C major, 99 = 66 dotted) | **0/5** (1× 4/4, 4× 6/8) | 5/5 | 0/5 (100, 76, 74, 100, 101) | 0/5 |
| Rumba (4/4, D minor, 100) | 3/5 (2× 2/4) | 5/5 | 4/5 (101) | 2/5 |

- The **plan** followed the request in 15/15 runs (`metadata` event: bpm, keyscale, timesignature as sent); the drift
  appears only in the ABC stage.
- 12/8 was never written. Slow Rock came back as 6/8 (half a 12/8 bar) or 4/4, with `Q:1/4=74–101`.
- Near misses: `Q:` within ±2 of the request in 13/15; the two Bolero `K:C` scores have the same key signature
  as A minor. Descriptive only; the rule stays exact.

## L7 — ACE score → Style backing (P4 `backing.py`, seed 1, checks of `backing_check.py`)
**Result: 9 / 9 eligible scores pass every check (melody, rules, chord changes, grid/tempo) = 100 %.**
- Eligible = L2-valid and in 4/4 or 12/8: Bolero 5, Rumba 3, Slow Rock 1 (seed 1 came back in 4/4 and was
  rendered as **Bolero**, the first 4/4 genre; no 12/8 score exists to test Slow Rock).
- Not eligible (6): Slow Rock seeds 2, 3, 5 (6/8), Slow Rock seed 4 (P1 flag above, 6/8 anyway), Rumba seeds 1, 5 (2/4).
  The P4 slice refuses 6/8 and 2/4 by design.
- MIDI renders stay in `~/ace-research/outputs/scratch-4bit/`. How they sound: UNVERIFIED.

## L1 preview (not the L1 step: 4-bit only, no memory figures)
Request → finished score, wall time: median 22.7 s, max 38.4 s. ABC stage alone: median 11.6 s, max 20.3 s;
ABC tokens: median 879, max 1,652. LM-only, no drafter.

## Observed score layout (input to L3/L6)
Every score had the documented two voices: `V: Vocal` and `V: Ins`, `L:1/16` (one `L:1/32`), `% intro / verse /
interlude` section comments. With no lyrics, the **Vocal voice is all rests and carries only the chord symbols**;
the melody is in `Ins`. Excerpt (Bolero seed 1, first 4 bars, one of at most 3 allowed):

```
V: Vocal
Z|"Dm7"z16|"G7"z16|"C"z16|
V: Ins
z8z2e2a2b2|c'2b2c'2f6z2ga|b2a2b2d4z2d2f2|f4z2e4z3egb|
```

## What this means (for the Owner)
- ACE writes **valid ABC** reliably (15/15 parse cleanly in the reference tool) and our lead-sheet → Style path accepts
  every eligible score (9/9).
- It does **not** obey the requested meter, tempo and key in the score (20 %). For Slow Rock it never wrote 12/8. Any
  use needs a post-check that rejects or re-requests mismatched scores, or a rewrite of the headers before use.
- Licence verdict unchanged: COMMERCIAL HOLD. These results are not independently reviewed.

---

# Second block — L1, L3, L5, L6, L8 (LOCAL_ACE_BRIEF §7)

Date: 2026-12-16, 08:20–08:50 Asia/Ho_Chi_Minh, same Mac, same pinned ACE source, weights and venv as above. Nothing
new downloaded. Scripts run unchanged: `inventory.py`, `sample_mem.py`, `pair_real.py`, `run_ace.py`, `analyze.py`.
Numbers: [metrics_block2.json](metrics_block2.json). RUNS4 = the first block's `~/ace-research/outputs/mlx-4bit/`.
Claude Code: CLI, model Opus 5.5; billing plan (Max or API) and session cost are not shown to the session — **Owner to record**.
Host: one other project's Node e2e suite was running (load1 ≈ 6.7), so latencies are indicative, not a clean benchmark.

Launch note (setup, no result changed): the service must be started with `ACEMUSIC_PYTHON=~/ace-research/venv/bin/python`
and `ace-src/target/release/acemusic`. Started without it, `acemusic serve` began bootstrapping its own runtime (uv,
CPython 3.13, packages) into `~/Library/Application Support/acemusic`; it was stopped within seconds and that folder deleted.
Wait for `models ready` in the service log before the first request (earlier requests get HTTP 503).

## L1 — latency and memory (descriptive)
| Variant | Runs | Median time to finished score | Max | Peak RSS, service tree (`sample_mem.py`) | `footprint` of the LM worker, end of runs / peak |
|---|---|---|---|---|---|
| MLX 4-bit | 15 (RUNS4) | 22.7 s | 38.4 s | 4,933 MB (during the 6 L5 runs) | 3,527 MB / 4,000 MB |
| MLX 8-bit | 15 | 20.3 s | 37.8 s | 4,982 MB | 4,457 MB / 5,006 MB |

Time is `wall_to_abc_end_s` (request → `abc` stage end). The 6 repeat 4-bit runs: 15.6–36.0 s. 8-bit is not slower here;
the time is dominated by ABC token count (Rumba writes ~1,300–1,800 tokens and is slowest in both). RSS under-counts MLX
unified memory; `footprint` of the LM worker is the better figure: 8-bit costs ≈ +1 GB. Both fit easily in 64 GB.

## L2, L4, L7 for 8-bit (analyze.py), with 4-bit re-scored by the current P1
| Variant | L2 valid | L4 all three (M, K, Q) | L7 eligible → pass |
|---|---|---|---|
| 4-bit (RUNS4, re-scored) | 14/15 (93.3 %) | 3/15 (20 %): M 8, K 13, Q 7 | 9/9 |
| 8-bit | 14/15 (93.3 %) | 4/15 (26.7 %): M 7, K 13, Q 7 | 7/7 |

- 8-bit Slow Rock s1 is a real ACE error: header `M:3/4`, then `M:7/8` in each voice, but the bars are 3/4 long (74 bars
  off). abc2midi says nothing; P1 catches it. Neither variant is controllable (rule ≥ 90 %).
- 4-bit Slow Rock s4 is still flagged by P1 after the E-26 fix: 2 bars after an `M:5/8` line that sits under `V:` are
  5/8 long but checked against the previous meter. **P1 converter limit, not an ACE error** — for the cloud to fix with a test.

## L3 — content inventory (descriptive, `inventory.py`)
| | 4-bit | 8-bit |
|---|---|---|
| Voices | `Vocal`, `Ins` in all 15 | same |
| `L:` | 1/16 or 1/32 | same |
| Chord vocabulary | 22 symbols; top C, Dm, Am, Gm, F, Fmaj7, G, A7 | 21 symbols |
| Tuplets / repeats / dynamics / instrument lines | 0 / 0 / 0 / 0 scores | same |
| Ties | in 10/15 scores (Rumba most, up to 44) | in 10/15 |
| Meter changes / key changes | 1 score (Slow Rock s4) / 0 | 1 / 0 |
| Sections (`%` comments) | intro, verse, interlude, chorus, outro | similar |

## L5 — determinism
Seed 1 of each genre, RUNS4 vs two new runs `_r1`, `_r2` (same service settings): **identical, byte for byte, 3/3 genres,
both repeats.** Token counts match too (616 / 813 / 1,582).

## L6 — what the `Ins` voice does
Numbers (`inventory.py`): `Vocal` has 0 notes in all 30 scores (chord symbols only); `Ins` is always **one line**
(max 1 simultaneous note), 77–292 notes per score (8-bit 89–263), 55.7–87.3 % of its notes are tones of the chord in force (median ≈ 69 % in both).
Three examples (4-bit, seed 1):
1. Bolero s1 — a melody line in the treble (D5–E6), stepwise phrases with rests; no rhythm or accompaniment role.
2. Slow Rock s5 — the intro is a chord arpeggio (C–E–G–c broken over `"C"`, repeated per bar): accompaniment figure, not melody.
3. Rumba s1 — a mid-range melody (A3–C5) that starts from a pickup and moves on chord tones; no rhythmic comping.

So `Ins` is a single melody/arpeggio line, never chords or a rhythm part: for a Style, the chord symbols are the usable
harmony and `Ins` is at most a lead-sheet melody.

## L8 — header guard + bar pairing on real scores (P4 Part C, `pair_real.py`)
| Variant | accept | pair | refuse | error | Accepted/paired passing all 4 Part C checks | Share of all scores ending in a passing backing |
|---|---|---|---|---|---|---|
| 4-bit | 8 | 5 | 2 | 0 | **13/13 = 100 % → PASS** | 13/15 (86.7 %) |
| 8-bit | 7 | 7 | 1 | 0 | **14/14 = 100 % → PASS** | 14/15 (93.3 %) |

Refusals (both meters named by the guard): 4-bit Slow Rock s1 "score in 4/4, request 12/8: no pairing"; 4-bit Slow Rock s4
"tune length 293/8 is not a whole number of 3/2 bars" (mixed 6/8 + 5/8); 8-bit Slow Rock s1 "score in 7/8, request 12/8".
Paired: Slow Rock 6/8 → 12/8, Rumba 2/4 → 4/4. Guard notes seen: relative-key notes (score in C, request A minor) and
tempo notes (Slow Rock `Q` 74–76 vs request 99, rendered at 99).

## What this block means (for the Owner)
- 8-bit gives no measurable gain on these scores (same validity, controllability ≈ equal, same speed, ~1 GB more). 4-bit is enough.
- ACE is deterministic per seed on this setup, which makes outputs reproducible for tests.
- With the Part C guard, 13–14 of 15 real ACE scores become a passing Style backing; every score the guard lets through passes.
- Unchanged: ACE does not obey the requested meter/tempo (L4 fails); COMMERCIAL HOLD; not independently reviewed.
