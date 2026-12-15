"""Run Spleeter 4stems on each song of a P2 set (PHASE2_TEST_DESIGN.md, "Spleeter addendum").
Needs a Python 3.11 venv with spleeter 2.4.2 and the pretrained 4stems model from Deezer's v1.4.0 GitHub release.
  MODEL_PATH=/dir/containing/4stems python3 -I spleeter_sep.py SET_DIR OUT_DIR
Writes OUT_DIR/{name}.{drum,bass,chord}.wav (mono, 44.1 kHz). Mapping: drums, bass, other + vocals."""
import json
import os
import sys
import numpy as np
import soundfile as sf
import librosa
from spleeter.separator import Separator

SR = 44100


def mixture(d, name):
    ys = [librosa.load(os.path.join(d, f'{name}.{t}.wav'), sr=SR, mono=True)[0] for t in ('drum', 'bass', 'chord')]
    n = max(len(y) for y in ys)
    mix = sum(np.pad(y, (0, n - len(y))) for y in ys)
    return mix / (np.max(np.abs(mix)) + 1e-9)


def main(d, out):
    os.makedirs(out, exist_ok=True)
    sep = Separator('spleeter:4stems', multiprocess=False)
    for name in json.load(open(os.path.join(d, 'index.json'))):
        mix = mixture(d, name)
        st = sep.separate(np.stack([mix, mix], axis=1).astype(np.float32))
        stems = {'drum': st['drums'], 'bass': st['bass'], 'chord': st['other'] + st['vocals']}
        for k, y in stems.items():
            sf.write(os.path.join(out, f'{name}.{k}.wav'), y.mean(axis=1)[:len(mix)], SR)
        print(name, flush=True)


if __name__ == '__main__':
    main(sys.argv[1], sys.argv[2])
