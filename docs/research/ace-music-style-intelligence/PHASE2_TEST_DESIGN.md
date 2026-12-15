# Phase 2 — Isolated prototypes: test design and acceptance thresholds

Status: DRAFT (author: Claude), fixed 2026-12-14 BEFORE any Phase 2 benchmark ran. Changing a threshold after
results are known requires a written reason in EVIDENCE.md and Owner sight.

## Common rules
- Data: synthetic only, or audio rendered from MIDI we generated (known ground truth). No private or commercial audio
  in the cloud. Genres for the first slice: Vietnamese Bolero (~60-90 BPM, 4/4), Slow Rock (12/8 feel), Rumba (4/4).
- Every candidate's license is checked before it is installed. Non-commercial (e.g. CC BY-NC) or unclear
  → may be measured as a reference only, labelled COMMERCIAL HOLD, never chosen.
- Baseline first: each prototype records a trivial or existing baseline (e.g. `src/aimt` zero-ML) before candidates.
- Metrics computed with `mir_eval` conventions where they exist, so numbers are comparable.
- Record memory, wall time and hardware for every run (cloud: 4 vCPU, 15 GB, no GPU).

## P1 — ABC → MIDI
Path under test: deterministic ABC parser/converter (no ACE). ACE score-only only if the Owner approves the
ACE license step.
- Corpus: 30 synthetic ABC tunes generated from known MIDI (melody + chord symbols, 3/4, 4/4, 6/8, 12/8,
  triplets, ties, repeats, key changes), plus 10 malformed ABC files.
- Metrics and thresholds:
  - Note match vs source MIDI (pitch, onset tick, duration): **100%** (deterministic path; any miss is a bug).
  - Chord symbols → chord events: **100%** for the supported vocabulary (maj, min, 7, maj7, m7, dim, aug, sus2/4,
    slash); unsupported symbols must be reported, not dropped silently.
  - Malformed ABC: **100%** produce a located error, 0 crashes.
- Documented limits test (expected FAIL, recorded not fixed): multiple simultaneous voices beyond 2, dynamics,
  articulation, instrument mapping — the matrix of what ABC can and cannot carry.
- License gate: the converter shipped must be MIT/Apache/BSD or in-house; abc2midi (GPL) only as an external
  reference oracle.

## P2 — Audio → clean MIDI
Ground truth: multitrack MIDI rendered to audio with a free, license-clean SoundFont/synth, per-stem and mixed.
- Separation: SI-SDR improvement over the mixture per stem (drums, bass, other). Threshold: **≥ +6 dB** on drums and
  bass. Basis: a stem that is not clearly better than the mix gives no usable input to transcription.
- Drum transcription (kick, snare, hi-hat), onset tolerance 50 ms: **F1 ≥ 0.85** on synthetic.
  Basis: at 90 BPM a 16th note is ~167 ms, so 50 ms keeps events on the right grid slot; synthetic audio is the easy
  case, so a lower number means it will fail on real audio.
- Bass / pitched note transcription, onset 50 ms, pitch exact: **F1 ≥ 0.80** (note), offset not required.
- Beat F-measure (70 ms window): **≥ 0.90**; downbeat **≥ 0.80**.
- Chord recognition, MIREX "majmin" weighted overlap: **≥ 0.75**.
- Failure-mode set (must not crash, must report low confidence): missing instrument, added noise (20 dB SNR),
  tempo drift ±5%, rubato bar, ambiguous chord (no third), polyphonic pad only.
- Every candidate compared against the `src/aimt` zero-ML baseline on the same files.
- **Per-genre floors (fixed 2026-12-14, before the next P2 run).** A mean can hide one genre failing (Rumba 0.61 on
  held-out #1). From now on a P2 result passes only if, on a set not used for tuning:
  chord majmin **mean ≥ 0.75, every genre's mean ≥ 0.75, every song ≥ 0.65**; beat F (no oracle tempo; the genre
  tempo prior of ADR-P2-1 is allowed) **mean ≥ 0.90, every song ≥ 0.80**.
- **Latency calibration.** One constant onset offset (render + analysis latency) may be measured on the dev set only
  and subtracted on every other set. It is reported, never re-fitted on a test set.
- **Downbeat protocol (fixed 2026-12-14, before any downbeat code ran).** Downbeat F (70 ms window) against the
  truth downbeats, measured on the latency-corrected beat grid of the genre-prior tracker. Floors: **mean ≥ 0.80, every
  genre's mean ≥ 0.80, every song ≥ 0.65** (same shape as the chord floors). Meter comes from the genre (4 beats per bar
  for Bolero and Rumba in 4/4, and for Slow Rock in 12/8 counted in dotted quarters); it is not estimated. Candidate
  methods and their weights are chosen on the dev set only, by one rule fixed here: highest worst dev song, then
  highest mean. The choice is frozen and committed together with the definition of held-out #5 (keys, progressions
  and tempo scales not used before); held-out #5 is generated after that commit and judged once. No re-tuning after it.
- **Chord v4 protocol.** v4 is tuned on the dev set only, frozen and committed, then judged once on held-out #3, a
  set generated after the freeze with progressions and tempi not used before. No re-tuning after held-out #3.

- **Chord v6 protocol (fixed 2026-12-14, after chord v5 failed held-out #5, before any v6 code ran).** v6 keeps
  v5's front end and adds two candidate cues: bass-root evidence (bass chroma E1-D#3 at the template's root, weight
  `bass_w` in {0, 0.1, 0.2, 0.4}) and a half-bar lock (chord changes only on beats 1 and 3 of the bar from the frozen
  downbeat detector; options: off, half-bar). A full-bar lock is excluded on purpose: the synthetic truth only changes
  on bar lines, so it would score well here and fail on real songs that change at half bar. Choice pool: the dev set
  plus held-outs #1-#5 (36 songs; all already judged, so they are dev data now). Rule: highest worst song, then
  highest mean, then grid order (lock off before on, smaller `bass_w` first). Frozen and committed with the definition
  of held-out #6 (keys, progressions and tempo scales not used before), generated after that commit, judged once
  with the chord floors above. No re-tuning after held-out #6.
  *Amended 2026-12-14, before held-out #6 was defined:* the first grid (bass_w × lock, 8 configs,
  `results_chord_v6_dev.json`) left the worst pool song at 0.626, so neither cue fixes the failure. Seen on the pool
  (dev data): in the A7 bars the piano's 3rd harmonic of C# lands on G#, so C#-E-G# (C# minor) outscores A7. Added
  candidate: harmonic-aware templates, each chord note also voting for its harmonics 2-5 (octave, 12th, 2nd octave,
  major 17th) with weights s, s², s³, s⁴, s in {0, 0.4, 0.6, 0.8} (0 = v5 templates). Second grid: s × bass_w
  {0, 0.1, 0.2} × lock {off, half-bar}; same pool, same rule; tie order s ascending, then lock, then bass_w.

- **Separation and transcription protocol (fixed 2026-12-14, before any separation or transcription run).**
  Scope of what can run here: Spleeter needs Python ≤ 3.11 with an old TensorFlow (this machine has 3.13), and the
  Open-Unmix `umxhq` weights are on a host this session's network does not allow, so both are recorded as NOT RUN
  (environment), not as failed. Candidates that run: separation in-house (librosa HPSS for drums; bass = harmonic part
  below a cutoff; other = the rest); drums: the repo's `src/aimt` zero-ML percussion decomposer (fixed, not tuned) and an
  in-house librosa band-onset detector; pitched: Basic Pitch (ONNX, OK†) and, for bass, librosa pYIN (in-house).
  - Separation: SI-SDR improvement of each separated stem over the mixture, mean over songs: **≥ +6 dB for drums and
    for bass** (unchanged).
  - Drum classes scored: kick {35, 36}, snare {37, 38, 39, 40}, hat/shaker {42, 44, 46, 54, 69, 70}. Other percussion
    (congas, claves) is not scored; a detected hit within 50 ms of an unscored truth onset and of no scored one is
    ignored rather than counted false. Onset window 50 ms, class must match. Floors on micro F1 over the three classes:
    **mean ≥ 0.85, every genre's mean ≥ 0.85, every song ≥ 0.70**.
  - Pitched notes (bass stem, and chord stem reported): onset 50 ms, pitch exact, offsets ignored. Floors for bass:
    **mean ≥ 0.80, every genre ≥ 0.80, every song ≥ 0.65**; chord-stem note F1 is reported, not gated.
  - The gate is judged on the real pipeline: transcription of the separated stems. Transcription of the true stems is
    reported as a diagnostic (it shows whether separation or transcription is the weak part).
  - One onset latency per method may be measured on dev (median signed offset of matches within 100 ms) and
    subtracted elsewhere, as for beats.
  - Parameters (HPSS margin, bass cutoff, onset thresholds, Basic Pitch thresholds) are chosen on dev only, by highest
    worst dev song, then highest mean; frozen and committed with the definition of held-out #7 (new keys, progressions,
    tempo scales), generated after that commit and judged once.

- **Spleeter addendum (fixed 2026-12-15, before any Spleeter run; Owner chose to set up Python 3.11 for it).**
  Python 3.11 turned out to be installed on this machine already, so no download was needed for it. Candidate:
  Spleeter 2.4.2 (MIT) with the pretrained `4stems` model from Deezer's GitHub release v1.4.0 (MIT; archive SHA-256
  3adb4a50…429dfaa8), TensorFlow 2.12.1 (Apache-2.0), CPU only. Nothing is tuned: the model is used as published.
  - Input: the same mixture as the HPSS benchmark (sum of the three rendered stems, peak-normalised), at 44.1 kHz,
    mono copied to both channels. Mapping: Spleeter `drums` → drum, `bass` → bass, `other` + `vocals` → chord. Stems
    are downmixed and resampled to 22.05 kHz before scoring, so SI-SDR uses the same references as the HPSS run.
  - Gate (unchanged): SI-SDR improvement over the mixture, mean over songs, **≥ +6 dB for drums and for bass**.
  - Transcription on the Spleeter stems uses the settings frozen in `results_septrans_dev.json` (in-house drums,
    Basic Pitch and pYIN for bass, their latencies) with no re-tuning; floors unchanged. Because those settings were
    chosen on HPSS stems, a transcription miss on Spleeter stems is reported as such, not tuned away here.
  - Sets: dev and held-out #7 are reported (Spleeter has no parameter that could have been fitted to them); the
    judgement is on a new **held-out #8** (keys, progressions and tempo scales 0.89 / 1.16 not used before), defined in
    `make_testset.py` in this commit and generated after it. Judged once. The HPSS result on #8 is reported beside it.
  - If Spleeter passes separation, adopting it in the end-to-end pipeline is a separate change with its own run; this
    addendum only measures separation and transcription.

- **End-to-end protocol, audio → Pa5X `.stg` (fixed 2026-12-14, before any end-to-end run).** Pipeline: genre tempo
  prior beats, downbeat, chord v6, separation, drum and bass/chord transcription (the frozen dev choices), then one
  1-bar Var1 loop per song: notes are mapped to ticks on the detected beat grid, the bars whose detected chord is the
  song's most frequent chord are overlaid, a note is kept when it recurs in at least half of them, pitched notes are
  transposed so that chord's root is C, and the Style is written by the repo writer. Checks:
  (a) **every** output passes the repo writer, the repo validator, the research strict preflight and decodes back
  identical (L1); (b) tempo error ≤ 2 %; (c) the loop is compared with the same loop procedure run on the truth notes
  with the true beat grid and true chords (so the score measures audio analysis, not the loop rule): drums by (class,
  grid slot) F1 **≥ 0.80**, bass by (pitch class relative to the root, grid slot) F1 **≥ 0.70**, chord-part F1
  reported only. Floors apply to the mean and to every genre's mean; per song is reported. Judged once on held-out #7
  together with separation and transcription.

## P3 — Style pattern generator
Input: clean MIDI (from P1/P2 ground truth, not from P2 output, so P3 is tested in isolation).
- Loopability: pattern of 1/2/4 bars; last-to-first boundary has no hung note and no gap > 1/16 that is not in the
  source. Threshold: **100%** of generated loops.
- Normalization: patterns rewritten relative to a reference chord (CMaj7 convention, to be confirmed in Phase 1).
  Transpose to all 12 roots × maj/min/7: every note must stay inside the track's declared range and follow the
  declared rule. Threshold: **100%** rule compliance (deterministic).
- Groove preservation: per-onset microtiming deviation vs source after quantize-free extraction: **≤ 5 ms mean,
  ≤ 15 ms max**; velocity correlation **≥ 0.95**.
- Element mapping: produces Var1-4 / Fill / Intro / Ending candidates; each passes Phase 1 L1 validation.
  Detail fixed 2026-12-14 before the run (Phase 1 harness now exists): input = P3 extraction from the humanized
  performance (8 reps, seed 20261214), not the template. Mapping per genre: Var1 = bars 1-4 loop, Var2 = bars 1-2 loop,
  Intro1 = bars 1-2 one-shot, Fill1 = bar 4 one-shot, End1 = bar 1 one-shot; PPQ 480 → 384, microtiming folded into ticks.
  Pass, measured after `.stg` write → validate → decode, against the template ground truth:
  (a) **100%** of elements pass canonical validation, the repo writer, `validateNativeStg` and the research preflight;
  (b) note set (track, pitch, grid slot) equal to ground truth **100%**;
  (c) onset error **≤ 5 ms mean, ≤ 15 ms max**; velocity correlation **≥ 0.95** (same as groove preservation above).
- No claim above L1 is made by P3.

### P3 — AI Style Generator protocol (Priority 3, fixed 2026-12-14 before any generator code)
Generator #0 is a seeded, rule-based genre grammar (not a trained model, no network, no paid service). For a genre and a
seed it writes a whole Style: Intro1 (2 bars, one-shot), Var1-Var4 (2 bars, loop, density rising), Fill1-Fill4 (1 bar),
Break (1 bar), End1 (2 bars). Pitched notes are stored as chord roles (P3 normalization) and written on the reference
chord C major 7. Genre knowledge comes from the three P3 sketches in `genres.py`, which are also the signature
references below. Run: 3 genres x seeds 1-5 = 15 Styles. Pass needs every check, on every Style:
1. **L1**: canonical validation, research strict preflight, repo writer, `validateNativeStg` and decode all pass, and
   the decoded note set per element and track equals what was written. **100%**.
2. **Rules**: every element rendered to 12 roots x maj/min/7 passes `p3.check_rules` with 0 violations, and no note
   ends at or past its element end. **100%**.
3. **Loop wrap**: in every loop element, per track, the wrap inter-onset gap is at most the largest gap inside the
   element plus one grid step. **100%**.
4. **Density**: onsets per bar (all tracks) Var1 <= Var2 <= Var3 <= Var4 and Var4 >= 1.25 x Var1.
5. **Genre signature**: drum histogram (6 classes: kick, snare/rim, hat/shaker, clave/conga/other perc, tom, cymbal;
   48 bins per bar) of each Var has cosine >= 0.75 to its own genre sketch, and its nearest sketch is its own genre:
   **100%** of Var elements.
6. **Fill**: drum notes in the last beat of each Fill >= 1.5 x the mean drum notes per beat of the same Style's Var1.
7. **Ending**: the last onset is on beat 1 of the last bar, its bass note is the root and its chord notes are only
   R/3/5.
8. **Novelty**: for each genre, every pair of the 5 seeds differs in the (track, pitch, slot) set of Var3 or Var4.
9. **Determinism**: the same genre and seed gives byte-identical `.stg`; the 5 seeds of a genre give 5 different files.
10. **Test the test**: each of 8 injected faults (transposed drum, non-chord tone in chord track, hung note,
    Var4 thinned below Var1, Fill last beat emptied, ending on a non-root bass, genre drums swapped, two seeds made
    equal) must make the matching check fail.
Out of scope for this gate: how good the Styles sound. That is **UNVERIFIED** until the Owner listens (MIDI renders
are provided for that); no claim above L1 is made, and nothing is loaded into a Pa5X.

### P4 — ABC from ACE and lead sheet → Style backing protocol (Priority 4, fixed 2026-12-14 before any code)
ACE itself is not run: its weights are on a host this session cannot reach, there is no GPU, and its licence is on
COMMERCIAL HOLD. What can be tested is whether our licence-clean ABC path reads the score layout ACE documents, and
whether a lead sheet can drive a generated Style.
**Part A, ACE-layout ABC.** Corpus: the score fixture quoted in PHASE0_ACE_MUSIC_AUDIT.md §3.2, plus 20 synthetic tunes
in that layout (`V:` header lines with clef/name/snm, body `V:` switches, `L:1/16`, `Q:1/4=N`, a Vocal voice carrying
the chord names and an Ins voice, `Z`/`Zn` rests, ties across bar lines, `%` section comments verse/chorus), meters
4/4, 3/4, 6/8, 12/8, keys with flats, sharps and minor; 6 tunes carry `w:` lyric lines. Pass:
(a) notes (voice, pitch, onset, duration) **100%** vs ground truth; (b) chord symbols **100%**; (c) 0 bad bars;
(d) with `lyrics='ignore'` each `w:` line gives a located warning and no lyric text is kept; the default stays a
located error; (e) the P1 results do not change (803/803 notes, 216/216 chords, 10/10 malformed, 150/150 mutants).
**Part B, lead sheet → Style backing (offline MIDI render for research, not the realtime engine).** Input: the 4/4
and 12/8 tunes of Part A. Style: the P3 generator, seed 1; 4/4 → Bolero and Rumba, 12/8 → Slow Rock; 3/4 and 6/8 are
refused with a message naming the meter. Form: Intro1, Var2 for verse bars and Var3 for chorus bars, Fill1 in the
last bar before each section change, End1 after the last bar. Chord vocabulary: maj, min, 7, maj7, m7, dim, aug,
sus2, sus4, 6, m6, dim7, m7b5 by declared tones; 9 → 7 and add9 → maj (extension dropped, declared); a slash chord's
bass replaces the root in the bass part. Pass, **100%** each: (1) melody notes equal the Part A conversion shifted
by exactly the intro length; (2) every bass and chord-part note follows the declared rule for the chord symbol
sounding at its onset; (3) no bass or chord-part note sounds across a chord change; (4) every tune bar starts on a
backing bar start, and the tempo equals `Q:`; (5) refused meters give the message. Test the test: 5 injected faults
(wrong chord at one bar, a note across a change, melody shifted one tick, slash bass ignored, refused meter accepted)
must each fail the matching check. How it sounds is **UNVERIFIED**; listening renders are provided.

**Part C, after ACE (fixed 2026-12-15, after the local ACE run E-25 and before any Part C code).** ACE wrote valid ABC
but the requested meter, key and tempo in 3/15 runs only (12/8 never; 6/8 and 2/4 instead). Two additions, behind a
switch, so Part B and its frozen results do not change:
- *Header guard.* Compares a score's `M:`, `K:`, `Q:` with the request and decides: **accept** (meter as requested),
  **pair** (6/8 when 12/8 was requested, 2/4 when 4/4 was requested), or **refuse** with a message naming both meters
  (any other meter, e.g. 4/4 for a Slow Rock request, 3/4). Key: reported only (same key signature, e.g. relative
  minor/major, or other); the backing follows the chord symbols, not `K:`. Tempo: the render uses the requested tempo
  when the score's `Q:`, converted to the request's beat, differs by more than 3 %, and reports it.
- *Bar pairing.* One backing bar holds two tune bars (6/8 → a 12/8 Slow Rock bar, 2/4 → a 4/4 Bolero or Rumba bar). An
  odd number of tune bars gets one bar of rest at the end, on the last chord. A section start on the second tune bar
  of a pair is reported and takes effect at the next backing bar.
- Corpus: the 4 Part A tunes in 6/8, plus 12 new synthetic ACE-layout tunes from the Part A generator with a new seed
  (20261215), 6 in 2/4 and 6 in 6/8. Every 6/8 tune with Slow Rock, every 2/4 tune with Bolero and Rumba.
- Pass, **100%** each: Part B checks (1) melody, (2) rules, (3) chord changes; (4') tune bar k starts at
  intro + k × tune bar, which is a backing bar start for even k and its exact middle for odd k, and the tempo equals
  the render tempo; (6) guard decisions on a fixed table of 12 header cases (4 accept, 4 pair, 4 refuse, with key
  and tempo notes) match the table. Part B results stay identical with the switch off.
- Test the test: 4 injected faults must each fail the matching check: odd tune bar placed on a bar start, padding
  dropped on an odd tune, guard accepting 4/4 for a Slow Rock request, render tempo left at the score's `Q:`.
- Not claimed: anything about real ACE scores (they stay on the Owner's Mac). Running Part C on them is a later Mac
  step. How it sounds is UNVERIFIED.

## Gate 2 exit
Each prototype: thresholds met (VERIFIED), partly met (PARTIAL with reasons), or rejected with evidence.
Independent review of numbers and code at the exact commit before Phase 3 starts.
