# Rule-based Style generator (Korg SMF with markers)

`tools/aiarranger_style_gen.py` writes a new Style, not a conversion: for a genre and a seed it builds Intro 1,
Variation 1-4, Fill 1-4 and Ending 1 and writes them as the Korg "Style as SMF separated by Markers" that a Pa5X loads
in Style Edit > Menu > Import/Export > Import SMF (format rules: `pa5x-format-evidence.md` §1).

```
python3 tools/aiarranger_style_gen.py --genre bolero --seed 1 --var-bars 4 --out bolero.mid
python3 tools/aiarranger_style_gen.py --self-test
```

| Item | Value |
|---|---|
| Genres | `bolero` 4/4, `slow_rock` 12/8, `rumba` 4/4 |
| Elements | Intro 1 (2 bars), Variation 1-4 (`--var-bars` 2/4/8/16/32, density rising), Fill 1-4 (1 bar), Ending 1 (2 bars). Break is not written. |
| Tracks | Bass ch 9, Drum ch 10, Acc1 ch 12; CC7/CC11 at tick 0; no Bank/Program (sounds are set on the instrument) |
| Reference chord | C major 7: after import set Key/Chord C Maj7 and Chord Table CV1 (`pa5x-hardware-validation.md` §2) |
| PPQN | 384 |
| Method | Seeded genre grammar, standard library only, deterministic, no model and no network |

Checks: `test_style_gen` (30 Styles, 3 genres x 5 seeds x 4 and 8 bars: layout, meter, lengths, channels, no note past an element end, no same-pitch
overlap, chord-event guard, determinism, 3 broken-file probes) and `test_style_gen_korg_validate` (9 Styles through
`aiarranger-smf-validate`, no FAIL). On the research branch the same Styles were also written by `korg::write` and the
bytes are identical.

Status: offline only. **Hardware NOT_TESTED** (no Pa5X import result yet); how the Styles sound with Pa5X sounds is
not verified. Origin and evidence: branch `research/ace-music-style-intelligence`, `results/P3_STYLE_GEN.md` (E-22) and
`results/PA5X_TEST_STYLE.md` (E-29).
