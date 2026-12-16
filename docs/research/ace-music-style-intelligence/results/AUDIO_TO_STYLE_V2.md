# Audio-to-Style v2 (D-4): dev and held-out #9

Rules and floors: [AUDIO_TO_STYLE_V2_PLAN.md](../AUDIO_TO_STYLE_V2_PLAN.md), fixed before any build (71f90e1).
Code: `research/ace-music-style-intelligence/p2-audio-to-midi/a2s_v2.py`, frozen on dev in b960860 together with the
held-out #9 definition (`make_testset.py`, SET=heldout9). Held-out #9 was generated after that commit and judged once.

## Verdict on held-out #9: FAIL (2 of 8 floors)
| Set | Loop ≥ 5/6 | Drum F1 mean / worst (≥ 0.80 / 0.65) | Bass rhythm (≥ 0.70) | Bass role (≥ 0.70) | Chord rhythm (≥ 0.60) | C maj7 | Family (≥ 4/6) | Writer |
|---|---|---|---|---|---|---|---|---|
| dev (tuned) | 6/6 | 0.816 / 0.754 | 0.903 | 0.986 | 0.879 | 100 % | 6/6 | 6/6 .stg, SMF K-1..K-5 PASS |
| held-out #9 (judged once) | 6/6 | 0.794 / 0.763 | 0.736 | 0.986 | 0.898 | 100 % | 2/6 | 6/6 .stg, SMF K-1..K-5 PASS |

Pass on held-out #9: loop choice, bass rhythm, bass role, chord rhythm, C maj7 normalisation, writer (6/6 native `.stg`
through the product writer with L1 checks, and 6/6 SMF K-1..K-4 plus K-5 mutants refused).
Fail: drum pattern mean 0.794 < 0.80 (worst 0.763 passes), instrument family 2/6 < 4/6.

| Song | Loop | Drum F1 | Bass rhythm | Bass role | Chord rhythm | Family (feature) |
|---|---|---|---|---|---|---|
| bolero_66 | yes | 0.764 | 0.667 | 1.000 | 1.000 | piano (22.0) vs guitar |
| bolero_86 | yes | 0.807 | 0.667 | 1.000 | 0.985 | piano (26.5) vs guitar |
| slow_rock_90 | yes | 0.826 | 1.000 | 0.917 | 0.737 | piano (22.0) vs piano |
| slow_rock_118 | yes | 0.833 | 0.960 | 1.000 | 0.667 | piano (18.0) vs piano |
| rumba_95 | yes | 0.763 | 0.562 | 1.000 | 1.000 | guitar (38.0) vs piano |
| rumba_124 | yes | 0.772 | 0.560 | 1.000 | 1.000 | guitar (43.0) vs piano |

## What was built
- Front end frozen and reused (beat, downbeat, tempo, chords v6, separation, Basic Pitch); no change.
- Drums: onsets from summed band flux; a class is kept where its band reaches 0.4 of its reference and 0.8 of the
  strongest band at that onset (dev: every extra drum hit was another class firing on the same hit).
- Loop: the 4-bar window whose bars best match the bars of the same phase; keys kept by strict majority of the repeats,
  or by half of them when the same key is in half of all bars (dev: the song's first onset is often lost).
- Bass and chord part: rhythm from transcribed onsets on the meter grid, pitch read as a role against each bar's chord,
  written on C maj7 (bass C2 E2 G2 B2, chords C4 E4 G4 B4); approach tones written as the root (0 needed here).
- Full Style per song: Intro1 2 bars (first bars), Var1 the loop, Var2-4 the next most repeated windows by density,
  Fill k the last bar of Var k, End1 the last 2 played bars; sounds are the GM-bank picks already used in D-1.
- Instrument family: median decay length of the separated chord-part stem; threshold and direction fitted on dev.

## Why the two floors failed (diagnostic, after judging; changes nothing above)
- Family: the decay feature reversed between dev and held-out (Rumba piano 38-43 frames, Bolero guitar 22-27). It
  tracks tempo and voicing more than the instrument, so it is not a usable classifier. One soundfont and two classes
  also make this evidence weak, as the plan said.
- Drums: Bolero 66 and both Rumbas sit at 0.76-0.77, the same pattern as dev before the class gate: the shaker and the
  hand drums still leak into a second class on some hits.

## Next (v3, needs a new held-out #10)
- Instrument family from a small timbre classifier trained on rendered notes of several GM programs across keys and
  tempi (not on the test songs), or drop the floor to a suggestion only if the Owner agrees.
- Drums: per-class gates fitted on a larger dev pool (more tempi and keys) instead of one global gate.
No real audio was used; the Mac step on real recordings waits until the synthetic floors pass.

# v3 (plan addendum a214dc5): held-out #10

Frozen on the 60-song dev pool in 54444fe (per-class drum gate: kick thr 0.6, snare and hat 0.4, rel 0.8 for all;
timbre classifier trained only on rendered GM phrases, logistic regression on separated-stem features). Pool:
drum mean 0.806 → 0.817 (worst 0.698 → 0.726); family 60/60 (`results_a2s_v3_pool.json`). Held-out #10 generated after
that commit and judged once.

## Verdict on held-out #10: PASS (8 of 8 floors)
| Set | Loop | Drum F1 mean / worst | Bass rhythm | Bass role | Chord rhythm | C maj7 | Family | Writer |
|---|---|---|---|---|---|---|---|---|
| dev (6 songs) | 6/6 | 0.818 / 0.761 | 0.903 | 0.986 | 0.879 | 100 % | 6/6 | 6/6 .stg, SMF K-1..K-5 PASS |
| held-out #10 (judged once) | 6/6 | 0.819 / 0.759 | 0.836 | 1.000 | 0.906 | 100 % | 6/6 | 6/6 .stg, SMF K-1..K-5 PASS |

| Song | Loop | Drum F1 | Bass rhythm | Bass role | Chord rhythm | Family |
|---|---|---|---|---|---|---|
| bolero_62 | yes | 0.759 | 0.706 | 1.000 | 0.955 | guitar vs guitar |
| bolero_82 | yes | 0.793 | 0.800 | 1.000 | 1.000 | guitar vs guitar |
| slow_rock_85 | yes | 0.890 | 0.923 | 1.000 | 0.815 | piano vs piano |
| slow_rock_113 | yes | 0.890 | 1.000 | 1.000 | 0.667 | piano vs piano |
| rumba_89 | yes | 0.769 | 0.857 | 1.000 | 1.000 | piano vs piano |
| rumba_119 | yes | 0.814 | 0.727 | 1.000 | 1.000 | piano vs piano |

## Found after judging (does not change the verdict above)
Running the real-audio command (`a2s_v2.py --audio`) on a held-out #10 mix saved as 16-bit WAV gave "organ" for a
piano part that the judged run (float mix) called "piano". Cause: two features (spectral flatness, spread ~2e-4 in
training, and the top spectral-contrast band, near-silent in rendered audio) follow the noise floor, so rounding the
input flipped the class. The family result on #10 therefore does not hold for real files. Fix (v3.1, timbre only):
those two features removed, a fixed -70 dB noise floor added before analysis, a second training render (seed 11),
C 0.2. Dev pool 60/60, and 0/120 changes when dev stems are re-rounded to 16-bit at random levels. v3.1 is judged on a
new held-out #11.

# v3.1 (timbre fix, ab22146): held-out #11

## Verdict on held-out #11: FAIL (6 of 8 floors)
Loop 6/6, drum 0.819 / worst 0.776 (pass), bass rhythm 0.577 (FAIL, floor 0.70),
bass role 0.611 (FAIL, floor 0.70), chord rhythm 0.864, C maj7 100 %, writer 6/6 `.stg` + SMF
K-1..K-5 PASS. Instrument family 6/6 in the standard run and 6/6 through `--audio` on 16-bit WAV (pass).

| Song | Loop | Drum F1 | Bass rhythm | Bass role | Chord rhythm | Family (standard / 16-bit) |
|---|---|---|---|---|---|---|
| bolero_60 | yes | 0.803 | 0.727 | 1.000 | 0.985 | guitar / guitar vs guitar |
| bolero_89 | yes | 0.776 | 0.800 | 0.917 | 1.000 | guitar / guitar vs guitar |
| slow_rock_83 | yes | 0.886 | 0.857 | 0.917 | 0.720 | piano / piano vs piano |
| slow_rock_122 | yes | 0.868 | 1.000 | 0.833 | 0.545 | piano / piano vs piano |
| rumba_87 | yes | 0.794 | 0.000 | 0.000 | 1.000 | piano / piano vs piano |
| rumba_128 | yes | 0.786 | 0.080 | 0.000 | 0.933 | piano / piano vs piano |

## Why bass failed (diagnostic, after judging)
Both Rumbas are in G# minor with the lowest bass yet (G#1, about 52 Hz). The frozen chord stage (v6) read the tonic as
E major (a third below), so roles are wrong, and the bass transcription put most onsets on chord-register notes and on
other slots (est. slots 4, 7, 8 per bar; truth 0, 6, 12). Bolero and Slow Rock pass. The same chord stage already failed
on Rumba in held-out #7 (E-21). The bass part therefore depends on the key: fine in #10, broken in this key.

## Where this leaves Audio-to-Style
Across two fresh held-out sets after the v3 changes: drums, loop choice, chord-part rhythm, C maj7 normalisation,
writer and (after v3.1) instrument family pass in both; bass passes in #10 and fails in #11 on one genre and key.
Further gains need a different bass and chord front end (both are frozen stages from Priority 2), not more tuning here.
