# LOCAL_A2S_BRIEF — Audio-to-Style v3.1 on the Owner's real recordings (Mac)

For: a Claude Code session on the Owner's Mac, or the Owner in Terminal. Written 2026-12-16 by the cloud session.
Runs only when the Owner says so (D-4 Mac step; see STATE.md and results/AUDIO_TO_STYLE_V2.md, E-31, E-32).

## Rules
- Recordings never leave the Mac: no upload, no commit, no cloud copy. Outputs (`.stg`, `.mid`, sheets) stay on the Mac.
- Work on branch `research/ace-music-style-intelligence` only. Nothing in `src/` changes. No paid service.
- Loading a Style into the Pa5X is the Owner's own act, with copies on USB, into an empty User slot.
- Known limits (say them when reporting): bass and chord roles can be wrong in some keys (E-32: Rumba in G# minor);
  sounds are GM-bank picks not verified on a Pa5X; whether the Pa5X opens these `.stg` files is still the D-1 test.

## 1. Setup (once, about 15 minutes)
```
git clone https://github.com/phamgia75/AIArranger.git ~/aiarranger-a2s   # or fetch the branch in an existing clone
cd ~/aiarranger-a2s && git checkout research/ace-music-style-intelligence
cmake -G Ninja -B build -DCMAKE_BUILD_TYPE=Release && ninja -C build
python3.11 -m venv ~/a2s-venv && ~/a2s-venv/bin/pip install numpy librosa soundfile mir_eval mido basic-pitch scikit-learn
```
Build the two small tools (macOS `ld` has no `--start-group`, so list the archives twice instead):
```
R=research/ace-music-style-intelligence; A=$(find build -name '*.a' | tr '\n' ' ')
clang++ -std=c++20 -O2 -I src -I $R/phase1-native $R/phase1-native/{stg_roundtrip,stg_decode,track_params,strict_preflight}.cpp $A $A -o ~/a2s-stg_roundtrip
clang++ -std=c++20 -O2 -I src $R/pa5x-smf/pa5x_smf_tool.cpp src/exporters/korg/korg_style_smf.cpp -o ~/a2s-pa5x_smf_tool
```
If either build fails twice for the same reason, stop and report the exact error.

## 2. Run (per recording, about 1 minute each)
Put copies of the recordings (WAV, or anything librosa reads) in `~/a2s-in/`, named simply (e.g. `bolero1.wav`).
GENRE is `bolero`, `slow_rock` or `rumba` (sets the beat prior and the meter: Slow Rock 12/8).
```
cd ~/aiarranger-a2s/research/ace-music-style-intelligence/p2-audio-to-midi
~/a2s-venv/bin/python -I a2s_v2.py --audio ~/a2s-in/bolero1.wav bolero ~/a2s-out ~/a2s-stg_roundtrip ~/a2s-pa5x_smf_tool
```
Each run writes `~/a2s-out/AIA_<name>.stg` (native, product writer, L1-checked), `AIA_<name>.mid` (Korg SMF with
markers, fallback) and `AIA_<name>.sheet.json` (tempo, loop, suggested chord-part family, checks).

## 3. What the Owner does
Copy the `.stg` files to a USB stick, load each into an empty User Style slot, play C, Am and G7, and compare with the
recording: groove, bass line, chord rhythm, and whether the sound family fits. Only the Owner can judge "sounds like
the original".

## 4. What comes back to the cloud (only if the Owner agrees)
The `.sheet.json` files and the Owner's notes per Style (what sounded right or wrong). No audio, no `.stg`, no `.mid`.
