# P2 candidate survey — separation, transcription, beat, chords (licenses and pins)

Status: **PARTIAL / not legal advice.** Desk survey 2026-12-14 by a research subagent (web reading only; nothing was
installed or downloaded). Checked by the thread author: HEAD SHAs of 12 repos re-confirmed with `git ls-remote` on
2026-12-14 (all matched except librosa, corrected below); license text of beat_this, Demucs and ADTOF re-read at the
pinned commits and matched. Everything else is as reported and still needs independent review and, for any
commercial use, a legal reading. A wrong "commercial OK" is worse than "unclear", so the verdicts are conservative.

Verdicts: **OK** = code and weights clearly permissive. **OK†** = license text permissive but training data includes
copyrighted / NC material or is undisclosed → legal sign-off needed. **HOLD** = unclear. **NC** = non-commercial.
**COPYLEFT** = GPL/AGPL, separate process only.

## Summary per stage
| Stage | Usable now for research benchmarks | Commercial status | Gap |
|---|---|---|---|
| Separation | Spleeter (MIT code + weights), Open-Unmix `umxhq` (MIT weights, MUSDB18-HQ) | Spleeter OK; umxhq OK† | Demucs/HT-Demucs weights UNCLEAR per its author → HOLD; the best-quality public models are all HOLD |
| Transcription, pitched/bass | Basic Pitch (Apache-2.0, weights in repo) | OK† | multi-instrument MT3 HOLD, YourMT3 GPL |
| Transcription, drums | none | **no OK/OK† candidate found** (ADTOF is CC BY-NC-SA) | use and extend the in-house zero-ML drum path (aimt) as Provider #0 |
| Beat / downbeat | beat_this (MIT code and weights, stated), librosa (ISC, DSP) | beat_this OK†; librosa OK | madmom models are CC BY-NC-SA → NC |
| Chords | none neural | **no OK/OK† candidate found** | deterministic chroma + template/HMM on librosa (ISC) as Provider #0; Chordino only as a separate GPL process for comparison |

## Pins (re-confirmed 2026-12-14 with git ls-remote)
| Repo | Commit |
|---|---|
| deezer/spleeter | 6f2c8a2e283914faa544631430f65b793f1b1218 |
| sigsep/open-unmix-pytorch | fb672c9584997c2b05e148eeaa65b4c23ed4693b |
| spotify/basic-pitch | fa5997af0a8210982619003269994a1be25eddf3 |
| CPJKU/beat_this | b95c8ab0c58c2d9fcfd40508ae8dffbc05ac4f5c |
| mjhydri/BeatNet | 81cedd4beeb7235262db80969a0c9ce9a48a0ed4 |
| librosa/librosa | 684ed31e256f7584154687fbb03f40cd1ae7a996 |
| qiuqiangkong/piano_transcription_inference | 566057930a8423aa31b91296e7002c513269446d |
| gudgud96/MR-MT3 | 826ea84a933f93cd707d11e91af711f1d19c8d79 |
| lucidrains/BS-RoFormer | 0f3717ff7b0528b6f866f16cc751985b0d926b08 |
| adefossez/demucs | 829d21890023800713e5dd231c67e43ecc06069b |
| MZehren/ADTOF | b3968fb332f69b65ee07c089fc62f436503755db |
| jayg996/BTC-ISMIR19 | 2682317be668032e6e4b269ded36adaa2ad57df0 |

## Consequences for the plan (author's reading; for review)
1. The commercial-safe path for drums and chords is deterministic/in-house (Provider #0), with ML candidates as
   challengers that must beat it on the P2 test set before any license work is worth paying for.
2. Research benchmarks may run OK and OK† components on synthetic audio in the cloud; nothing from HOLD/NC/COPYLEFT is
   installed. GPL tools (abc2midi, Chordino) only as separate-process oracles.
3. P2 needs synthetic audio rendered from ground-truth MIDI; that needs a soundfont with a clear license (to check
   before use).

---
The full subagent report follows unchanged except for the librosa SHA. Its SHAs and claims not listed above as
re-checked are UNVERIFIED until reviewed.

## A. Subagent report (2026-12-14)

Method: `gh api` was refused for these repos, so license and README text was read from
`raw.githubusercontent.com/<repo>/HEAD/...`, SHAs and archive flags from api.github.com via a web fetcher (some answers
were cached copies, cache date shown). No weights downloaded; HEAD requests confirmed in-repo weights for basic-pitch,
BTC and BeatNet. README text addressed to automated agents was treated as data.

### A.1 Separation
| Repo | Code | Weights | Training data | CPU / Apple | Verdict |
|---|---|---|---|---|---|
| adefossez/demucs (HT-Demucs v4; maintained) | MIT | UNCLEAR: author says weights license "is not clear"; 6-stem likely CC-NC | MusDB-HQ + 800 songs; 6-stem Meta internal | CPU yes | HOLD |
| facebookresearch/demucs (archived) | MIT | as above | as above | — | HOLD |
| sigsep/open-unmix-pytorch | MIT | umxhq MIT (Zenodo 3370489); umxl CC BY-NC-SA 4.0; umx UNVERIFIED | umxhq MUSDB18-HQ; umxl private | not stated | umxhq OK†; umxl NC |
| deezer/spleeter | MIT | MIT (JOSS paper: code and models MIT) | Deezer internal | TF; README notes Apple M1 issues | OK |
| nomadkaraoke/python-audio-separator (UVR) | MIT | UNCLEAR per model | not stated | CPU, MPS, CoreML stated | HOLD (vet each model) |
| lucidrains/BS-RoFormer | MIT | none shipped | — | not stated | OK (code only) |
| ZFTurbo/Music-Source-Separation-Training | MIT | UNCLEAR, no per-checkpoint license | not stated per model | ONNX/TensorRT export | HOLD |
| KimberleyJSN/melbandroformer (HF) | no LICENSE file | HF tag "mit", empty card | not disclosed | — | OK† (vocals only) |

### A.2 Transcription
| Repo | Code | Weights | Training data | CPU / Apple | Verdict |
|---|---|---|---|---|---|
| spotify/basic-pitch | Apache-2.0 | in repo (e.g. `saved_models/icassp_2022/nmp.onnx`), no separate license | GuitarSet, MAESTRO, Slakh, iKala, MedleyDB (paper) | TF/TFLite/ONNX; CoreML default on macOS | OK† |
| magenta/mt3 | Apache-2.0 | UNCLEAR | not named | not stated | HOLD |
| gudgud96/MR-MT3 (inactive) | MIT | HF tag "mit" | Slakh, ComMU, NSynth (README steps) | not stated | OK† |
| Omnizart | MIT | UNCLEAR | not stated | not stated | HOLD |
| magenta Onsets & Frames (archived) | Apache-2.0 | UNCLEAR (GCS zips) | MAESTRO; E-GMD (drums) | not stated | HOLD |
| MZehren/ADTOF (drums) | CC BY-NC-SA 4.0 (repo-wide) | same | rhythm-game charts | not stated | NC |
| mimbres/YourMT3 | GPL-3.0 | HF tag "apache-2.0" | not named | not stated | COPYLEFT |
| bytedance/piano_transcription (archived) | README says Apache 2.0, no LICENSE file → UNCLEAR | Zenodo 4034264 CC BY 4.0 | MAESTRO v2 | CPU | see next |
| qiuqiangkong/piano_transcription_inference | MIT | same Zenodo CC BY 4.0 | MAESTRO | CPU | OK† (piano only) |

### A.3 Beat / downbeat / structure
| Repo | Code | Weights | Training data | CPU / Apple | Verdict |
|---|---|---|---|---|---|
| CPJKU/beat_this | MIT | MIT, explicit; authors warn some training files are copyrighted or limited CC | 16 datasets | CPU yes | OK† |
| CPJKU/madmom | BSD-2 text | CC BY-NC-SA 4.0 for all model/data files | not stated | — | NC (models) |
| mjhydri/BeatNet | CC BY 4.0 (repo) | in repo, CC BY 4.0 | GTZAN, Ballroom, Rock Corpus | CPU yes | OK† (depends on madmom package; do not ship madmom NC models) |
| mir-aidj/all-in-one (inactive) | MIT | HF tag "mit", empty card | Harmonix Set | CPU yes | HOLD (pulls in Demucs) |
| librosa/librosa | ISC | none (DSP) | — | CPU | OK |

### A.4 Chords
| Repo | Code | Weights | Verdict |
|---|---|---|---|
| c4dm/nnls-chroma (Chordino) | GPL-2.0-or-later | none (knowledge-based) | COPYLEFT |
| ohollo/chord-extractor | GPL-2.0, bundles Chordino binary | n/a | COPYLEFT |
| jayg996/BTC-ISMIR19 (inactive) | MIT | `test/btc_model.pt` in repo, no separate license; training audio from streaming services | HOLD |
| madmom chord models | BSD-2 text | CC BY-NC-SA 4.0 | NC |
| MTG/essentia | AGPL-3.0 (commercial license from UPF) | CC BY-NC-SA 4.0 (proprietary on request) | COPYLEFT + NC |
| cjbayron/autochord (inactive) | Apache-2.0 | UNCLEAR; needs GPL NNLS-Chroma | HOLD |

### A.5 Sources (read 2026-12-14)
- LICENSE and README files at `raw.githubusercontent.com/<repo>/HEAD/` for every repo above; bytedance/piano_transcription
  and the Kim Mel-RoFormer GitHub repo have no LICENSE file.
- Spleeter weights MIT: https://joss.theoj.org/papers/10.21105/joss.02154.pdf
- Open-Unmix umxhq MIT: https://zenodo.org/records/3370489
- piano_transcription weights CC BY 4.0: https://zenodo.org/record/4034264
- MR-MT3: https://huggingface.co/gudgud1014/MR-MT3 · YourMT3: https://huggingface.co/mimbres/YourMT3 ·
  all-in-one: https://huggingface.co/taejunkim/allinone · Kim Mel-RoFormer: https://huggingface.co/KimberleyJSN/melbandroformer
- Essentia licensing: https://essentia.upf.edu/licensing_information.html
- Basic Pitch training sets: https://arxiv.org/abs/2203.09893
- UNVERIFIED: the training datasets' own licenses (MAESTRO, MedleyDB, iKala, MUSDB18, Harmonix, GTZAN, ComMU); MT3 data;
  archive status of repos not checked; all claims beyond those re-checked in the header.
