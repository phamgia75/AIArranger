# Phase 1 — `.stg` structure as this repo implements it (L1 spec)

Status: **L1 only (structure and round trip in software).** Nothing here is verified on a Pa5X (L2/L3 = NOT_TESTED).
Source of truth is the repo's own writer/validator at main `0eb6d098`; every claim cites file:line. Where the repo
itself marks something unknown, this spec says UNVERIFIED and does not fill it in from other Korg lines.

## 1. Container: Root tree (`src/media/panative/root_tree.h`)
- File = `Root\0\x01\0` + u32-BE length of the rest (root_tree.h:104-105). No checksum, no free bytes (root_tree.h:13).
- Node = `tag NUL name NUL u32-BE payloadLength payload` (root_tree.h:7); tag is Root/Branch/Leaf; Branch payload is child nodes.
- Limits: depth ≤ 32 (root_tree.h:27), ≤ 65536 nodes (root_tree.h:28). `write(parse(f)) == f` for every accepted file (root_tree.h:13).

## 2. Tree written by `buildStructuralStg` (`stg_native_writer.cpp`)
```
StageDescription.xml          PARAMS: Setupscene, Tempo@value, Signature@value "n/d", Track1-8Params ...   (:337-351)
Main.ssn/
  SongStyle1.scn/
    SceneDescription.xml      RESOURCE name=Synthetic.stc ...; PARAMS TimeSignature(default meter)        (:369-400)
    Synthetic.stc/            .stc name is always "Synthetic" (spec.name, :324) — CanonicalStyle.identity is not written
      ClipDescription.xml     StyleClip v7, Tempo@bpm                                                       (:361-366)
      Main.ssn/
        <Element>.scn ×15     Intro1..End3, names from kElementMappings (canonical_style.h:51)
          <Role>.pdc/         one per track; Bass Drum Perc Acc1..Acc5 = role 1..8 (:24, :423)
            ClipDescription.xml  PadClip v4: Loop@length=bars, Loop@number = 0 loop / 1 one-shot, 24-entry CHORD_TABLE all cv=1 (:433-461)
            Main.mid             SMF, see §3                                                              (:177-249)
          SceneDescription.xml   RESOURCE name=<Role>.pdc track=<role> type=PadClip; PARAMS TimeSignature (:465-480)
      MFX.mid, PadSet1.scn, KbdSet1..4.scn  (structural; built by kst_builders.h)
```
- TimeSignature `denominator` is log2 of the musical denominator (:469-477).
- Tempo string = `formatCanonicalTempoBpm` → integer if within 1e-6, else 2 decimals (:26-36).

## 3. Track SMF (`midiFor`, stg_native_writer.cpp:177-249; `kst_builders.h:65-85`)
- Format 1, 2 tracks, division 384.
- Track 0 at tick 0: FF58 (num, log2 den, 24, 8), FF51 µs = `uint32(60e6 / tempoBpm)`, CC0 MSB, CC32 LSB, PC.
- Track 1: all events on **MIDI channel 1**; tick = `event.tick − loopStart`; note-on 0x90, note-off 0x80 vel 0 at tick+duration; CC 0xB0; pitch bend 0xE0 LSB/MSB.
  Sustain/Expression/Mix are written as plain CC. CC0/CC32 and Keyswitch/articulation are refused.
- Same tick ordering: stable sort by (tick, order), note-off order 0 before everything else order 1 (kst_builders.h:65-66).
- End of track at `loopEnd − loopStart`.

## 4. Writer envelope (refusals, from `preflight` :45-73 and the harness loss audit)
| Input | Writer |
|---|---|
| more than one CV, or CV ≠ 1 | refuses "native CV mapping unresolved" |
| user bank (MSB 120/121, LSB 64-75) | refuses "native sound write hold" (NATIVE_SOUND_WRITE_HOLD) |
| sound selection unknown | refuses |
| Keyswitch, CC0/CC32 in events | refuses "unsupported track event" |
| NTT, Wrap, BassInv, GuitarMode, real CHORD_TABLE, Korg SysEx | not written (listed as unresolved blockers, stg_native_writer.h:25-31) |

## 5. Information the writer drops without an error (measured, `phase1-native/results_phase1.json` → `loss_audit`)
identity (always "Synthetic"), provenance, loopStart (shifted to 0), event channel (always 1), track parameters
(chordFollow/NTR/limits…), CV referenceRoot/referenceChord, event kind Sustain/Expression/Mix (kept as CC data),
tempo beyond 2 decimals (see F-1).

## 6. Findings for the product team (no src change made)
- **F-1 tempo written two ways.** Stage/StyleClip Tempo is the 2-decimal string; the SMF FF51 uses the exact value.
  For 193 of 200 tempos with more than 2 decimals the two disagree inside one file. Low impact (< 0.01 BPM) but a
  reader must pick one; this harness reads the Stage string.
- **F-2 validator leniency.** `validateNativeStg` accepted mutated files that the research decoder rejects:
  unmatched note-off (50), missing/bad PadClip `Loop` (20), same-pitch re-trigger (7), missing Stage Tempo (1),
  out of 10 000 byte mutations of one file.
- **F-3 no integrity check.** 96 of 10 000 byte mutations were accepted by both validator and decoder but changed the
  music (e.g. a pitch byte). Expected for a format with no checksum; L1 validation is structural only.
- **F-4 same-pitch overlap is not representable** on one channel; the writer writes it anyway and the decoder refuses it
  (200/200 probes) rather than guess.
- **F-5 three PHASE1_TEST_DESIGN §3.3 negatives are written silently:** missing Var1, same-key overlap, a track that
  requests chord following (dropped). Research prototype `phase1-native/strict_preflight.{h,cpp}` (S1-S3) rejects all three
  with no false flags on 503 accepted inputs. Adopting it changes the product writer → Owner / product-team decision.

Update 2026-12-14 (L2, [12 real files](results/PHASE1_L2_REAL_FILES.md)): F-4 overlaps occur in 11/12 real files,
so they must be read, not refused; F-5 S2 is now a warning in the product branch (PR 113), S1 and S3 stay refusals.

## 7. Not known (UNVERIFIED, needs L2/L3 with Owner files on the Owner's machine)
L2 (2026-12-14) answered where NTT, NTR, key range, wrap, retrigger and ORIGINAL_CHORD live and their value ranges
(R-2), and that chord following is a Style-level bitmask (R-3); meanings of the bitmask, Loop -1/0 and the Korg SysEx
blocks are still unknown.
Real Pa5X-saved files differ (STAGE v2 r0, PadClip r3, selects at tick 24 — repo notes); Korg SysEx blocks; CV2-6
encoding; NTT/Wrap/BassInv/GuitarMode encoding; real CHORD_TABLE semantics; how a Pa5X reacts to these files.
