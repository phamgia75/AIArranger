# Local L2 brief: read real Pa5X Style files on the Owner's Mac (read-only)

Owner approved on 2026-12-14 ("2. Có"): read real Pa5X Style files on his own Mac; the files never leave the Mac.

## What the tool is

`research/ace-music-style-intelligence/phase1-native/l2_inspect.py`, Python 3 standard library only, plus
`writer_skeleton.json` beside it (the tree the repo writer emits, for comparison).

- Opens input files read-only, follows no symlinks, refuses an output folder inside the input folder.
- Writes only `results_l2/L2_SUMMARY.json` and `results_l2/L2_SUMMARY.md` next to the script.
- No network, no install, no Pa5X connection, no write to any Style folder or USB drive.
- Records structure only: node paths, XML element and attribute names with short numeric or token values (name-like
  attributes redacted), MIDI event-type counts, CC numbers, SysEx manufacturer and length, same-pitch overlaps.
  No notes, no names, no raw bytes; each file is a SHA-256 prefix.

## Owner steps (Terminal on the Mac, about 5 minutes)

```
mkdir -p ~/pa5x-l2/styles && cd ~/pa5x-l2
curl -fsSLO https://raw.githubusercontent.com/phamgia75/AIArranger/research/ace-music-style-intelligence/research/ace-music-style-intelligence/phase1-native/l2_inspect.py
curl -fsSLO https://raw.githubusercontent.com/phamgia75/AIArranger/research/ace-music-style-intelligence/research/ace-music-style-intelligence/phase1-native/writer_skeleton.json
```

Copy some Style files (`.STG`, ideally Bolero, Slow Rock and Rumba plus a few others) from a backup into
`~/pa5x-l2/styles` with Finder. Use copies; the Pa5X and its USB drive are not touched.

```
python3 l2_inspect.py styles
open results_l2/L2_SUMMARY.md
```

If the summary looks fine to share, attach `results_l2/L2_SUMMARY.json` in the Duet chat (or commit it under
`research/ace-music-style-intelligence/phase1-native/results_l2/` on this branch). Nothing else is needed.

## What L2 answers

1. Do real Pa5X Styles always have Var1 (check S1 now in the product writer branch)?
2. Do real Styles contain same-pitch note overlaps (check S2)? If yes, S2 must become a warning, not a refusal.
3. Which node paths, XML elements and attributes real files carry that the repo writer does not emit
   (chord following, NTT, key range and the other track parameters the writer cannot yet encode, check S3).
4. SMF division, SysEx and CC use in real files versus the writer.

Status until the summary arrives: L2 UNVERIFIED.
