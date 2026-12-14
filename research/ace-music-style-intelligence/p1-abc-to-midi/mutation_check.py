"""Test the tests: perturb converter output (one pitch, one onset tick, one duration, one chord text) and confirm
the P1 comparison flags every mutant. Usage: python3 -I mutation_check.py CORPUS_DIR"""
import glob, json, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import abc2smf, evaluate

def main(corpus):
    caught = total = 0
    for abc in sorted(glob.glob(f"{corpus}/valid/*.abc")):
        j = json.load(open(abc[:-4] + '.json'))
        song, data = abc2smf.convert(open(abc).read()); open('/tmp/_m.mid', 'wb').write(data)
        got, texts = evaluate.read_notes('/tmp/_m.mid'); truth = evaluate.truth_notes(j)
        tc = sorted((round(t, 6), s) for t, s in j['chords'])
        assert set(got) == set(truth) and len(got) == len(truth)
        k = len(got) // 2
        mutants = [
            got[:k] + [(got[k][0], got[k][1] + 1, got[k][2])] + got[k+1:],
            got[:k] + [(round(got[k][0] + 1/480, 6), got[k][1], got[k][2])] + got[k+1:],
            got[:k] + [(got[k][0], got[k][1], round(got[k][2] + 0.25, 6))] + got[k+1:],
            got[:k] + got[k+1:],
        ]
        for mu in mutants:
            total += 1; c = evaluate.compare(mu, truth)
            caught += (c['matched'] != c['truth'] or c['got'] != c['truth'])
        if texts:
            total += 1; mt = [(texts[0][0], texts[0][1] + 'x')] + texts[1:]
            caught += len(set(mt) & set(tc)) != len(tc)
    print(f"mutants caught {caught}/{total}")
    return caught == total

if __name__ == '__main__':
    sys.exit(0 if main(sys.argv[1]) else 1)
