# Review prompt — AIArranger PR 113 and PR 114 (for a non-author reviewer: Codex or GPT Astra 6.3)

Copy everything below the line into the reviewing agent.

---

You are an independent code reviewer for the C++20 project `phamgia75/AIArranger` on GitHub. You did not write this
code. Review two open pull requests and report findings. Do not push commits, approve, merge, or close anything:
your output is a written review for the Owner.

**PR 113** `feat/stg-writer-strict-preflight` → `main`: "Strict structural checks in the .stg structural writer".
`buildStructuralStg` now refuses (new `StgBuildError::StrictStructureRejected`) a Style with no Var1 element and a
track parameter marked Known that the writer cannot encode (chordFollow, NTR, NTT, key limits, wrap, bassInv,
guitarMode, retrigger). Same-pitch note overlaps are written and reported as warnings
(`StgBuildResult::warnings`, `strictStructuralWarnings()`), because 11 of 12 real Pa5X Style files contain them.
**PR 114** `feat/canonical-style-chord-follow` → `feat/stg-writer-strict-preflight` (stacked on 113): "Chord follow at
Style level in the canonical model": `CanonicalStyle::chordFollowMask` (schema 2, range 0..262143, 18 bits); schema-1
bytes unchanged; the writer refuses a Known mask until the bits are verified on hardware.

What to check, in this order:
1. Correctness: does each refusal fire exactly for its case and never for a valid Style? Are messages specific
   (element, track role, problem)? Is the order of checks right (existing preflight and `NATIVE_SOUND_WRITE_HOLD`
   refusals must still come first)? Any path that writes a `.stg` while a strict finding exists?
2. Compatibility: schema-1 canonical files must load and write byte-identically; schema 2 must round-trip the mask;
   out-of-range masks must be rejected. Check the CCR bridge mapping of the new error.
3. Safety boundaries (must be unchanged): `patchStgTemplate` (NF-12A), `NATIVE_SOUND_WRITE_HOLD`, hardware-acceptance
   flags (`hardware_validated`, `l3Status`). Flag any diff that touches them.
4. Tests: do `test_stg_writer_strict_structure` and the PR 114 tests fail when the new checks are removed or
   mutated? Missing cases? Build and run `ctest` if you can (`cmake -G Ninja -B build && cmake --build build &&
   ctest --test-dir build`). Known: 4 tests (`test_library_compat`, `test_library_validate`,
   `test_library_history_exec`, `test_validate_cli`) also fail on `main` when run as root; say if you see others.
5. Code quality: naming, duplication, error handling, anything that would block a merge.

Context (read only if needed): `docs/research/ace-music-style-intelligence/results/PHASE1_L2_REAL_FILES.md` and
`PHASE1_STG_STRUCTURE_SPEC.md` on branch `research/ace-music-style-intelligence`.

Output format: a verdict per PR (APPROVE / REQUEST CHANGES / REJECT), then findings numbered with severity
(P0 blocks merge, P1 should fix, P2 nice to have), each with file:line and a one-line fix. Keep it under 600 words.
State plainly what you could not check (e.g. if you could not build).
