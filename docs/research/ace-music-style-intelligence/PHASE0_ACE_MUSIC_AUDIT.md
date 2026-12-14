# Phase 0 — ACE Music V1 Flash: technical and license audit

Date of audit: **2026-12-14**
Scope: read-only review of the two official sources. No weights downloaded, no code executed, no packages installed, no sign-in.
Status labels used below: **[DOC]** = stated in official docs/model card; **[SRC]** = read in source code at the pinned commit; **[INF]** = auditor's inference, not stated anywhere; **[UNVERIFIED]** = could not be confirmed byte-for-byte in this audit.

---

## 1. Pinned sources

### 1.1 GitHub

| Item | Value |
| --- | --- |
| Repository | `ACE-Music/ACE-Music-V1-Flash` (exists under that exact name) |
| Default branch | `main` (`git ls-remote --symref … HEAD` → `ref: refs/heads/main`) |
| HEAD commit | `f2a5da7254dd8721c67af88935448150e75cb853` |
| HEAD commit date | `2026-12-14T01:09:03+08:00` (= 2026-12-13T17:09:03Z), message "Page: play without an AudioWorklet and say why on insecure pages (#73)" |
| Package version in tree | `acemusic` **0.1.2** (`pyproject.toml`), CHANGELOG top entry 0.1.2 |
| Read method | `git ls-remote` + `git clone --depth 1` into `/home/claude/ext/ace-music-src` (read only) |

Notes:
- The GitHub REST API (`gh api repos/ACE-Music/ACE-Music-V1-Flash…`) was **not available** in this session (HTTP 403, repository access not enabled). Repo metadata (stars, releases, `/license` endpoint, release assets) was therefore not read. The commit SHA comes from `git ls-remote` and the clone, which agree.
- Other branches exist (e.g. `codex/release-v0.1.2`, `fix/*`, `claude/client-auto-update-check-073c17`); only `main` was audited.
- The repo ships agent instructions (`AGENTS.md`, `CLAUDE.md`, `.claude-plugin/`, `skills/acemusic/`). They were treated as data and not followed or installed.

### 1.2 Hugging Face

| Item | Value |
| --- | --- |
| Model id | `ACE-Music/ACE-Music-V1-Flash` (exists under that exact name) |
| Revision SHA (`sha` from HF API, `revision/main`) | `24af681c6be59f85cca8213a898de2e0b854ea04` |
| lastModified | `2026-12-12T09:15:05.000Z` |
| createdAt | `2026-12-11T04:24:00.000Z` |
| gated | `false` |
| license (cardData) | `license: other`, `license_name: ace-music-v1-flash-community-license`, `license_link: LICENSE` |
| base_model | `Qwen/Qwen3.5-2B-Base` |
| Tags (relevant) | `safetensors`, `music`, `music-generation`, `song-generation`, `text-to-music`, `looped-transformer`, `text-to-audio`, ~30 language codes |

**Access caveat [UNVERIFIED]:** direct `curl` to `huggingface.co` is blocked by this session's network policy. HF data was read only through the WebFetch tool, which returns a model-summarised rendering, sometimes from a **cached copy**: the model card copy was retrieved 2026-12-13 12:26 UTC, the API JSON 2026-12-13 07:27 UTC, but **the `LICENSE` file copy was retrieved 2026-12-11 17:36 UTC and `config.json` 2026-12-11 18:13 UTC — both before `lastModified` (2026-12-12 09:15 UTC)**. The license text quoted below may therefore not be the text at revision `24af681c…`. Also, the API reports `LICENSE` = 14,145 bytes while the fetch summariser estimated "~25,000 characters" — one of these is wrong. Quotes below were relayed through the summariser in short fragments; treat them as near-verbatim and re-verify against the pinned revision before any legal reliance.

### 1.3 Model files at revision `24af681c…` (sizes from HF API `?blobs=true`, relayed via WebFetch)

| Path | Size (bytes) | ≈ |
| --- | ---: | --- |
| `LICENSE` | 14,145 | Community License |
| `LICENSE-APACHE-2.0.txt` | 11,358 | Apache-2.0 (Qwen base) |
| `README.md` | 12,464 | model card |
| `config.json` | 1,304 | component manifest |
| `lm/model.safetensors` | 3,896,914,424 | 3.9 GB, BF16 LM |
| `lm/loop/weights.safetensors` | 8,397,032 | loop (input-write) weights |
| `lm/tokenizer.json` | 26,084,173 | LM tokenizer (incl. 32,768 music tokens) |
| `lm-int8/model.safetensors` | 2,610,043,320 | 2.6 GB |
| `lm-int4/model.safetensors` | 1,945,159,008 | 1.9 GB |
| `lm-fp8/model.safetensors` | 2,526,509,664 | 2.5 GB |
| `lm-mxfp8/model.safetensors` | 2,567,120,536 | 2.6 GB |
| `lm-mlx-4bit/model.safetensors` | 1,096,873,622 | 1.1 GB (Apple MLX) |
| `lm-mlx-8bit/model.safetensors` | 2,070,818,346 | 2.1 GB (Apple MLX) |
| `drafter/model.safetensors` | 3,112,621,250 | 3.1 GB DSpark draft model |
| `dit/weights.safetensors` | 5,875,962,576 | 5.9 GB, 2B DiT |
| `dit/tokenizer/{tokenizer.json,vocab.json,merges.txt,tokenizer_config.json}` | 12,807,982 / 6,722,759 / 3,353,259 / 16,709 | DiT text tokenizer |
| `decoder/weights.safetensors` | 724,341,928 | 0.72 GB audio decoder |
| each `lm*/` also: `config.json`, `chat_template.jinja` (7,755), `tokenizer_config.json` (1,167), `preprocessor_config.json` (390), `processor_config.json` (1,192), `loop/config.json` (105), `loop/weights.safetensors` (8,397,032) | | |
| `assets/*` | 7 images/SVGs | |

Total 85 files. Only one `lm*/` folder is needed at runtime (model card). Docs state ~13 GB disk for the four model directories (`docs/INSTALL.md`). LFS sha256 values were reported for the large files; they were not cross-checked here.

---

## 2. What it is

All of the following is **[DOC]** (`README.md`, `docs/HOW_IT_WORKS.md`, model card) unless marked.

- **Type:** text(+lyrics)-to-song generator. "Up to 10 minutes of 48 kHz stereo, sung in 30 languages or instrumental, from a description and optional lyrics." Confirmed in code: `MAX_DURATION_SECONDS = 600` (`acemusic/lm/contract.py:25`).
- **Three-model chain:**
  1. **Looped language model** — "Qwen3.5 2B with its 24 layers used as 32, in the prelude–recurrent block–coda layout"; 8 prelude + 8 shared recurrent layers (run 1/2/3 times, default 2) + 8 coda. Three of four layers gated linear attention, every fourth full attention. It writes, in one text stream: a **plan** (YAML: `bpm, caption, duration, keyscale, language, timesignature`), an optional **ABC score**, then **music tokens** at 25 tokens/s from a vocabulary of 32,768 [SRC: `contract.py:21-22`, `stages.py:27-29`].
  2. **DSpark draft model** (5-layer per model card; 3.1 GB file) for speculative decoding of music tokens.
  3. **2B DiT** (flow matching, 16 evaluations per window) converting music tokens + caption + lyrics → 128-channel latent at 25 fps, plus a **convolutional decoder + inverse STFT** → 48 kHz stereo. Latent format from εar-VAE2; decoder code adapted from EAR_VAE2 (Apache-2.0, `acemusic/backend/pytorch/audio_decoder_model.py:1-4`).
- **Streaming:** first DiT window after 768 frames (30.72 s of tokens); later windows re-render 256 frames and add 512.
- **Music tokenizer:** "the method our music tokenizer is trained with" credited to YuE2 (`docs/ACKNOWLEDGEMENTS.md`). The tokenizer/codec itself is not separately documented. **[INF]** The music tokens are opaque semantic audio codes, not symbolic notes.
- **Modes / capabilities [DOC]:** text-to-song; "Score + audio" (`abc: true`); "Score" only (`music: false`, §3); follow a given ABC score (`score` / `--score`); cover (transcribe a song to ABC with external SheetSage2, then follow it); retake from N seconds or from a given ABC bar prefix; pause/resume; FLAC/MP3/WAV export; ABC/MIDI/MusicXML score export.
- **Quality claims** (WildSongBench SongBench 6.582, Q3O 4.791, AA leaderboard rank for the hosted ACE Music v1) are the vendor's own results and are **not** treated as fact here.
- **Delivery:** Rust service (`acemusic` CLI/HTTP API on `127.0.0.1:23765`, web page, desktop app via Tauri) driving a Python executor with LM and DiT/decoder workers; backends MLX, vLLM+PyTorch, Transformers, nano-vLLM (ROCm), C++ (llama.cpp/ggml; Metal, Vulkan, CUDA, CPU).

---

## 3. Score-only / ABC API

### 3.1 Entry points

| Surface | How | Evidence |
| --- | --- | --- |
| HTTP API | `POST /api/sessions` with `{"caption": …, "abc": true, "music": false}` → plan + ABC only, no audio. Table row: "`music` \| boolean \| `false`: write the score only, no audio" | [DOC] `docs/API.md:203`; [SRC] `acemusic/options.py:78-79` (`"abc": bool(values.get("abc", True))`, `"music": bool(values.get("music", True))`) |
| Web page | Compose mode "**Score** writes only the score" | [DOC] `docs/APP.md:68` |
| CLI `run` | **No score-only flag.** `--abc` = "Write an ABC score before the music"; the client hard-codes `"music": true` | [SRC] `src/crates/acemusic/src/args.rs:218-220`; `src/crates/acemusic/src/client/songs.rs:56-57` |
| CLI `run --score FILE` | "ABC file to follow" (given score replaces the model's own) | `args.rs:219`; `skills/acemusic/references/cli.md:287-288` |
| CLI `score SONG` | "Read, transcribe or export a song's score"; `-o FILE`, `--format abc\|midi\|musicxml` | `args.rs:272-275`; `cli.md:396-405` |
| HTTP `POST /api/sessions/{id}/score` | Returns `{"abc": …, "source": "song"\|"sheetsage2", "seconds": …}`; transcribes with SheetSage2 if the song has no score | `docs/API.md:313-321` |
| HTTP retake | `{"abc_prefix": "X:1\n…", "seed": 43}` keeps given opening bars, rewrites rest | `docs/API.md:307` |
| Events | `abc` (score so far), `abc_final` (finished score), `stage_end` with `stage: "abc"` | `docs/API.md:253-255` |

Python-internal driver (not a public API): `LMStages.run_stages(self, job: dict, cancel: Cancel, emit)` — `acemusic/lm/stages.py:316`. Relevant lines:

- Prompt: `contract.build_chat_prompt(user + f"\n\n# Reference\nnone\nuse_abc: {str(o['abc']).lower()}")` (`stages.py:323`). The `# Reference` slot is always `none` in this release.
- Stage stops: `STOPS = {"plan": ["</think>"], "abc": ["</abc>"], "music": None}` (`stages.py:27`); token limits `{"plan": 1024, "abc": 8192, …}` (`stages.py:414`).
- Score-only exit: after ABC, `if not o["music"]: break` (`stages.py:563-564`); plan-only exit `if not (o["abc"] or o["music"]): break` (`stages.py:514-515`).
- Given score (cover): inserted as `"\n<abc>\n" + score + "\n</abc>"` (`stages.py:516-531`); its `K:`, `M:`, `Q:` are copied into the plan (`options.py:131-147`, `score_metas`). Validation requires "a K: header and at least one complete bar".
- Truncated score recovery: `completed_abc_prefix` keeps only complete bars (`stages.py:106-120`).
- ABC sampling defaults: `"abc": {"temperature": 0.7, "top_k": 30, "top_p": 0.9, "penalty": 1.005, "window": 100}` (`acemusic/options.py:16`).

### 3.2 Input / output format

- Input: caption (required) + lyrics, ≤ 4,096 chars combined; optional `bpm`, `keyscale` (e.g. `"B♭ major"`), `timesignature` (beats per bar), `duration`, `seed`, `sampling` (`options.py:73-100`, `docs/API.md:196-211`).
- Output: ABC text. Trained layout per `docs/COVER.md:28`: "**a vocal and an instrumental voice, with chord names**". Example fixture (`src/tests/test_cover.py:10-20`):

```
M:4/4
L:1/16
Q:1/4=120
V: Vocal clef=treble name="Vocal Melody" snm="Vocal"
V: Ins clef=treble name="Ins Melody" snm="Inst."
K:Bb
% verse
V: Vocal
"Bb"B2c2c2c2c4E2F2-|"Eb"F2d4d6z4|
V: Ins
Z|z12z2d2|
```

### 3.3 ABC → MIDI: who does it

**Not the model.** The model emits ABC text only. MIDI and MusicXML are produced by **external, optional, user-installed converters** invoked by the Rust CLI after generation:

- MIDI: **`abc2midi` (abcMIDI)**, located via `ACEMUSIC_ABC2MIDI`, a binary beside `acemusic`, or `PATH` (`src/crates/acemusic/src/score.rs:53-57`, `98-100`); output validated by `MThd` header (`score.rs:123-124`).
- MusicXML: **`abc2xml`** (`ACEMUSIC_ABC2XML`, `.py` allowed) (`score.rs:55`, `125-126`).
- Module comment: "Score exports stay local to the client. ABC is copied directly; optional format conversion runs once after generation and never loads the models." (`score.rs:1-2`)
- Docs: "The CLI does not download or install converters automatically. No JavaScript runtime, browser or music21 dependency is added." "MIDI contains playback events, while ABC and MusicXML retain written notation." (`skills/acemusic/references/workflows.md:118-120`)
- The web page renders/plays scores with **abcjs** (MIT, vendored `src/web/vendor/abcjs-basic-min.js`); that playback is in-browser, not a MIDI export path.

### 3.4 Musical coverage of the score

| Aspect | Finding | Status |
| --- | --- | --- |
| Polyphony / voices | Two voices: `Vocal` melody and `Ins` (instrumental melody) | [DOC] COVER.md:28, [SRC] test fixture |
| Multitrack (drums/bass/pads/parts) | Not represented in ABC; arrangement lives only in the opaque music tokens/audio | [DOC] "music tokens … fix … voice and arrangement" (HOW_IT_WORKS); [INF] no symbolic accompaniment parts |
| Instruments | No instrument/program assignment in ABC (no `%%MIDI program` seen); instruments come from the caption | [INF] |
| Rhythm | Standard ABC durations; fixture uses `L:1/16` grid, `Q:` tempo, `M:` metre, ties `-`, rests `z`/`Z` | [SRC] fixture |
| Dynamics | No documentation or code mentioning dynamics marks | [INF] absent / unknown |
| Chords | ABC quoted chord symbols (`"Bb"`, `"Eb"`) attached to the Vocal voice | [SRC] fixture; [DOC] "melody and chords in ABC notation" |
| Drums | Not in score | [INF] |
| Length | ABC stage capped at 8,192 tokens | [SRC] stages.py:414 |

---

## 4. Inference requirements [DOC unless noted]

| Platform | Backend | Measured memory / speed (vendor figures) |
| --- | --- | --- |
| Apple silicon | MLX for all three models | 4-bit LM + drafter 7.9 GB; DiT + decoder 17 GB incl. MLX buffer cache (M5 Max). First audio 10.7 ± 1.4 s, 220 s song in 55.4 s (4-bit, with score) |
| NVIDIA Linux | vLLM (LM) + PyTorch (DiT/decoder) | RTX 5090: first audio 4.4 s without score / 7.0 s with; RTX 4090 5.9 / 9.2 s; RTX 3080 Ti 6.9 / 18.6 s |
| NVIDIA 10 GB | `ACEMUSIC_LOW_VRAM=1`, INT8 LM | 4.2 GiB + 4.2 GiB (RTX 3080) |
| GPU 8 GB | `--staged` | 4.2 GiB one worker at a time; RTX 5060 Laptop 8 GB RTF 0.56–0.67 |
| AMD | vLLM ROCm (Linux) / nano-vLLM (Windows) | RX 9070 XT first audio 29.1 s |
| Other GPU via Vulkan, or **CPU** | `--backend cpp` (llama.cpp/ggml), opt-in | "Other devices not measured." Memory figures given only for M5 Max via C++ (LM 4.3–6.6 GB, DiT+decoder 5.2 GB) |
| Any device, LM only | `--lm-backend transformers` (`--lm-device` cuda→mps→cpu) | "slower, portable baseline"; no figures |

- **Score stage cost:** time of the ABC stage on the vendor runs: 1.44 s (H20), 2.71 s (A800), 4.57 s (M5 Max), 14.95 s (RX 9070 XT), 5.68 s (S5000) (`docs/RESULTS.md:162`).
- **CPU feasibility:** prebuilt CPU worker packages exist (`linux-x64-cpu`, `linux-arm64-cpu`, `windows-x64-cpu`; x64 needs AVX2/BMI2/FMA/F16C) (`acemusic/backend/README.md:491-494`), but **no CPU speed figure is published**. [INF] A score-only run (plan + ≤ 8,192 ABC tokens from a 2B LM, no DiT) should be far cheaper than full audio and may be CPU-tolerable; untested.
- **Apple Silicon / MLX:** first-class (`mlx>=0.32.5`, `mlx-lm>=0.32.2`, `mlx-dspark==0.21.3`; dedicated `lm-mlx-4bit`/`-8bit` weights). Intel Macs are outside the lock file (`docs/INSTALL.md`).
- Python ≥ 3.12 (Windows vLLM 3.13, ROCm 3.14); Rust ≥ 1.89 to build the CLI.
- Latency claims in the README ("streams whole songs … faster than they play") are vendor measurements; not reproduced.

---

## 5. Dependencies

Source: `pyproject.toml` at the pinned commit. License column: **from the package's well-known upstream license, not verified against the installed metadata in this audit** unless stated; "UNKNOWN" where not determinable.

### 5.1 Python core

| Dependency | Constraint | License | Flag |
| --- | --- | --- | --- |
| numpy | >=2.3 | BSD-3-Clause | |
| scipy | >=1.18 | BSD-3-Clause | |
| pyyaml | >=6.0 | MIT | |
| soundfile | >=0.13 (lock 0.14.0) | BSD-3-Clause (python-soundfile); wheels bundle **libsndfile (LGPL-2.1)** | LGPL native lib — dynamic-link obligations if redistributed |
| tinytag | >=2.3 | MIT (stated in pyproject comment) | |
| loguru | >=0.7 | MIT (stated in pyproject comment) | |
| transformers | >=5.20 | Apache-2.0 | |
| safetensors | >=0.8 | Apache-2.0 | |
| py3langid | >=0.3,<0.4 | BSD (stated in pyproject comment) | |

### 5.2 Optional extras

| Extra | Dependency | License | Flag |
| --- | --- | --- | --- |
| mlx | mlx | MIT | |
| mlx | mlx-lm | MIT | |
| mlx | mlx-dspark ==0.21.3 | **UNKNOWN** | exact pin; code monkey-patches its internals (`backend/mlx/sampled_round.py`) |
| pytorch | torch >=2.14 | BSD-3-Clause | |
| pytorch | flash-linear-attention >=0.6 | MIT | |
| pytorch | compressed-tensors >=0.17 | Apache-2.0 | |
| encoder-quant | bitsandbytes >=0.50 | MIT | |
| vllm | vllm >=0.34 (Linux) | Apache-2.0 | |
| vllm (Windows) | vllm 0.33.0 from **third-party community wheel** `github.com/aivrar/vllm-windows-build` | Apache-2.0 upstream; build provenance **UNKNOWN** | supply-chain risk |
| vllm (Windows) | torch/torchvision/torchaudio (cu130) | BSD | |
| vllm (Windows) | triton-windows ==3.8.0.post29 | MIT (Triton upstream) | third-party fork |
| vllm (Windows) | tornado >=6.1 | Apache-2.0 | |

Transitive dependencies in `uv.lock` (944 KB) were not individually audited.

### 5.3 Native / bundled / external

| Component | License | Source of statement | Flag |
| --- | --- | --- | --- |
| Rust crates (axum, tokio, clap, serde, ureq, uuid, flate2, tar, sha1/sha2, …) | Mostly MIT/Apache-2.0 | general knowledge | not audited (`Cargo.lock`) |
| llama.cpp / ggml (C++ backend, fetched at build) | MIT | `docs/ACKNOWLEDGEMENTS.md` | |
| acestep.cpp (adapted code) | MIT | `src/cpp/src/acestep.cpp.LICENSE` | |
| EAR_VAE2 decoder code | Apache-2.0 | `acemusic/backend/pytorch/audio_decoder_model.py:1-4` + LICENSE.txt | |
| abcjs (vendored JS) | MIT | `src/web/vendor/abcjs.LICENSE.md` | |
| **SheetSage2** (+ MERT-v2-FullSong) — transcription for covers / `score` on audio | **CC BY-NC 4.0 (non-commercial)** | `docs/ACKNOWLEDGEMENTS.md`; `docs/COVER.md:11` "Its weights are CC BY-NC 4.0 (non-commercial)" | **NON-COMMERCIAL — blocks commercial Audio→Score** |
| **abc2midi (abcMIDI)** — external MIDI converter | **GPL** (believed GPL-2.0-or-later) — not verified here | general knowledge | **COPYLEFT** if bundled; OK as separately installed tool |
| **abc2xml** — external MusicXML converter | believed **LGPL** — not verified here | general knowledge | copyleft (weak) if bundled |
| Qwen3.5-2B-Base (LM base) | Apache-2.0 (HF Exhibit B, `LICENSE-APACHE-2.0.txt`) | model card | |
| MERT-v2-FullSong license | **UNKNOWN** | — | verify |

---

## 6. Licenses

### 6.1 Code

`LICENSE` in the GitHub repo is the unmodified **Apache License 2.0** text (11,358 bytes; same size as HF `LICENSE-APACHE-2.0.txt`). README: "The source code in this repository is licensed under the [Apache License 2.0](LICENSE). The model weights are released under the [ACE Music v1 Flash Community License Agreement] … Third-party components retain their respective licenses". → Code: permissive, commercial use allowed with notice/attribution obligations of Apache-2.0.

### 6.2 Model weights — "ACE Music v1 Flash Community License Agreement"

HF tag: `license: other`, `license_name: ace-music-v1-flash-community-license`. No version number or effective date on the agreement; Exhibit A (AUP) "Last revised: 2026-12-08". (See access caveat in §1.2 — text read from a 2026-12-11 cached copy.)

Key clauses (near-verbatim, relayed in fragments):

- **§2 Grant:** "worldwide, non-exclusive, non-transferable, non-sublicensable, royalty-free, limited license" to use, reproduce, modify, create Model Derivatives, distribute, publicly perform/display, subject to the Agreement and the AUP.
- **§1 Definitions:** "Output" means "any audio, music tokens, scores, lyrics, text, images or other content produced by running the Licensed Works." "Model Derivative" includes "(c) any other machine learning model created by transferring patterns, weights, parameters, intermediate representations or Outputs of the Materials to that model." "Hosted Service" means "making the Licensed Works available to others through an API, a website, an application or any other remote means."
- **§4.1:** "Commercial use is permitted under this Agreement, subject to this Section 4."
- **§4.2 Revenue threshold:** "Annual Revenue" = "the total gross revenue of you and your affiliates (entities that control, are controlled by or are under common control with you, control meaning more than 50% of the voting interests) from all sources over the preceding twelve months." "If you deploy or host the Licensed Works for another business, or give it a copy, that business's revenue counts as yours; delivering only Outputs to a client, or letting end users use your own product without receiving a copy, does not." "When Annual Revenue first exceeds USD 500,000 (or the equivalent in other currencies), you must tell us in writing at support@acemusic.ai within 30 days." "Uses already running may continue for 90 days from that date; after that you need a separate written license from us."
- **§4.3 Music generation services:** "Offering the Licensed Works to others as a service whose main purpose is generating music or audio from prompts, lyrics or audio they supply (an API, SDK, inference or hosting service, or a website or application built mainly for music generation) needs a separate written license from us, whatever your revenue." Exceptions: "(a) music your own product generates as part of a product whose main purpose is something else, such as a game, a video editor or an assistant; (b) a production service in which you run the Licensed Works, direct each generation and deliver only finished Outputs to a client, without self-serve or automated access; and (c) a free, non-monetized research or demonstration service that is not presented as a production service or API."
- **§3 Attribution:** distribution must include the Agreement, marked modifications and a NOTICE ("ACE Music v1 Flash is licensed under the ACE Music v1 Flash Community License Agreement" + copyright line). "Any product or service that uses the Licensed Works and that you make available to anyone other than you and your employees, whether commercial or not, … must show the text "ACE Music" linked to https://acemusic.ai", visible/clickable, also on download/listing page. Model Derivatives' card/README must state "based on ACE Music v1 Flash". "A person who receives the Licensed Works only as part of an integrated end-user product from a licensee does not have to meet this Section 3, but must still follow Section 5 and the Acceptable Use Policy."
- **§5.1:** comply with law incl. export control/sanctions, and the AUP. **§5.2/5.4:** bind downstream users to equivalent terms; Hosted Services must keep reporting/response safeguards.
- **§5.3 No training other models:** "You must not use the Licensed Works or their Outputs to train, distill or otherwise improve any other artificial intelligence model, other than the Model and its Model Derivatives. Training a model solely to detect AI-generated audio, verify watermarks or provenance signals, or prevent spoofing is allowed."
- **§6.2 Outputs:** "We claim no rights in Outputs." User responsible for Outputs and non-infringement; copyrightability left to local law.
- **§6.3 Trademarks:** no use of names/logos beyond customary description and the required attribution.
- **§8 Termination** for breach; delete copies and notify downstream recipients. **§9** "governed by the laws of the United States and the State of California"; CISG excluded. **§11** "Each release of the Materials stays under the version it was released with, but you may choose to use it under a later version that we designate for it."
- **Exhibit A (AUP):** prohibits, among others, illegal/infringing use, imitating a real identifiable singer's voice or likeness without consent, sexualising minors, extremism/harassment, election or public-health deception, unlawful personal-data processing, weapons/military development.
- **Exhibit B:** LM derives from Qwen3.5-2B-Base (Apache-2.0, not under the Agreement).

### 6.3 Training data

No training-data statement found in the model card, the LICENSE, or the repo docs. PROMPTING.md only says "The training captions were written that way" and "the examples and the training captions are mostly English". Provenance and rights of the training audio are **undisclosed**.

### 6.4 Commercial-use verdict: **COMMERCIAL HOLD**

Reasons:
1. License text was read only from a cached copy that predates the pinned revision; byte size mismatch unresolved (§1.2).
2. §4.2 counts **affiliate** revenue. For a product associated with a large group (or any entity/affiliates above USD 500,000 gross revenue), a separate written license would be required within 90 days — practically, commercial use by an established company needs a negotiated license.
3. §4.3: an AIArranger feature whose main purpose is generating music/accompaniment from user prompts could be read as a "music generation" product; whether an arranger keyboard/arranger app falls under exception (a) ("main purpose is something else") is ambiguous.
4. **§5.3 + Model Derivative (c):** using ACE outputs (audio, tokens, **scores**) to build or train AIArranger's own pattern/style models is prohibited. This directly constrains any "use ACE to bootstrap a style dataset" plan.
5. Mandatory visible "ACE Music" attribution link in any distributed or hosted product.
6. Training data undisclosed → output infringement risk sits with the user (§6.2).
7. Cover/transcription path depends on SheetSage2 (CC BY-NC 4.0) → non-commercial.

Code (Apache-2.0) alone: ALLOWED.

---

## 7. Fit for AIArranger's three capabilities

### A — Style pattern generation for arranger accompaniment

- **Documented:** ACE generates finished stereo audio of whole songs; symbolic output is limited to a two-voice ABC (vocal melody + instrumental melody) with chord symbols. Arrangement (drums, bass, comping, fills) exists only in opaque music tokens/audio ("These fix what the song is: its melody, rhythm, voice and arrangement").
- **Not documented:** any per-track/per-instrument symbolic output, loopable N-bar pattern generation, variation/fill/intro/ending structure, drum notation, MIDI channel/program assignment.
- **Inferred:** ACE does **not** natively produce arranger "Style" data (multi-part MIDI patterns per chord/variation). It could at most supply chord progressions + melody lines as ABC, or reference audio. Using its outputs to train AIArranger's pattern model is barred by §5.3. **Fit: Low.**

### B — Audio → Style via separation/transcription

- **Documented:** ACE has no source separation. Audio→score is done by external **SheetSage2** (+MERT-v2), yielding the same vocal + instrumental melody + chord layout; vendor reports round-trip 30/31 vocal bars and all chords on its own songs (`docs/COVER.md:28,39`). SheetSage2 is **CC BY-NC 4.0**.
- **Inferred:** No drums/bass/accompaniment transcription → insufficient for Style extraction; SheetSage2 licence makes it unusable commercially. ACE's music tokenizer could in principle encode arbitrary audio, but no encoder entry point for user audio into tokens is documented (the `# Reference` slot is hard-coded `none`). **Fit: Low; commercial: blocked.**

### C — ABC → MIDI score-only

- **Documented:** Score-only generation exists via HTTP `music: false` and the web "Score" mode (not the CLI). ABC→MIDI is performed by external **abc2midi**, not the model. A user-supplied ABC can be followed (`score`), but that path produces audio.
- **Inferred:** For AIArranger, ACE adds value only as a **text→ABC lead-sheet generator** (melody + chord symbols, with plan tempo/key/metre). The ABC→MIDI step itself needs no ML — abc2midi or an in-house/MIT converter (e.g. abcjs-based or own parser) suffices. Outputs (scores) are "Outputs" under the license, so §3/§4/§5.3 still apply. Bundling abc2midi (GPL) in a closed product is a copyleft concern; calling a separately installed binary is the pattern ACE itself uses. **Fit: Medium for lead-sheet generation; ABC→MIDI does not require ACE.**

---

## 8. Open questions for Phase 2 (experimental verification)

1. Re-fetch `LICENSE` at revision `24af681c6be59f85cca8213a898de2e0b854ea04` (raw, byte-exact; check 14,145 bytes and sha) and diff against the clauses above; confirm Exhibit A date.
2. Legal: does AIArranger (arranger keyboard / accompaniment app) fall under §4.3 exception (a)? Does §4.2 affiliate counting apply to the intended commercial entity? Is a written license obtainable (contact listed: support@acemusic.ai)?
3. Score-only latency and memory: plan + ABC stage only (`music:false`) on (a) Apple silicon MLX 4-bit, (b) CPU via `--backend cpp` / `--lm-backend transformers`, (c) 8 GB NVIDIA. Can the DiT/decoder workers be left unloaded for score-only?
4. ABC quality: bar-level validity rate through abc2midi; chord-symbol vocabulary (extensions, slash chords, inversions); rhythm grid (always `L:1/16`?); presence of repeats, sections (`% verse`), key/metre changes, triplets; any dynamics.
5. Does the `Ins` voice carry real accompaniment information or only instrumental lead lines? Correlation between ABC chords and the rendered audio's harmony.
6. Controllability: can genre/style captions steer chord progression and rhythm in the ABC (style-conditioned lead sheets), and with what seed determinism across backends (docs say seed reproduction depends on backend/precision/concurrency)?
7. abc2midi output: does it auto-generate chord accompaniment (gchord) from chord symbols, and is that usable as a baseline accompaniment? Licence check of abcMIDI and abc2xml; alternative MIT/Apache ABC→MIDI path.
8. MERT-v2-FullSong licence; any commercially licensed alternative to SheetSage2 for B.
9. Training-data provenance: request disclosure from the vendor; assess output-infringement risk.
10. Supply chain: provenance of the Windows vLLM community wheel and `mlx-dspark` licence before any packaging.
11. Confirm via GitHub API (once access is available) release assets/checksums, repo `/license` detection, and that `main@f2a5da72` matches the latest release tag.
