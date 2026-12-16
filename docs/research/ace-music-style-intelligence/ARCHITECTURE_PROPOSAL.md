# ARCHITECTURE PROPOSAL — Style Intelligence for AIArranger (draft for the Owner)

Status: **DRAFT, author's proposal (Claude, research session), 2026-12-16.** Not reviewed by a non-author reviewer
(PLAN → independent review PENDING). Not approved. Nothing here changes product code, NF-12A, NATIVE_SOUND_WRITE_HOLD
or Hardware Acceptance. Every number cites a row of [EVIDENCE.md](EVIDENCE.md).

## 1. Where each priority stands (2026-12-16)

| Priority | Result | Evidence | Verdict |
|---|---|---|---|
| 1. Native Pa5X Style | `.stg` spec from the code; L1 round trip 500/500 byte-exact; 12 real Pa5X files read (L2); per-track params NTT/NTR/KeyRange/Wrap/ReTrigger written and read back 300/300; chord follow as a Style-level mask; strict writer checks in draft PRs 113, 114 | E-11, E-15–E-18 | **L1 VERIFIED, L2 read-only VERIFIED; L3 (loads and plays on a Pa5X) NOT DONE.** No AIArranger Style has been loaded on hardware. |
| 2. Audio-to-Style | beat 0.98 and downbeat 0.93 PASS; chord v6 PASS on #6, FAIL on #7 (Rumba 0.62); drum separation PASS; **bass separation FAIL** (+0.7 dB, Spleeter −14.8 dB); end-to-end 6/6 L1-valid `.stg` but drum/bass loops FAIL | E-13, E-14, E-19–E-21, E-24 | **PARTIAL.** Harmony and timing usable; bass and drum parts from mixed audio are not. |
| 3. AI Style Generator | seeded genre grammar writes full Styles (Intro, Var1-4, Fill1-4, Break, End); 15/15 L1-valid, 0 rule violations in 5,940 renders | E-22 | **L1 VERIFIED.** Owner on the lead-sheet backing renders that use these Styles: "Nghe tạm được" (acceptable for now). L3 not done. |
| 4. ABC-to-MIDI / ACE | deterministic ABC→MIDI 803/803 notes; ACE runs on the Mac (MLX 4-bit, ~23 s, ~4 GB, deterministic per seed); ABC valid 14–15/15; **controllability 20–27 % (FAIL)**; with the header guard + bar pairing, 13–14/15 real ACE scores become a passing Style backing | E-5, E-23, E-25–E-28 | **Usable as an optional lead-sheet source behind a guard. COMMERCIAL HOLD.** |

## 2. Proposed reference pipeline

One rule: every path ends in the same canonical Style model and the same writer with its strict checks. No path writes
`.stg` bytes on its own.

```
          ┌─────────────── Sources (providers, swappable) ───────────────┐
 audio ──▶│ A. Audio analysis: beat+downbeat (prior), chord v6, drum sep │──┐
 genre ──▶│ B. Style generator: seeded genre grammar (provider #0)       │──┤
 ABC   ──▶│ C. Lead sheet: P1 ABC→MIDI (+ optional ACE score-only,       │──┤
          │    always through the header guard + bar pairing)            │  │
          └──────────────────────────────────────────────────────────────┘  │
                                                                            ▼
                 Pattern layer (P3): loop extraction, groove, re-voicing to chord rules
                                                                            ▼
                 Canonical Style (schema 2: elements, per-track params, Style-level chord-follow mask)
                                                                            ▼
                 Writer + strict preflight (PR 113/114 checks; refuses unverified bits)
                                                                            ▼
                 `.stg` file ──▶ L1 tests (cloud) ──▶ L2 read (Mac) ──▶ L3 on Pa5X (Owner-approved only)
```

Interfaces (research prototypes exist for each; product integration is an Owner decision):
- `Source → MidiSections`: tempo, meter, bar grid, chord timeline, per-part MIDI (drum, bass, chord, melody).
- `MidiSections → StylePatterns` (P3): one loopable pattern per element and part, with the chord the pattern was written on.
- `StylePatterns → CanonicalStyle`: element mapping and per-track params.
- Each source carries a provenance tag (provider, version, licence) so a COMMERCIAL HOLD source can be kept out of a shipped build.

## 3. What the evidence says to adopt, keep researching, or drop
- **Adopt (research → product candidate, needs Owner OK):** strict writer checks (PR 113), Style-level chord follow
  (PR 114), per-track params writer, P1 ABC→MIDI, P3 pattern layer, genre grammar generator, beat/downbeat with genre prior.
- **Keep researching:** chord recognition on Rumba-like voicings (v6 fails on #7); bass and drum parts from mixed audio
  (no licence-clean separator passed; Spleeter failed on bass).
- **Optional, behind a switch:** ACE score-only as a lead-sheet source. It is fast and repeatable on the Mac, but it does
  not obey the requested meter/key/tempo, gives only chords + one melody line (no accompaniment), and its licence is on
  COMMERCIAL HOLD (§4.2 revenue/affiliates, §4.3 music-generation services, §5.3 no training). Not for a commercial build
  until the licence question is settled.
- **Drop:** Spleeter for bass; ACE 8-bit (no gain over 4-bit, +1 GB).

## 4. Decisions only the Owner can take (answered 2026-12-16, see §4b)
1. Hardware L3: whether and when a research Style may be loaded on the Pa5X (NATIVE_SOUND_WRITE_HOLD and Hardware
   Acceptance stay as they are until then).
2. Product integration: whether PRs 113 and 114 (draft) go to product review, and whether the per-track params writer
   and generator move from research to product.
3. ACE: keep as research-only, or seek a legal reading / licence from the licensor for commercial use.
4. Audio-to-Style scope: ship chords + timing only (drums/bass from the generator), or fund more work on separation.
5. Independent review: which reviewer (Gemini 4 Carbon or another non-author) and how they get access.

## 4b. Owner answers (2026-12-16 21:21 VN, quoted, then how they are applied)
> "1. File style theo đúng định dạng korg có thể đọc được / 2. Có / 3. Giữ để nghiên cứu / 4. Tôi không quan tâm là
> tách từng track hay dùng AI tạo sinh để tái tạo lại, quan trọng là càng giống bản gốc càng tốt và giả lập sát nhất
> với các nhạc cụ của file audio. File style không có chord progression, thường chỉ là Cmajor7 và kéo dài khoảng 4
> measures, 8 measures, 16 measures hoắc 32 meassure / 5. Review có thể dùng codex hoặc gpt astra 6.3 lúc cần review
> gửi tôi prompt để tôi chuyển tiếp cho agent khác"

- **D-1 (Hardware L3):** deliver a test Style in the exact Korg format that the Pa5X can read. The Owner loads it on
  the device himself. Duet writes nothing to the Pa5X; NATIVE_SOUND_WRITE_HOLD, NF-12A/NF-12B/NF-13 and Hardware
  Acceptance stay unchanged. Acceptance rules for the file are fixed before it is built.
- **D-2 (product review):** yes. PRs 113 and 114 are marked ready for review (2026-12-16); the Style generator follows
  as its own PR. No merge to main without the Owner.
- **D-3 (ACE):** research-only. No commercial use while the licence is on COMMERCIAL HOLD.
- **D-4 (Audio-to-Style):** the method is open (per-track separation or generative re-creation); the measure is how
  close the result is to the original audio and its instruments. A Style holds no chord progression: patterns are
  written on a Cmaj7 reference and last 4, 8, 16 or 32 measures. This replaces "chords + timing only" as the target.
- **D-5 (independent review):** Codex or GPT Astra 6.3. Duet writes a self-contained review prompt; the Owner forwards
  it. First prompt: [REVIEW_PROMPT_PR113_114.md](REVIEW_PROMPT_PR113_114.md).

## 5. Not verified (do not read the tables above as more than they say)
- No Style from any path has been loaded or played on a Pa5X (L3).
- How the generated Styles sound: only the Owner's "acceptable for now" on the backing demo renders; GM soundfont renders.
- All test material is synthetic, except the 12 real Pa5X files read on the Mac (read-only) and the ACE scores.
- One open converter case: 4-bit ACE Slow Rock seed 4 (meter line under `V:`) is still flagged by P1; it could not be
  reproduced in the cloud without the score excerpt. It does not change any verdict above.
- Author-run throughout; independent review PENDING (prompt for PRs 113/114 ready, D-5).
