# MISSION — AIArranger: ACE Music & Style Intelligence

Source: Owner directive (Pham), 2026-12-14. This file restates it; the directive wins on conflict.

## North Star
AIArranger understands music structure and native Korg Pa5X Style structure; converts audio/MP3 into clean,
editable Style Elements (score/MIDI); and finally exports a Pa5X-compatible Style that is verified.
ACE Music is one candidate technology, not the centre of the architecture.
Success is not integrating ACE Music. Success is AIArranger understanding, generating, reconstructing and
validating professional Pa5X Styles.

## Scope (three capabilities only)
- A. AI Style Generator — reusable accompaniment patterns by genre, tempo, meter, chord, instrument, Style structure.
- B. AI Audio-to-Style — Audio → separation → transcription → beat/chord/structure → clean MIDI patterns →
  Style Elements → native Pa5X Style.
- C. ABC-to-MIDI — ACE score-only mode and ABC → structured, editable MIDI; test limits (polyphony, multitrack,
  rhythm, articulation, dynamics, chords, instrument mapping). An ABC score is not a full multitrack arrangement.

Non-goals: singing, lyrics, voice cloning, commercial text-to-song, streaming, replacing the realtime arranger engine.

## Invariants
- Preserve the C++ core and realtime path; inference stays outside realtime.
- Model-independent Style Intelligence Core; providers behind adapters.
- Deterministic validation around probabilistic AI. Evidence before claims.
- Audio that sounds good ≠ a Style that plays correctly. Test pass ≠ architecture correctness ≠ hardware acceptance.
- First vertical slice genres: Vietnamese Bolero, Slow Rock, Rumba.

## Hard boundaries
See `AGENTS.md` → Rules. In short: research branch only, no product core changes, holds untouched,
no hardware actions, no private data uploads, no paid resources, no self-approval.

## Owner decisions on record
- 2026-12-14 07:28 — **Execution model update.** Claude Duet is Mission Lead, Research Engineer, Software Architect,
  Coding Agent and Test Engineer, and does the work directly in Claude Code Cloud (Duet credit). No dependency on
  Claude Ultra/Max quota; the Mac ACE run is optional input, not a wait. Priority order:
  (1) deep native Korg Pa5X Style structure; (2) Audio-to-Style (separation, transcription, MIDI cleanup, Style
  Elements); (3) AI Style Generator; (4) ABC-to-MIDI and ACE score-only. "Korg Pa5X Style Intelligence is the core
  technology asset; ACE is a replaceable candidate." Deliver working prototypes, tests and benchmarks, not only
  reports. Independent review: Gemini 4 Carbon if reachable; the author never gives the final review. All earlier
  boundaries, licence holds, gates and stop rules stay. Owner is asked only for real blockers, scope change, cost,
  hardware acceptance or product-core integration.
- 2026-12-14: mission opened; Claude Duet runs it; research and isolated prototypes may proceed without asking
  at each step; architecture changes, hardware acceptance, production integration and spend need Owner approval.
- 2026-12-14: official repo is `phamgia75/AIArranger` (Owner: "đã đồng bộ 100% lên GitHub").
- 2026-12-14: ACE Music is not downloaded to the cloud. ACE score-only tests run locally on the Owner's Mac
  through a local Claude Code session, following [LOCAL_ACE_BRIEF.md](LOCAL_ACE_BRIEF.md). Local Claude Code:
  Max plan first, Claude API when its limit runs out; for 2026-12-14 the Owner chose the API.
- From BRD v3.2 (2026-08-22, Owner-authored): deterministic renderer (Provider #0) is the default champion;
  neural providers are challengers only.
