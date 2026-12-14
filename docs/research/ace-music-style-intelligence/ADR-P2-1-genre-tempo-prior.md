# ADR-P2-1 — Genre tempo prior for beat tracking (research, 2026-12-14)

Status: ACCEPTED for research (author decision inside the delegated scope; architecture review pending).

## Context
Beat tracking without a tempo hint failed on tempo-octave errors (held-out #1 worst F 0.405, E-9). The P2 runs that
reached F 0.981 used the true tempo as a hint, which a product cannot have.

## Decision
Use the genre the user is converting into (known in AIArranger: the user picks the target Style family) as a
tempo **range** prior, not a value. Ranges are set from genre convention before any run and are deliberately wide:

| Genre | Beat unit | Range (BPM) |
|---|---|---|
| Bolero Việt Nam | quarter | 55 - 95 |
| Slow Rock (12/8) | dotted quarter | 45 - 85 |
| Rumba | quarter | 85 - 135 |

Implementation: `librosa.feature.tempo` with a uniform prior over the range, then `librosa.beat.beat_track(bpm=…)`.
For 12/8 the tracker works on dotted quarters.

## Consequences
- Removes the oracle tempo from the pipeline; the beat result becomes a fair number.
- A song outside its genre's range is tracked wrongly; the range must be shown to the user and overridable.
- Adds a dependency on knowing the genre; Audio-to-Style without a target genre needs another approach (open).
