# P3 — AI Style Generator, provider #0 (2026-12-14)

Protocol: [PHASE2_TEST_DESIGN.md](../PHASE2_TEST_DESIGN.md) → "P3 — AI Style Generator protocol", committed in 7e00ea8
before any generator code. Code: `research/ace-music-style-intelligence/p3-style-pattern/style_gen.py`,
`style_gen_check.py`, `render_listen.py`. Raw numbers: `results_style_gen.json` (final), `results_style_gen_run1.json`
(first run).

## What it is
A seeded, rule-based genre grammar (no trained model, no network, no paid service). For a genre and a seed it writes a
whole Style: Intro1 (2 bars), Var1-Var4 (2-bar loops, density rising by layers), Fill1-Fill4 (1 bar; Fill4 fills 2
beats), Break (1 bar) and End1 (2 bars, final hit on beat 1). Pitched notes carry chord roles (P3 normalization) on the
reference chord C major 7, so every element re-voices to any chord with `p3.render`. Seeded choices: tempo inside the
genre range, kick figure, bass figures for Var2/Var3, approach note, chord voicing, two ghost-note slots, three extra
percussion slots, fill figures.

## Result: 15/15 Styles pass every check (author-run)
3 genres x seeds 1-5. Every Style: L1 pipeline (canonical validation, strict preflight, repo writer,
`validateNativeStg`, decode) ok and decoded notes equal the written notes; 396 renders (11 elements x 36 chords) with 0
rule violations; no hung note; loop wrap ok; density rising; Fill and Ending checks ok; same seed gives byte-identical
`.stg`.

| Genre | Tempo (5 seeds) | Notes per bar Var1 → Var4 | Signature cosine, lowest Var (all nearest = own) | Fill last beat vs Var1 per beat |
|---|---|---|---|---|
| Bolero 4/4 | 68-77 | 14-16 → 34-36.5 | 0.781 (Var1) | 2.4-3.5 x |
| Slow Rock 12/8 | 94-103 | 30-31 → 71-72 | 0.813 (Var4) | 2.1-2.5 x |
| Rumba 4/4 | 99-108 | 15.5-16.5 → 61.5-62.5 | 0.762 (Var3) | 2.8-3.7 x |

Novelty: for every genre all 10 seed pairs differ in Var3 or Var4; the 5 seeds give 5 different `.stg` (compared with
the Style name made equal). Test the test: 8/8 injected faults caught. The P3 groundwork checks still pass
(`run_p3.py` PASS, `mutation_check.py` 90/90).

## How it got there (disclosed)
- First run (`results_style_gen_run1.json`): 10/15 failed the signature floor only. Bolero Var4 (16th maracas, cosine
  0.68-0.73) and Slow Rock Var1 (hat on dotted quarters only, 0.66-0.70). Every Var was already nearest to its own genre.
- Fix in the generator, not in the check: Bolero keeps 8th maracas at every level; Slow Rock keeps the triplet hat at
  every level. Second run: 15/15.
- The checks are the generator's spec, not a held-out test: the generator was adjusted once against them.

## Limits (what this does not show)
- **How it sounds is UNVERIFIED.** Listening renders for seed 1 of each genre (MIDI and MP3, FluidR3 GM soundfont) are
  in the project files, folder `aiarranger-style-gen`, for the Owner to judge. No L2/L3 claim; nothing was loaded into a
  Pa5X; NF-12A/NF-12B/NF-13, NATIVE_SOUND_WRITE_HOLD and Hardware Acceptance untouched.
- Variety is narrow: Var1 and Var2 are the same for many seeds (only Var3/Var4 must differ), and Fill1-Fill3 use the
  same two figures. Rumba Var3 is close to the signature floor (0.762).
- Sounds are placeholders (GM drum kit, bass program 33, piano or nylon guitar); sound mapping to Pa5X is not verified.
- Signature references are the three hand-written P3 sketches, not real Korg Styles.
- Author-run only; independent review PENDING.
