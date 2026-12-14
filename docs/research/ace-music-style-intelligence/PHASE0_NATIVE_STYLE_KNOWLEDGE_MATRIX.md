# Phase 0: Native Korg Pa5X Style Knowledge Matrix (evidence audit)

Read-only evidence audit. It records what AIArranger can show it knows about native Korg Pa5X Styles, with a citation
for each claim. It changes no code, test, hold or acceptance status. Claims in other repository documents are quoted as
those documents' claims, and the audit says where it could not find the underlying record.

## 1. Scope and base commit

| Item | Value |
|---|---|
| Repository | AIArranger (C++20), clone at `/home/claude/aiarranger` |
| Branch | `research/ace-music-style-intelligence` |
| Base commit | `0eb6d098409aee1710dd18a892782a79be630d49` (= `main`; shallow clone, one commit visible) |
| Audit date | 2026-12-14 |
| Method | Read-only sweep of the docs and source listed in §1.1. No build or test run. Owner-gated (private-corpus) results are taken from the docs that record them. They were not re-run. |
| Out of scope | Yamaha SFF1/SFF2 semantics. They are used only where the Pa5X path inherits them. |

### 1.1 Sources swept

- Docs:
  - `docs/exporters/pa5x-*.md`
  - `docs/research/PA5X_*.md`, `PA_MANAGER_*.md`, `KST_*.md`
  - `docs/research/pa-studio/*.md`
  - `docs/PA5X_FIRST_{BASELINE_AUDIT,EXECUTION_LOG,ROADMAP}.md`
  - `docs/PA5X_KST_EXPORT_PLAN.md`
  - `docs/COMPATIBILITY_VALIDATION_MATRIX.md`
  - `docs/KORG_PA_MANAGER_FEATURE_PARITY.md`
  - `docs/strategy/KORG_FIRST_VALIDATION_STRATEGY.md`
  - `docs/evidence/**`
  - `docs/gate-plans/GATE_8..11*`
  - `docs/importers/casm-structure-notes.md`
- Source:
  - `src/media/panative/*`
  - `src/exporters/korg/*`
  - `src/intelligence/target_capability.h`
  - `src/ui/studio/style_converter_controller.h`
  - `src/aimt/**`
  - `tools/aimt_*.cpp`, `tools/aiarranger_stg_diff.cpp`
- Tests and fixtures:
  - `tests/aimt/*`, `tests/integration/*`, `tests/exporters/*`
  - `tests/support/*`, `tests/golden/*`, `tests/fixtures/*`
  - `fixtures/**`
- Build: `CMakeLists.txt`

### 1.2 Status legend (strict)

| Status | Used only when |
|---|---|
| **VERIFIED-hardware** | A committed doc records a result from an actual Pa5X device for this exact topic. |
| **VERIFIED-file-roundtrip** | The fact was checked against real Pa5X-written files, either as a byte-identical parse→write round trip or as an observation that held in every measured file. The check was owner-gated on a private copy, and its counts are recorded in a committed doc. **No AIArranger-written file has been loaded on a Pa5X.** |
| **INFERRED** | The fact comes from a Korg manual but was not tested, from **another Korg line** (marked "other-Korg"), from PA Manager, or from reasoning or engineering choice. |
| **UNKNOWN** | No manual, owner file or test in the repo establishes it. |

**Headline:** no Style-format topic is VERIFIED-hardware.

The only committed Pa5X hardware record is `docs/evidence/hardware/2026-11-05-pa5x-midi-audit.md`. It is an
unattended MIDI-traffic audit:
- No operator and no ear check (line 8).
- No Import/Export SMF (lines 29-32).

The execution log cites later hardware records, for example `docs/evidence/hardware/2026-11-07-pa5x-gate2-chords.md`
(`docs/PA5X_FIRST_EXECUTION_LOG.md:76-90`). Those files are **not present** at the base commit (`git ls-files
docs/evidence` lists only the 11-05 file under `hardware/`). None of them concerns loading a Style.

## 2. Native Style Knowledge Matrix

Abbreviations:
- **W3-W5** = `docs/research/pa-studio/PA5X_NATIVE_KST_W3_W5.md`.
- **OBS-NAMES** = `tests/support/kst_observed_names.h`. It holds structure names only, with no values, taken from the
  owner KST survey of 2026-11-14 (443 `.stg`, 438 `.pdc` and 1 053 `.ksc` files).
- **MAN5** = Pa5X User Manual v1.4, as cited in the repo.

| # | Topic | Status | What is known (1-2 lines) | Evidence | Gaps |
|---|---|---|---|---|---|
| 1a | **Style Elements: native set and counts** | VERIFIED-file-roundtrip | The native `.stg` has 15 element scenes with constant role/scenenum pairs: Intro1 4/1, Intro2 5/2, CountIn 11/3, Var1-4 0-3/4-7, Fill1-2 6-7/8-9, Fill3-4 13-14/10-11, Break 10/12, End1-2 8-9/13-14, End3 12/15. | W3-W5:32-34; `src/media/panative/canonical_style.h:50-51` (`kElementMappings`); `stg_differential_analyzer.h:113` ("15 observed elements") | Element semantics on the device (when Count-In plays, Break length) are untested. The `NextScenes@SceneN` meaning (OBS-NAMES:1304, 1491) is not decoded. |
| 1b | **Style Elements: SMF-marker import route** | INFERRED (Pa5X MAN5 p.1035-1036; grammar from the other-Korg Pa2X/Pa800 tutorial) | Markers `EnCVn`, lowercase only: `v1-4`, `i1-3`, `f1-4`, `e1-3`, plus `br` with no number. Exporter writes V1-4, I1-3, F1-4, E1-3, each as `cv1`. Break is reported, not exported. | `docs/exporters/pa5x-format-evidence.md:13-20, 31-32, 50-55`; `test_korg_style_smf`, `test_genos_to_korg_mapper`, `test_synthetic_style_e2e` | The Pa5X Import SMF was **never run** (`pa5x-hardware-validation.md:123`, roadmap P1.2 `docs/PA5X_FIRST_ROADMAP.md:27`). The `br` form and the Intro 3 "Count In" behaviour are unconfirmed. |
| 2a | **Chord Variations / CTabs: structure names** | VERIFIED-file-roundtrip (names only) | Each style track PadClip holds `ORIGINAL_CHORD/CV1..CV6` (`@chord`, `@root`) and a `CHORD_TABLE` with 24 chord-family children (Aug … Sus4), each carrying `@cv`. Multi-CV recordings appear as extra SMF tracks in the track's `Main.mid` (analyzer hypothesis). | OBS-NAMES:174-198, 211-215, 500, 542-543; `stg_differential_analyzer.h:151-160` (CV sources incl. `smf_track`, `chord_table_ref`) | Values are not decoded. That an SMF track equals one CV is a hypothesis tested only on synthetic fixtures (`tests/integration/test_nf12a_stg_diff.cpp:2926-2981`). |
| 2b | **Chord Variations / CTabs: semantics and CV2-CV6 encoding** | UNKNOWN | The writer supports CV1 only. It emits a uniform 24-entry `CHORD_TABLE` with every family mapped to `cv="1"`. Any multi-CV input fails closed (`UnresolvedMultiCvNativeEncoding`). The manual gives CV1-6 for Variations and CV1-2 for the other elements (other-Korg: SMF route). | `stg_native_writer.cpp:429-452`; `stg_native_writer.h:10,25-31`; `ccr_canonical_stg_bridge.cpp:102-121`; `stg_template_audit.cpp:2108, 2126` ("NF-12A.1 pending"); `pa5x-format-evidence.md:20`; capability `max_cv_variation=6` (`target_capability.h:430-432`) | Unknowns: the CHORD_TABLE value meaning; the reference chord per CV (`ORIGINAL_CHORD`); CV2-CV6 placement (NF-12A.1/.2). The Genos source has no CVs (`pa5x-format-evidence.md:55`). |
| 3 | **Tracks (Drum, Perc, Bass, Acc1-5)** | VERIFIED-file-roundtrip (layout); INFERRED (channels) | 8 style tracks. The clip number per name is constant: `Bass.pdc` 1, `Drum.pdc` 2, `Perc.pdc` 3, `Acc1-5.pdc` 4-8, `Chords.csc` 10; TrackRole n→n-1. The StyleClip scene routes t1..t8 to 9..16, and the validator enforces this. In native PadClips all notes are on **channel 1**. The SMF route uses ch Bass 9, Drum 10, Perc 11, Acc1-5 12-16 (other-Korg tutorial, plus MAN5). | W3-W5:21-23, 34-36; `stg_validator.cpp:186-187`; `stg_native_writer.cpp:24, 384-396`; `pa5x-format-evidence.md:18, 57-60`; `target_capability.h:434-441` | The writer's `t9=27`, `t10=25` (`stg_native_writer.cpp:394-395`) are not checked by the validator or cited to an observation. Live output on ch 9-16 is UNCONFIRMED on hardware (log row 75, `PA5X_FIRST_EXECUTION_LOG.md:95`). |
| 4a | **Chord recognition and transposition: native parameter names** | VERIFIED-file-roundtrip (names only) | Per-track PadClip PARAMS observed: `NTT@value`, `NTR@value`, `WrapAroundDegree`, `KeyHigh/KeyLow/KeyRange`, `LimitKeyRange`, `ChordFollow`, `ReTrigger@mode`, `Pattern@type`, `Capo`, `StringLow/High`, `HumanizeGuitar`, `Tension`, `NoiseOffset`, `DrumMap@chordsensitive/kick/snare/table`, `FillMode`. **`GuitarMode` and `BassInv` are not observed element names.** | OBS-NAMES:526-553 (stg), 209, 225 (pad); full name list via `grep PARAMS/ tests/support/kst_observed_names.h` | No value is decoded. The mapping of Guitar Mode and Bass Inversion onto observed names (e.g. `Pattern`, `HumanizeGuitar`) is UNKNOWN. |
| 4b | **Chord recognition and transposition: semantics on Pa5X** | UNKNOWN | The writer and bridge leave NTT/NTR/Wrap/BassInv/GuitarMode as `Unknown` and list them as blockers. The template audit blocks inheriting any of them (NF-12A.2/3). AIArranger's own NTT engine is built from music theory and Yamaha NTR/NTT concepts. Its A/B calibration targets Yamaha hardware. | `ccr_canonical_stg_bridge.cpp:112-119`; `stg_native_writer.h:25-31`; `stg_template_audit.cpp:2325-2336`; `docs/gate-plans/GATE_8_NTR_NTT_EXTERNAL_PLAYBACK.md:15-31`; `GATE_10B_NTT_CALIBRATION.md:3-13` | Pa5X chord recognition behaviour is untested. The Gate 2 hardware captures exercised **AIArranger's** detector on Pa5X keyboard MIDI, not the Pa5X engine, and their records are absent from the repo. Gate 8/10B are Yamaha-oriented. The Korg A/B is `DEFERRED_BY_PTH` (`KORG_FIRST_VALIDATION_STRATEGY.md:61`). |
| 5a | **Meter / PPQ encoding** | VERIFIED-file-roundtrip | Division is 384 PPQ throughout. `TimeSignature` is `numerator` + `denominator` as log2 + `beatsubdivisions`, the same encoding as SMF meta 0x58. The validator rejects any MIDI leaf not at 384 PPQN. | W3-W5:38, 46-47; `stg_validator.cpp:206`; `stg_native_writer.cpp:369-377, 466-476` | Mixed or odd meters beyond the observed set are untested. `beatsubdivisions` semantics are UNKNOWN. |
| 5b | **Tempo / length / loop boundaries** | INFERRED | The writer emits StageDescription `Tempo`/`Signature`, StyleClip `Tempo@bpm`, and per-PadClip `Loop length=<bars> number=<0 loop / 1 one-shot>`. In the owner files these values **vary**, so W3 omitted them as UNKNOWN. SMF route rules: CC0/CC32/PC and time signature at tick 0; a note crossing the last bar appends a measure (other-Korg: Pa4X manual). | `stg_native_writer.cpp:337-366, 449-452`; W3-W5:51-53; `stg_template_audit.cpp:1966-2030`; `pa5x-format-evidence.md:22-25` | The meaning of `Loop@number` (0 = loop) is an assumption with no cited observation. Pa5X defaults for omitted tempo/loop/sync are W6 open item 3 (W3-W5:104). |
| 6a | **MIDI events: leaf layout** | VERIFIED-file-roundtrip | PadClip `Main.mid` is **SMF format 1** (2-5 tracks) in 438/438 files: track 1 holds meta events, SysEx and the sound select; track 2 holds the notes. KBD Set parts and `MFX.mid` are SMF0. The closure reader requires strict SMF 1.0. 4 owner Pad leaves carry a CC11 byte ≥ 0x80 (Pa5X-written, non-conformant). | W3-W5:21-23, 67-89 | A lenient reader for the 4 malformed leaves is an owner decision (W3-W5:107-108). |
| 6b | **Controllers / Korg SysEx / articulation** | UNKNOWN | Every Pad, KBD Set and Style track leaf carries Korg SysEx `F0 42 7F` / `F0 42 3F` (17 000 Style clips). Semantics are unknown, so the structural builder omits SysEx and post-PC controllers. The template audit blocks retained SysEx (NF-12A.4). The canonical model carries CC, pitch bend, sustain, expression, mix CCs and keyswitch. Capability flags claim DNC and Guitar Mode support for Pa5X **without a cited source** at the declaration. | W3-W5:27-30, 51; `stg_template_audit.cpp:2460-2476`; `canonical_style.h:19-25`; `ccr_canonical_stg_bridge.cpp:95-100`; `target_capability.h:445-448` | Unknowns: SysEx parameter block layout (track volume/pan/FX), W6 open item 2 (W3-W5:103); whether the Pa5X loads a Style without the SysEx, open item 1 (W3-W5:102). No DNC or articulation encoding is known. |
| 7a | **Sound mapping: reference rule** | VERIFIED-file-roundtrip (observation) | Sound refs are CC0/CC32/PC per channel in MIDI leaves. MSB 121 = Sound, 120 = Drum Kit. LSB 64-75 → `SOUND/USER(DK)nn.PCG`, slot = PC. On the owner copy: 32 152 resolved, 352 dangling, 0 unresolved, 4 problems. The rule holds for 98.9 % of 32 508 references. A tick-0 ch 1 bank/PC select is required on every `.pdc` `Main.mid`. | `kst_closure.h:1-8`; W3-W5:63-89; `stg_validator.cpp:224-233` | Not hardware-verified. Whether a Program Change on the Pa5X itself selects the same User slot is UNKNOWN (export plan K8, `PA5X_KST_EXPORT_PLAN.md:56`). |
| 7b | **Sound mapping: factory IDs** | INFERRED (Pa5X MAN5 appendix, untested) | A curated factory catalog of 55 entries (MAN5 pp.1572-1622) and a 14-sound starter map exist. The PC numbering is assumed **0-based**. Verified Pa5X sound mappings: **0 of 32**. The aimt path hard-codes Pop Kit 1 RR = 120/0/100 (MAN5 p.1621). | `src/exporters/korg/pa5x_sound_matcher.h:168-294`; `docs/exporters/sound-maps/pa5x-starter.soundmap:1-15`; `docs/exporters/pa5x-sound-mapping.md:3`; `tools/aimt_audio_to_stg.cpp:290-293` | PC base (0/1) is unconfirmed. Reproducing the full appendix needs an owner decision (`pa5x-format-evidence.md:119`). Drum-key coverage of non-GM notes is unverified. |
| 8a | **Container format and serialization** | VERIFIED-file-roundtrip | Root tree: `tag NUL name NUL u32-BE len payload`. One top `Root` named 0x01; file size = 11 + len. No checksum, compression or padding; Leaf = opaque SMF/XML. Owner copy: **4 097/4 097** trees parse and are **byte-identical** after parse→write. KORF files: 281/281 valid. | `src/media/panative/root_tree.h:1-13, 101-122`; `PA5X_FIRST_EXECUTION_LOG.md:258` (row 200); `tests/integration/test_kst_root_tree.cpp:198-226` (owner-gated `AIARR_KST_OWNER_COPY`) | Round trip proves the container, not the leaf meaning. A KST written by AIArranger has not been loaded on a Pa5X (W6). |
| 8b | **Metadata / XML schema / versions** | VERIFIED-file-roundtrip (names and constants) | Versions: Style `STAGE type=1 version=1 release=2`; `StyleClip` r7; `PadClip` v0 r4; `ChordClip` r4; `KeyboardSetClip` v0 r4. The XML declaration is constant in 71 273/71 273 leaves. Observed sets: 81 node paths, 501 element paths, 973 attribute names. The STAGE v1 r2 layout is checked by the validator. | W3-W5:14-18, 32-38, 57-59; OBS-NAMES (1 580 lines); `stg_validator.cpp:172-201`; `test_kst_native_writer` schema check | Value semantics of most attributes are UNKNOWN. Only one STAGE version was measured, and "other versions" use a `.ksa` branch that is not modelled (W3-W5:24-26). |
| 8c | **Native `.stg` writer output** | INFERRED (L1 structural only) | Two emit modes: `buildStructuralStg` from CanonicalStyle, and `patchStgTemplate` (owner template, NF-12A strict audit). The independent validator plus Root-tree round trip run before publish. Label: "STRUCTURALLY VALID - NOT VERIFIED ON A PA5X". | `stg_native_writer.h:19-38`; `ccr_canonical_stg_bridge.h:22-24, 130-133`; tests `test_ccr_canonical_stg_bridge`, `test_nf09_nf10_native_export`, `test_nf12a_template_hardening`, `test_nf12a_stg_diff` | Pa5X acceptance is UNKNOWN. A minimal Style needs how many tracks/elements? This is W6 open item 4 (W3-W5:105). |
| 9 | **Style Settings / Keyboard Sets / Pads** | VERIFIED-file-roundtrip (structure); UNKNOWN (values) | The Style embeds 4 KBD Sets as `<name>.ksc` in `KbdSet1-4.scn` (scenenum 25-28) and 4 Pads in `PadSet1.scn` (scenenum 15, tracks 17-20). There is no `.ksa` in STAGE v1 r2. `StageDescription.xml` PARAMS observed: `Setupscene`, `Tempo`, `Signature`, `Track1-8Params`, `Pad1-4Params`. DOC: Style → 4 KBD Sets and 4 Pads, and Sound per track with Element override (MAN5 p.84, 194, 932-934). | W3-W5:17-18, 24-26; OBS-NAMES:574-589; `docs/research/PA5X_KST_RESOURCE_MODEL.md:54-69`; writer constants `stg_native_writer.cpp:337-353` | Writer values (`fxGroup=0`, `mute=0`, `trackroute=3`) are not shown to be observed constants. `KeyboardProcessing` and `ControlFunctions` semantics are UNKNOWN. |
| 10a | **KST / sound resources: folder layout, closure, readers** | VERIFIED-file-roundtrip | KST folder names were observed in 3 owner KST copies. The KORF container reader was checked on 142/142 SET and 281/281 KST files. The Pa5X `RAM.KMP` item layout was checked on **one** owner backup. The OC31 decoder was checked on 1 804/1 804 items of **one Pa700-family SET** (other-Korg). SET→KST carries 105/105 resource files byte-identically against the Pa5X's own conversion. | `PA5X_KST_EXPORT_PLAN.md:49`; `panative_reader.h:1-14`; `pa5x_kmp.h:1-14`; `oc31.h:1-14`; `docs/research/pa-studio/PA5X_SET_TO_KST_EVIDENCE.md:14-42, 123-128` | All counts come from one pair or one backup. The `.STY/.PRF/.PAD` → `.stg/.ksc/.pdc` conversion (OC31 payloads) is **not done** (R3). |
| 10b | **KST / sound resources: Sound writing (PCG / PCM / Pa-native KMP)** | UNKNOWN | Writing `.PCG`/`.PCM`/Pa-native KMP is held (`NATIVE_SOUND_WRITE_HOLD`). The documented import routes (TXPROG/TXPERF/SF2/KMP-KSF) are written but never imported on the Pa5X (S6 not run). | `PA5X_KST_EXPORT_PLAN.md:53-60` (K5-K11); `docs/COMPATIBILITY_VALIDATION_MATRIX.md:9-14`; `docs/research/PA5X_EVIDENCE_BACKLOG.md:10-15` | Blocked on S6, the C0-C6 owner captures and the legal gates G1/G2/G5. |

### 2.1 Status counts (16 rows)

A row with two labels is counted under the label for the topic's primary claim:

- Rows 2a and 4a count as VERIFIED-file-roundtrip for their names.
- Row 3 counts as VERIFIED-file-roundtrip.
- Row 9 counts as VERIFIED-file-roundtrip for its structure.

| Status | Rows | Count |
|---|---|---|
| VERIFIED-hardware | — | **0** |
| VERIFIED-file-roundtrip | 1a, 2a, 3, 4a, 5a, 6a, 7a, 8a, 8b, 9, 10a | **11** |
| INFERRED | 1b, 5b, 7b, 8c | **4** |
| UNKNOWN | 2b, 4b, 6b, 10b | **4** |

The counts total 19 because rows 2, 4, 6, 7, 8 and 10 are split. Of the 10 topics the brief asked for, **none** is
hardware-verified. Every musical-behaviour question about chord, CV, NTT, loop and SysEx **semantics** is UNKNOWN or
INFERRED. The file-level knowledge is strong: the container, names, constants and reference rule were checked on owner
files.

### 2.2 Documentation drift to keep in mind

- `docs/PA5X_KST_EXPORT_PLAN.md:43,50` (2026-11-13) says "no owner-made Pa5X file exists" and gives K2 (.STG writer) as
  UNKNOWN/BLOCKED. `pa-studio/PA5X_KST_WRITER_ROADMAP.md:22` says the same. Both are **superseded** by the owner-copy
  survey of 2026-11-14 (W3-W5, log rows 200-206) and by the native `.stg` writer now in `src/media/panative/`.
- `docs/exporters/pa5x-format-evidence.md:11,120` and `src/exporters/korg/korg_style_smf.h:14` still say "native KST
  container undocumented / NOT written". That holds for the SMF exporter, but the native `.stg` path now exists.
- The capability lock `native_binary_write_authorized=false` (`target_capability.h:180, 451`) and the UI banner
  "Native .STY/.KST Export: HOLD" (`style_converter_controller.h:1421, 2297`) do not match what ships.
  `aiarranger-convert --format stg` and `aimt-audio-to-stg` **do publish native `.stg` bytes**. The flag is only
  asserted in a test (`tests/exporters/test_p5_canonical_arrangement.cpp:155-156`); the `.stg` path never reads it.
  This audit documents the mismatch and changes nothing.
- The hardware records cited in the execution log (Gate 0-2, Phase B/C, S6 checklist) are not in the tree at the base
  commit (§1.2).

## 3. Existing Audio-to-STG (AIMT) pipeline

**Build gate:** `AIARR_ENABLE_AIMT` (default **OFF**; `CMakeLists.txt:547-600`). AIMT is Zone B (offline) and depends
one way on `exporter-korg`. Zone A purity is enforced at configure time (`CMakeLists.txt:665-671`) and at test time
(`tests/aimt/zone_a_purity.cmake`).

### 3.1 Stages (`tools/aimt_audio_to_stg.cpp`)

| # | Stage | Code | ML? | Notes |
|---|---|---|---|---|
| 1 | Bounded WAV read: PCM16/24/32, float32, mono or stereo, ≤ 64 MiB, ≤ 600 s | `src/aimt/dsp/wav_reader.h:1-34`; tool `:55-78` | No | FIFO-safe single descriptor |
| 2 | Quality analysis (RMS, clipping, loop-wrap click, SNR, spectral ratios, 13 MFCC) with hard reject | `dsp/audio_analyzer.h:1-61`; tool `:205-208` | No | Thresholds "SYNTHETIC-derived, NOT calibrated on real audio" (`audio_analyzer.h:2`) |
| 3 | Beat, downbeat and tempo: spectral flux + comb/ACF + DP. 40-240 BPM, preferred 65-175, meter 3 or 4 | `dsp/beat_tracker.h:1-27`; tool `:210-219` | No | Only x/4 meters with 3 or 4 beats are accepted (`:216`) |
| 4a | `--mode pulse`: one bar of kick (key 36) on every beat, downbeat accented, from the beat grid | tool `:89-125, 229-245` | No | An "engineering mapping", not a transcription (`:120`) |
| 4b | `--mode drums`: 3-band percussion decomposition (kick 36 / snare 38 / closed hat 42) snapped to a 16th grid at 384 PPQ | `dsp/percussion_decomposer.h:1-62`; tool `:246-286` | No | Thresholds synthetic-derived (`percussion_decomposer.h:2`) |
| 5 | `aimt_transcription_v1` → ingest: fixed CMajor7 reference, **zero chord events**, whole-bar clamps, notes 0-11 folded off chord-driven tracks | `ingest/style_ingester.h:1-33`; `ingest/transcription_parser.h:1-64` | No | `hardware_verified=false` is fixed (`style_ingester.h:29`) |
| 6 | Groove window: 1/2/4-bar loop selection, wrap statistics, optional octave-ghost filter | `ingest/groove_extractor.h:1-49`; tool `:268-286` | No | The `--bars` choice is drums-only |
| 7 | Sound: fixed factory Drum Kit select CC0=120, CC32=0, PC=100 at tick 0 (MAN5 p.1621 "Pop Kit 1 RR") | tool `:289-293` | No | Not chosen from the audio. PC base is unconfirmed (row 7b) |
| 8 | `exportKorgStyleToNativeStg` → structural `.stg` (no template), `SourceKind::AimtInferred` | `ccr_canonical_stg_bridge.h:150`; tool `:295-300` | No | The holds apply (§4) |
| 9 | Drums mode only: re-validate (`validateNativeStg`) and Root-tree byte round trip before publish | tool `:302-313` | No | |
| 10 | Transactional publish: no clobber without `--overwrite`; the parent folder must exist | tool `:315-327` | No | Prints `hardwareVerified=false`, `l3Status`, `NATIVE_SOUND_WRITE_HOLD=ACTIVE` (`:328-338`) |

Adjacent tools:
- `aimt-analyze` (WAV → quality JSON).
- `aimt-ingest` (`aimt_transcription_v1` JSON → validated Korg SMF; `tools/aimt_ingest.cpp:1-2`). The JSON can come
  from any external transcriber. AIArranger itself runs no ML model.
- `reliability_calibrator` (ridge regression over 6 track features, LOSO evaluation; `ingest/reliability_calibrator.h:1-68`).
  It is pure C++ statistics, not an ML runtime.

### 3.2 Inputs and outputs

- **Input:** one WAV file. Options: `--mode pulse|drums`, `--bars 1|2|4` (drums only), `--min-confidence`.
- **Output:** one native `.stg` holding **one element (Var 1)** and **one track (Drum)**, CV1 only, 384 PPQ, 3/4 or
  4/4, with the fixed factory kit.

### 3.3 Tests

All tests use synthetic WAVs generated in the test itself, with no real audio:

- `tests/aimt/test_aimt_audio_to_stg.cpp`:
  - pulse/drums byte identity;
  - 4/4 at 1, 2 and 4 bars; 3/4 at 2 bars; 8 kHz;
  - short-input clamping;
  - no-clobber;
  - μ-law rejection;
  - adversarial CLI rejections;
  - `inspectStg` / `inspectDrumsStg` structure checks.
- `test_aimt_dsp`, `test_aimt_percussion_decomposer`, `test_aimt_m2` (ingest), `test_aimt_m4` (groove, calibrator),
  `test_aimt_odr_two_tu`, and the zone purity probes (`CMakeLists.txt:593-609`).

### 3.4 Limitations (from the code)

- Drums only. There is no Bass/Acc, no chord or harmony extraction, no section detection, no Intro/Fill/Ending, and no
  multi-CV.
- The DSP thresholds are not calibrated on real audio.
- Meters are limited to 3/4 and 4/4.
- The sound is fixed and not derived from the audio. Drum notes are GM keys 36/38/42 only. Whether the Pa5X kit maps
  them as expected is unverified.
- The output is L1 structural only, never loaded on a Pa5X. It inherits every UNKNOWN in rows 2b, 4b, 5b and 6b. For
  example, it carries no Korg SysEx and no observed values for tempo, loop or sync, which W3-W5 says may matter
  (W3-W5:102-105).
- The build flag is off by default, so AIMT is not part of a default build or CI run.

## 4. Holds and acceptance status

These are recorded as found. The audit did not change them.

| Item | What it is | Where enforced / defined | Current state |
|---|---|---|---|
| **NATIVE_SOUND_WRITE_HOLD** | A non-disableable rule: no native **sound** data is written or referenced. Three parts: (1) any User-bank select (MSB 120/121 with LSB 64-75) in any MIDI leaf is rejected; (2) a forbidden-artifact scan rejects `.PCG/.KMP/.KSF/.PCM`, `PCM/`, `USERDK`, OC31 and KORF magic, including entity- and comment-obfuscated forms; (3) the `strict=false` and `enforce=false` legacy arguments are ignored. | Validator: `src/media/panative/stg_validator.h:8-11`, `stg_validator.cpp:109-116, 166-171, 220-233`. Bridge: `ccr_canonical_stg_bridge.h:24, 67, 130-133`; `ccr_canonical_stg_bridge.cpp:286, 509, 655-673, 741, 808-867`. Writer: `stg_native_writer.h:36-38`; `stg_native_writer.cpp:284, 657`. Audit and diff: `stg_template_audit.cpp:2452, 3286`; `stg_differential_analyzer.cpp:2058-2186`. Sound collector: `src/media/sound/selective_collector.h:15, 62, 1066-1068`; `selective_plan.h:15`. Capability: `src/intelligence/target_capability.h:26-28, 180, 451, 479`. UI: `src/ui/studio/style_converter_controller.h:19-20, 1629, 1951, 2297`. | **ACTIVE** in all paths. Every emitted summary prints `NATIVE_SOUND_WRITE_HOLD=ACTIVE`. Regression tests: `tests/integration/test_nf12a_template_hardening.cpp:721-733, 1187`. |
| **NF-12A** | A mission label: controlled `.stg` template compatibility and differential evidence. **§4 / Stream 3:** a strict, fail-closed template audit with 8 field categories and 10 unsafe-assumption families (tempo/signature, sync, loop/start, CHORD_TABLE, extra CV, harmonic/key range, routing, retained SysEx, embedded resources and hold, unknown extensions). **§5 / Stream 2:** a read-only 9-dimension `.stg` differential analyzer and the `aiarranger-stg-diff` CLI. | `stg_template_audit.h:13-45`; `stg_differential_analyzer.h:14, 40-389, 484`; `CMakeLists.txt:477-482`; `tools/aiarranger_stg_diff.cpp:1, 744`; `stg_native_writer.cpp:336, 431, 657` | Implemented (software). Label "NF-12A DIFFERENTIAL EVIDENCE ONLY". Tests: `test_nf12a_template_hardening`, `test_nf12a_stg_diff`. No owner before/after capture result is recorded in the repo. |
| NF-12A.1 to .4 (sub-items, "pending") | **.1** CHORD_TABLE / multi-CV routing; **.2** SMF-track CV2/CV3/sparse CV6 encoding; **.3** harmonic/key-range parameters (NTT, NTR, Wrap, BassInv, Guitar, KbdSet tags); **.4** retained Korg SysEx F0 42 7F/3F (e.g. tick-24 CC7/CC10/CC11). Meanings are taken from code messages and test titles. The repo has **no definition document**. | `stg_template_audit.cpp:2108, 2126, 2335, 2475`; `style_correction_proposer.h:1632`; `test_nf12a_stg_diff.cpp:2746, 2926-3198` | **Pending**. The writer and audit block each one fail-closed. |
| "NF-12 hardware verification" | A blocker string listed in every `.stg` result. | `stg_native_writer.h:29`; `ccr_canonical_stg_bridge.cpp:108` | Open (`hardwareVerified=false`, `l3Status=NOT_TESTED`) |
| **NF-12B** | — | **Not found.** `grep -rn "NF-12B\|NF12B"` finds no match in the repo (code, docs, CMake, tests) at the base commit. | **UNDEFINED in this repo.** It may exist only outside the repository. |
| **NF-13** | — | **Not found** (same search). | **UNDEFINED in this repo.** |
| **Hardware Acceptance** | No single flag uses that name. Its pieces: the Pa5X hardware checklist (Import SMF, play, round trip); the L3 level ("owner hardware test, recorded"); and the fields `hardwareVerified` / `l3Status`. | `docs/exporters/pa5x-hardware-validation.md:123` ("NOT RUN"); `pa5x-format-evidence.md:3-5, 117`; `PA5X_KST_EXPORT_PLAN.md:11-18`; `canonical_style.h:61-63`; `stg_native_writer.h:22-24`; `ccr_canonical_stg_bridge.h:22-23`; `style_converter_controller.h:1418-1421, 2296, 2311`; `tools/korg_validation/include/korg_validation/harness.h:21`; `src/engine/performance/latency_report.h:20` | **NOT RUN / NOT_TESTED.** The banner reads "L2 OFFLINE PASS — Hardware Validation HOLD / NOT_TESTED". `hardware_validated=false` is a compile-time constant. Strategy status is `DEFERRED_BY_PTH` (`KORG_FIRST_VALIDATION_STRATEGY.md:61`). S6 (Sound import) is not run (`COMPATIBILITY_VALIDATION_MATRIX.md:7, 11-14`). W6 (Pa5X loads a written KST) is not run (W3-W5:102). |
| Gate 4 lock | It is named together with the hold ("NATIVE_SOUND_WRITE_HOLD / Gate 4 LOCKED"). Elsewhere, Gate 4 is the frozen engine contract. | `target_capability.h:28`; `style_converter_controller.h:2297`; `docs/architecture/ENGINE_PRODUCT_CONTRACT.md:1-3` | Locked |

## 5. Test fixtures inventory relevant to Pa5X

| Path | Kind | Synthetic or real | Provenance / rights notes |
|---|---|---|---|
| `fixtures/synthetic/*.sty` (12 files) + `SYNTH_FULL_SFF2.uasf` | Yamaha SFF1/SFF2 styles, Korg export inputs | Synthetic | CC0, generated by `tools/make_synthetic_sty.py`, byte-deterministic (`fixtures/synthetic/README.md`). Never loaded on Genos or Pa5X. |
| `tests/fixtures/phase7/*.sty` (8) + generators | Yamaha-style corpus | Synthetic | CC0 (`generate_p7_corpus.py:2`) |
| `tests/fixtures/p7m1_synthetic_rockballad_incident.sty` | Yamaha style | Synthetic | Generated (`generate_p7m1_incident_fixture.py`) |
| `tests/golden/uasf/gate-3-demo-v1.uasf` | UASF golden | Synthetic | Project-made |
| `fixtures/korg/PA700/`, `fixtures/korg/PA1000/` | Device captures | **Empty** (`.gitkeep`) | "Empty until real hardware" (`fixtures/korg/README.md:3-8`). There is no Pa5X folder. |
| `tools/korg_validation/tests/fixtures/synthetic/*.csv` | Timing-harness streams | Synthetic | Hand-authored |
| `tests/support/kst_observed_names.h` | Structure-name sets (paths, elements, attributes) | **Derived from real owner Pa5X files** | Names only, with no values or bytes (header lines 1-4). Derived from the owner copy `Nov 2026.KST`. Its Styles came partly from the Pa5X's own 2024 SET conversions (W3-W5:6-12, 12-18). **Flag:** if the converted Styles include Korg factory or third-party content, even names could warrant a provenance check (`KST_DATA_PROVENANCE_AND_RIGHTS.md` §2). |
| `tests/support/panative_fixture.h`, `tests/support/korg_fixture.h` | KORF and KRONOS KMP/KSF builders | Synthetic | Built from observed rules and KPG p.1158-1159. No owner bytes. |
| In-test generated `.stg/.ksc/.pdc` (`test_kst_root_tree`, `test_kst_native_writer`, `test_ccr_canonical_stg_bridge`, `test_nf09_nf10_native_export`, `test_nf12a_*`) and WAVs (`tests/aimt/*`) | Pa5X containers and audio | Synthetic | No `.stg/.kst/.pcg/.ksc/.pdc` file is committed (`find` over the tree). |
| Owner-gated, **not in repo**: `AIARR_KST_OWNER_COPY`, `AIARR_KST_OWNER_EXPECT`, `AIARR_SET_ORACLE_SET/KST`, `AIARR_PANATIVE_OWNER_SET`, `AIARR_PA5X_RAM_KMP`, `AIARR_LIBRARY_OWNER_SET/KST` | Real Pa5X KST copy; Pa700 SET plus its Pa5X conversion; one Pa5X `RAM.KMP` backup | **Real (private)** | They are read only and print counts only (`test_kst_root_tree.cpp:198`, `test_kst_native_writer.cpp:341-348`, `test_set_to_kst.cpp:92-93`, `test_pa5x_kmp_reader.cpp:126`). **Flag:** these may contain Korg factory ROM-derived data or third-party content. The research copy **D1** (a distributed KST collection) has **UNKNOWN provenance and rights** and is not cleared for byte-level analysis (`KST_DATA_PROVENANCE_AND_RIGHTS.md:3, 11-14, 28`). |
| Private Genos corpus (`AIARR_GENOS_CORPUS_DIR`; `corpus/yamaha/` holds only a template and README) | Yamaha styles | Real (private) | Issue #27: "no redistribution". Generated `.mid` files are not committed (`pa5x-format-evidence.md:99`; `tests/support/genos_corpus.h:1-5`). |
| `src/exporters/korg/pa5x_sound_matcher.h:168-294` (55 entries), `docs/exporters/sound-maps/pa5x-starter.soundmap` (14) | Korg factory Sound names and CC0/CC32/PC | Transcribed from the Korg manual | **Flag: Korg factory data (names and IDs) from MAN5 pp.1572-1622.** Curated subset. Reproducing the full table needs an owner decision (`pa5x-format-evidence.md:119`). |

## 6. Top unknowns blocking "Audio → playable Pa5X Style" (ranked)

1. **Does a Pa5X load and play any AIArranger-written `.stg` at all?** This is W6, never run. Writer output omits Korg
   SysEx and every varying parameter (tempo, loop, sync, CHORD_TABLE values), so it is unknown whether the device
   accepts it or what defaults it applies (W3-W5:100-105; rows 8c, 5b). Everything else depends on this. It needs an
   owner hardware session, and the holds stay in place until then.
2. **Chord-following semantics: NTT/NTR/Wrap/Key range/Guitar-related parameter values, and `ORIGINAL_CHORD`.** Without
   them a Bass or Acc track cannot be made to follow chords correctly. AIMT today sidesteps this by emitting drums only
   (rows 4a/4b; NF-12A.3).
3. **Multi-CV encoding and CHORD_TABLE semantics** (CV2-CV6, per-chord `@cv` routing, the SMF-track-equals-CV
   hypothesis). These are needed for major/minor/7th-aware accompaniment (rows 2a/2b; NF-12A.1/.2).
4. **Korg SysEx `F0 42 7F/3F` parameter blocks** (track volume, pan, FX, possibly per-track settings). They are present
   in every real Style leaf, and their meaning is unknown (row 6b; NF-12A.4).
5. **Loop and length semantics plus StageDescription values:**
   - `Loop@number`;
   - `Sync`, `Start`, `FillMode`, `NextScenes`;
   - one-shot versus looping elements (Intro, Fill, Ending);
   - tempo storage and precedence.
   These decide whether a 1-, 2- or 4-bar extracted groove loops cleanly and whether Intro, Fill and Ending behave
   (row 5b).
6. **Sound and drum-kit addressing on the device:**
   - the PC base (0 or 1);
   - whether a factory kit such as 120/0/100 is the intended kit;
   - drum-key coverage for kick/snare/hat;
   - Drum and Perc `DrumMap` semantics.
   Currently 0 of 32 mappings are verified (rows 7a, 7b).
7. **Pa5X chord recognition itself.** Pa5X chord detection and transposition were never A/B-captured. The Korg A/B
   harness exists but runs on synthetic data only (`GATE_11_HANDOFF.md:4`). Hardware is `DEFERRED_BY_PTH`.
8. **Audio-side gaps:**
   - DSP thresholds are uncalibrated on real audio;
   - no bass, harmony or chord, section, or Intro/Fill/Ending extraction exists in the repo;
   - only 3/4 and 4/4 meters.
   These limit musical quality even after items 1-7 are resolved (§3.4).
9. **Provenance and legal gates G1/G2/G5** for any further byte-level decoding of owner or collection files (D1
   provenance unknown). These gate how items 2-5 may be researched (`KST_DATA_PROVENANCE_AND_RIGHTS.md`;
   `PA5X_KST_EXPORT_PLAN.md:63`).
10. **Undefined hold identifiers.** NF-12B and NF-13 have no definition in this repo. Any plan that depends on them
    needs their source document first (§4).
