"""Part C corpus: 12 synthetic ACE-layout tunes from the Part A generator with a new seed, 6 in 2/4 and 6 in 6/8
(PHASE2_TEST_DESIGN.md, P4 Part C).  python3 -I make_pair_corpus.py OUT_DIR"""
import json
import os
import random
import sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'p1-abc-to-midi'))
import make_ace_corpus as mac


def main(out):
    os.makedirs(out, exist_ok=True)
    rng = random.Random(20261215)
    i = 0
    for meter in [(2, 4)] * 6 + [(6, 8)] * 6:
        i += 1
        mac.METERS = [meter]
        abc, truth = mac.gen(i, rng)
        open(os.path.join(out, f'pair_{i:02d}.abc'), 'w').write(abc)
        json.dump(truth, open(os.path.join(out, f'pair_{i:02d}.json'), 'w'), indent=1)
    print('tunes', i)


if __name__ == '__main__':
    main(sys.argv[1])
