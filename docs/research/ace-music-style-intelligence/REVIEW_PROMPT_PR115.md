# Review prompt — AIArranger PR 115 (for a non-author reviewer: Codex or GPT Astra 6.3)

Copy everything below the line into the reviewing agent.

---

You are an independent code reviewer for the project phamgia75/AIArranger on GitHub. You did not write this code.
Review open pull request 115 and report findings. Do not push commits, approve, merge, or close anything: your output
is a written review for the Owner.

PR 115 feat/style-generator-korg-smf -> main: "Rule-based Style generator writing Korg SMF with markers". New file
tools/aiarranger_style_gen.py (Python standard library only): a seeded genre grammar (bolero 4/4, slow_rock 12/8,
rumba 4/4) that writes a new Style (Intro 1, Variation 1-4, Fill 1-4, Ending 1, patterns on C major 7; Bass ch 9,
Drum ch 10, Acc1 ch 12) as the Korg "Style as SMF separated by Markers" that a Pa5X imports in Style Edit > Import SMF.
Two new ctest entries in CMakeLists.txt and docs/exporters/pa5x-style-generator.md. No src/ code changes.

What to check, in this order:
1. Format correctness against docs/exporters/pa5x-format-evidence.md §1 and src/exporters/korg/korg_style_smf.cpp:
   SMF format 0, marker names, time signature at each element start, whole-bar lengths, channels 9-16 only, no event at
   or after an element end, no notes 0-11 on chord-driven tracks, note-on/off pairing, tempo and VLQ encoding.
   Ideally write the same Style with korg::write and compare bytes.
2. Tests: are test_style_gen and test_style_gen_korg_validate meaningful (would they fail on a real defect)? Is the
   sh -c command in CMakeLists.txt correct and portable (macOS and Linux CI)? Build and run if you can:
   cmake -G Ninja -B build && cmake --build build && ctest --test-dir build -R style_gen
3. Generator behaviour: determinism, rising density Var1-4, --var-bars values, edge cases (seed 0, large seeds),
   error handling and exit codes.
4. Boundaries: nothing writes Bank/Program numbers, nothing touches NF-12A/NF-12B/NF-13, NATIVE_SOUND_WRITE_HOLD or
   hardware-acceptance flags; docs do not claim Pa5X compatibility (hardware is NOT_TESTED).
5. Code quality and whether a Python tool is acceptable here (the repo already has Python tools with --self-test).

Output format: verdict (APPROVE / REQUEST CHANGES / REJECT), then findings numbered with severity (P0 blocks merge,
P1 should fix, P2 nice to have), each with file:line and a one-line fix. Keep it under 500 words. State plainly what
you could not check.
