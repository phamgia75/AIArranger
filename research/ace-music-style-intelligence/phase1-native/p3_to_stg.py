"""P3 element mapping → native .stg (L1). Input is the P3 extraction from the humanized performance, not the template.
Each genre becomes one Style (Intro1, Var1, Var2, Fill1, End1) written by the repo writer, checked by the repo validator
and the research preflight, decoded back, and scored against the template ground truth with the thresholds fixed in
PHASE2_TEST_DESIGN.md (P3 element mapping) before this run. Usage: p3_to_stg.py <stg_roundtrip binary> <out dir>"""
import json, os, subprocess, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'p3-style-pattern'))
import genres, p3

ROLE = {'bass': 1, 'drum': 2, 'chord': 4}
TRACK_OF = {v: k for k, v in ROLE.items()}
ELEMENTS = [(0, 'Intro1', 0, 2, 0), (3, 'Var1', 0, 4, 1), (4, 'Var2', 0, 2, 1), (7, 'Fill1', 3, 1, 0), (12, 'End1', 0, 1, 0)]
TH = {'mean_ms': 5.0, 'max_ms': 15.0, 'vel_corr': 0.95}


def sel(track, g):
    return (120, 0, 0) if track == 'drum' else (121, 0, 33) if track == 'bass' else (121, 0, 24 if g['name'] == 'rumba' else 0)


def corr(a, b):
    ma, mb = sum(a) / len(a), sum(b) / len(b)
    cov = sum((x - ma) * (y - mb) for x, y in zip(a, b))
    sa, sb = sum((x - ma) ** 2 for x in a) ** .5, sum((y - mb) ** 2 for y in b) ** .5
    return cov / (sa * sb) if sa and sb else 0.0


def score(want, have):
    common = set(want) & set(have)
    errs = [abs(have[k][0] - want[k][0]) for k in common]
    m = {'notes_truth': len(want), 'notes_decoded': len(have), 'matched': len(common),
         'note_set_equal': set(want) == set(have),
         'mean_ms': round(sum(errs) / len(errs), 3), 'max_ms': round(max(errs), 3),
         'vel_corr': round(corr([have[k][1] for k in common], [want[k][1] for k in common]), 4)}
    m['pass'] = m['note_set_equal'] and m['mean_ms'] <= TH['mean_ms'] and m['max_ms'] <= TH['max_ms'] and m['vel_corr'] >= TH['vel_corr']
    return m


def main(tool, outdir):
    os.makedirs(outdir, exist_ok=True)
    report, allpass = {}, True
    for f in genres.GENRES:
        g = f()
        num, den = map(int, g['meter'].split('/'))
        bar384 = num * (1536 // den)
        mpt480 = p3.ms_per_tick(g['qbpm'])          # ms per 480-PPQ tick
        mpt384 = mpt480 * 480 / 384
        grid384 = g['grid'] * 384 / 480
        perf = genres.perform(g)
        lines = ['STYLE %s %d %d %d' % (g['name'], g['qbpm'], num, den)]
        truth, clipped = {}, 0
        for idx, name, start, nb, loop in ELEMENTS:
            ex = p3.extract_loop(perf, 4, g['bar'], g['grid'], start, nb)
            length = nb * bar384
            lines.append('ELEM %d %d %d %d %d' % (idx, nb, num, den, loop))
            for track in ('bass', 'drum', 'chord'):
                lines.append('TRACK %d %d %d %d' % ((ROLE[track],) + sel(track, g)))
                evs = []
                for n in ex['notes']:
                    if n['track'] != track:
                        continue
                    t = min(max(round((n['tick'] + n['ms'] / mpt480) * 384 / 480), 0), length - 1)
                    d = min(max(1, round(n['dur'] * 384 / 480)), length - t)
                    evs.append([t, d, n['pitch'], n['vel']])
                evs.sort()
                last = {}
                for k, (t, d, p, v) in enumerate(evs):      # one channel: end an earlier same-pitch note at the next onset
                    if p in last and evs[last[p]][0] + evs[last[p]][1] > t:
                        evs[last[p]][1] = t - evs[last[p]][0]; clipped += 1
                    last[p] = k
                lines += ['NOTE %d %d %d %d' % tuple(e) for e in evs]
            # ground truth: template notes inside these bars, onset in ms from the element start
            for tn in g['template']:
                pos = tn['tick'] - start * g['bar']
                if 0 <= pos < nb * g['bar']:
                    truth.setdefault(idx, {})[(ROLE[tn['track']], tn['pitch'], round(pos / g['grid']))] = (pos * mpt480 + tn['ms'], tn['vel'])
        fx = os.path.join(outdir, g['name'] + '_p3.txt')
        open(fx, 'w').write('\n'.join(lines) + '\n')
        dec = os.path.join(outdir, g['name'] + '_p3_decoded.txt')
        res = subprocess.run([tool, fx, os.path.join(outdir, g['name'] + '_p3.stg'), dec], capture_output=True, text=True)
        verdict = json.loads(res.stdout.strip().splitlines()[-1])
        gr = {'pipeline': verdict, 'same_pitch_clips': clipped, 'elements': {}}
        if not verdict['ok']:
            allpass = False; report[g['name']] = gr; continue
        cur, role = None, None
        got = {}
        for ln in open(dec):
            w = ln.split()
            if w[0] == 'ELEM': cur = int(w[1]); got[cur] = {}
            elif w[0] == 'TRACK': role = int(w[1])
            elif w[0] == 'NOTE':
                t, d, p, v = map(int, w[1:])
                key = (role, p, round(t / grid384))   # microtiming ≪ half a grid step, so the nearest slot is the source slot
                got[cur][key] = (t * mpt384, v)
        for idx, name, start, nb, loop in ELEMENTS:
            want, have = truth[idx], got.get(idx, {})
            m = score(want, have)
            allpass &= m['pass']
            gr['elements'][name] = m
        # test the test: each injected fault in the decoded Var1 must fail the check
        w, h = truth[3], dict(got[3])
        k0 = sorted(h)[len(h) // 2]
        mutants = {
            'drop one note': {k: v for k, v in h.items() if k != k0},
            'extra note': {**h, (4, 127, 0): (0.0, 80)},
            'one onset +20 ms': {**h, k0: (h[k0][0] + 20.0, h[k0][1])},
            'pitch +1': {**{k: v for k, v in h.items() if k != k0}, (k0[0], k0[1] + 1, k0[2]): h[k0]},
            'flat velocities': {k: (v[0], 64) for k, v in h.items()},
            'all onsets +6 ms': {k: (v[0] + 6.0, v[1]) for k, v in h.items()},
        }
        gr['mutants_caught'] = {mn: not score(w, mh)['pass'] for mn, mh in mutants.items()}
        allpass &= all(gr['mutants_caught'].values())
        report[g['name']] = gr
    report['thresholds'] = TH
    report['all_pass'] = allpass
    json.dump(report, open(os.path.join(HERE, 'results_p3_mapping.json'), 'w'), indent=1)
    print(json.dumps(report, indent=1))
    return 0 if allpass else 1


if __name__ == '__main__':
    sys.exit(main(sys.argv[1], sys.argv[2]))
