# P2 separation, transcription and end to end audio → `.stg` (2026-12-14)

Protocols and floors were committed before any run: PHASE2_TEST_DESIGN.md "Separation and transcription protocol"
(40018e2) and "End-to-end protocol" (7f04b40). Choices made on the dev set, frozen with the definition of held-out #7
(4d10341); #7 generated after that commit and judged once. All numbers are author-run on synthetic audio (6 songs
per set, FluidR3_GM, three genres). Code: `p2-audio-to-midi/sep_trans.py`, `e2e_audio_to_stg.py`, `aimt_drum_probe.cpp`.

## Not run here
- **Spleeter**: needs Python ≤ 3.11 and an old TensorFlow; this machine has Python 3.13.
- **Open-Unmix umxhq**: its weights are on a host this session's network does not allow.
- Demucs and other strong separators stay **HOLD** on licence (PHASE2_P2_CANDIDATE_SURVEY.md).

## Results

| Stage (gate on separated stems) | Floor | Dev | Held-out #7 | Verdict |
|---|---|---|---|---|
| Separation, drums (HPSS), SI-SDR gain | ≥ +6 dB | +10.5 dB | +11.0 dB | pass |
| Separation, bass (harmonic < 250 Hz) | ≥ +6 dB | +1.1 dB | +0.7 dB | **FAIL** |
| Drums, in-house band onsets, F1 | mean/genre ≥ 0.85 | 0.70 | 0.69 (Rumba 0.50) | **FAIL** |
| Drums, repo `src/aimt` decomposer, F1 | same | 0.51 | 0.52 (Slow Rock 0.30) | **FAIL** |
| Bass notes, Basic Pitch, F1 | mean/genre ≥ 0.80 | 0.45 | 0.42 | **FAIL** |
| Bass notes, pYIN (in-house), F1 | same | 0.29 | 0.22 | **FAIL** |
| End to end: L1 valid `.stg` | 100 % | 6/6 | 6/6 | pass |
| End to end: tempo error | ≤ 2 % | max 1.8 % | max 1.1 % | pass |
| End to end: Var1 drum loop F1 | mean/genre ≥ 0.80 | 0.58 | 0.54 (Rumba 0.16) | **FAIL** |
| End to end: Var1 bass loop F1 | mean/genre ≥ 0.70 | 0.68 | 0.37 | **FAIL** |

Diagnostics (true stems instead of separated ones, held-out #7): drums in-house 0.75, bass pYIN **0.88**,
chord-part Basic Pitch 0.87. So on bass the transcriber is good enough and **separation is the weak part**; on drums
both are weak, and Rumba fails because the pipeline has only kick / snare / hat classes, so congas and claves become
false kicks and snares.

Same set, re-reported: chord v6 **FAIL** on held-out #7 (mean 0.872; Rumba in E flat 0.62: the I chord read as G minor,
the rootless B♭7 as D minor). Chord v6 has now passed one fresh set (#6) and failed one (#7). Downbeat 0.933 and beat
0.984 pass again.

## A bug found after the judgement
The official held-out #7 end-to-end run had a bug: the beat grid was extended back to 0.0 s before chord recognition,
which shifted the beat segments by one and broke the half-bar lock (Bolero in C minor came out with G major as its
tonic). Fixed in `e2e_audio_to_stg.py` (chords run on the tracker's own grid). The verdict above stays the first run's.
Re-run after the fix, as a diagnostic only (set already seen, `results_e2e_heldout7_diag_fixed.json`): drum loop 0.56,
bass loop 0.73 (Rumba 0.57), all tonics right; still **FAIL** on drums and on Rumba bass. Dev re-run with the fix:
`results_e2e_dev_fixed.json` (drum 0.58, bass 0.68).

## What works today
`e2e_audio_to_stg.py` turns a mixed audio file into a Pa5X Style with a Var1 element (drum, bass, chord tracks) that
the repo writer, validator and strict preflight accept and that decodes back identical. Tempo, meter, bar phase and,
in most keys, the chords are right. The musical content of the drum and bass parts is not yet good enough.

## What it would take
1. Bass separation: a licence-clean learned separator. Spleeter (MIT code and weights) needs a Python 3.10/3.11
   environment; umxhq (OK†) needs its weights host allowed. Either is an Owner decision on environment or network.
2. Drum classes for Latin percussion (conga, bongo, claves, maracas) and a better kick/snare split; there is no
   OK-licensed drum transcriber (survey), so this stays in-house.
3. Chord roots from the bass once bass separation works (rootless dominants and iii/I confusions).
