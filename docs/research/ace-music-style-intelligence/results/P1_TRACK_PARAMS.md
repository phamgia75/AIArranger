# Priority 1 prototype: per-track Style parameters in `.stg` (research, 2026-12-14)

Status: PARTIAL. L1 (structure) VERIFIED with the repo's own validator; L3 (does a Pa5X play it as intended)
UNVERIFIED and needs an Owner decision. Research code only: nothing in `src/`, NF-12A, NATIVE_SOUND_WRITE_HOLD or
Hardware Acceptance changed. Review PENDING.

## What it does

`phase1-native/track_params.{h,cpp}` takes a `.stg` from the repo's structural writer and adds, inside each Style
track's PadClip `ClipDescription.xml` `/CLIP/PARAMS`, the parameters the writer drops today, in the elements where L2
found them in 12 real Pa5X Styles ([L2 results](PHASE1_L2_REAL_FILES.md), R-2):

| Canonical field | Written as | Accepted values (from L2) |
|---|---|---|
| `ntt` | `<NTT value>` | 0-3 |
| `ntr` | `<NTR value>` | 0-1 |
| `limitLow` + `limitHigh` | `<KeyRange enabled="true">`, `<KeyLow value>`, `<KeyHigh value>` | both set, 0 <= low <= high <= 127 |
| `wrap` | `<WrapAroundDegree value>` | 2-11 |
| `retrigger` | `<ReTrigger mode>` | 1-2 |
| CV1 reference root/chord (opt-in) | `<ORIGINAL_CHORD><CV1 root chord/>` | roots C D Eb E F Fs G A B; the 31 Pa5X chord names |

Refused, never dropped: values outside those ranges; any of them on Drum or Perc tracks (real files carry none:
1 168 PadClips, 870 with key range = all non-drum ones); CV2+; `chordFollow`, `bassInv`, `guitarMode` (no verified
place yet; chord following is Style-level per L2 R-3); roots C#, Ab, Bb (spelling not seen in L2).
The research decoder reads all of these back.

## Results (`phase1-native/results_track_params.json`)

| Check | Result |
|---|---|
| 300 random parameter sets on Bolero / Slow Rock / Rumba: written, repo validator OK, decoded | 300 / 300 |
| Every written value comes back identical | 300 / 300 (13 486 values) |
| Every leaf other than the patched PadClip descriptions byte-identical | 300 / 300 |
| Unwritable inputs refused with a reason | 10 / 10 |
| Opt-in ORIGINAL_CHORD (F# Min7) validates | yes |
| Mutation check: decoder stops reading NTT | round trip drops to 0 / 300 (the test catches it) |
| Same test under AddressSanitizer + UBSan | clean |

## Not known / next

- Order of these elements inside PARAMS in a real file, and whether Pa5X needs the other PadClip params it always
  has (Pattern type, Sync, Tension, NoiseOffset, DrumMap on drum tracks). Only a Pa5X load (L3) can tell.
- How Pa5X uses ORIGINAL_CHORD on CV1 versus CV2-4, and when a track has none (143 of 870 non-drum tracks).
- Chord following: Owner decision needed on Style-level bitmask vs per-track before anything is written.
- Moving this into the product writer is a product-core change (S3 would then be lifted field by field): Owner decision.
