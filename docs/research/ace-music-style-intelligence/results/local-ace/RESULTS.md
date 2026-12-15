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
