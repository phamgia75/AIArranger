# P2 — Spleeter separation (2026-12-15): FAIL on bass

Protocol: PHASE2_TEST_DESIGN.md → "Spleeter addendum", fixed in 2053bd9 before any run. Owner chose to set up
Python 3.11 for this (2026-12-15); 3.11 was already on the machine. Spleeter 2.4.2 (MIT), pretrained `4stems`
(Deezer GitHub release v1.4.0, MIT, archive SHA-256 3adb4a50…429dfaa8), TensorFlow 2.12.1, CPU. Nothing tuned.
Stems: `p2-audio-to-midi/spleeter_sep.py`; scoring: `sep_trans.py ext` with the transcription settings frozen in
`results_septrans_dev.json`. Results: `results_spleeter_{dev,heldout7,heldout8}.json`; HPSS on #8 beside it:
`results_septrans_heldout8_hpss.json`.

SI-SDR improvement over the mixture, mean over 6 songs (floor ≥ +6 dB for drums and for bass):

| Set | Spleeter drums | Spleeter bass | HPSS drums | HPSS bass |
|---|---|---|---|---|
| dev | 12.6 | −0.4 | (dev-tuned) | |
| held-out #7 | 11.9 | 0.0 | 11.0 | 0.7 |
| **held-out #8 (judged)** | **11.8** | **−14.8** | 11.0 | 0.4 |

- Drums pass on every set with either method. Bass fails with both; Spleeter is worse than HPSS on average.
- Per song on #8, Spleeter bass: Rumba +10.2 / +10.3 dB (acoustic bass, GM 32), Slow Rock −5.6 / −5.1, Bolero
  −69 / −29 dB (fingered bass, GM 33): Spleeter returns almost nothing for the bass in those songs. A real-recording
  model trained on real basses does not transfer to these GM-soundfont renders; whether it does better on real audio
  is UNVERIFIED (no licence-clean real multitrack set here).
- Transcription on Spleeter stems (frozen settings, #8): drums in-house F1 0.76 (floor 0.85), bass pYIN 0.34,
  Basic Pitch 0.42 (floor 0.80). On the true stems pYIN bass is 0.87, so separation remains the weak part.
- Verdict: Spleeter not adopted. The end-to-end pipeline keeps HPSS. Author-run; review PENDING.
