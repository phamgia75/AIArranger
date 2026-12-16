"""D-1 research exporter: P3 generator Style -> plain-text spec for pa5x_smf_tool (product korg::write).
Korg "Style as SMF separated by Markers": Bass ch 9, Drum ch 10, Acc1 ch 12 (0-based 8, 9, 11); PPQN 384;
patterns on the C major 7 reference chord; Break left out (marker form unverified). No sound numbers written.
Usage: python3 make_pa5x_smf.py <outdir> [var_bars]   -> <outdir>/<genre>_s<seed>.spec.txt + manifest.json
"""
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'p3-style-pattern'))
import style_gen  # noqa: E402

PPQN = 384
CH = {'bass': 8, 'drum': 9, 'chord': 11}
MARKER = {'Intro1': 'i1cv1', 'Var1': 'v1cv1', 'Var2': 'v2cv1', 'Var3': 'v3cv1', 'Var4': 'v4cv1',
          'Fill1': 'f1cv1', 'Fill2': 'f2cv1', 'Fill3': 'f3cv1', 'Fill4': 'f4cv1', 'End1': 'e1cv1'}
MIX = {'bass': 100, 'drum': 100, 'chord': 90}                  # CC7 at tick 0; CC11 127
STYLES = [('bolero', 1), ('slow_rock', 1), ('rumba', 1)]


def spec(style):
    num, den = style['meter']
    mpt480 = 60000.0 / (style['qbpm'] * style_gen.PPQ)
    out = ['STYLE %d %d' % (PPQN, round(60e6 / style['qbpm']))]
    elems = []
    for idx in sorted(style['elements']):
        el = style['elements'][idx]
        if el['name'] not in MARKER:
            continue
        length = el['bars'] * PPQN * 4 * num // den
        evs, notes = [], []
        for track, ch in CH.items():
            if any(n['track'] == track for n in el['notes']):       # explicit mix start per track (KSV-015)
                evs.append((0, -1, ch, 7, 0xB0 | ch, 7, MIX[track]))
                evs.append((0, -1, ch, 11, 0xB0 | ch, 11, 127))
            ns = []
            for n in el['notes']:
                if n['track'] != track:
                    continue
                t = min(max(round((n['tick'] + n['ms'] / mpt480) * PPQN / style_gen.PPQ), 0), length - 2)
                d = min(max(1, round(n['dur'] * PPQN / style_gen.PPQ)), length - 1 - t)
                ns.append([t, d, n['pitch'], n['vel']])
            ns.sort()
            last = {}
            for k, (t, d, p, v) in enumerate(ns):         # one channel: end an earlier same-pitch note at the next onset
                if p in last and ns[last[p]][0] + ns[last[p]][1] > t:
                    ns[last[p]][1] = max(1, t - ns[last[p]][0])
                last[p] = k
            for t, d, p, v in ns:
                evs.append((t, 1, ch, p, 0x90 | ch, p, v))
                evs.append((t + d, 0, ch, p, 0x80 | ch, p, 0))
                notes.append({'ch': ch, 'pitch': p, 'tick': t, 'dur': d, 'vel': v})
        evs.sort()
        out.append('ELEM %s %d %d %d' % (MARKER[el['name']], num, den, length))
        out += ['EV %d %d %d %d' % (e[0], e[4], e[5], e[6]) for e in evs]
        elems.append({'marker': MARKER[el['name']], 'name': el['name'], 'bars': el['bars'], 'length': length,
                      'notes': notes})
    return '\n'.join(out) + '\n', elems


def main():
    outdir = sys.argv[1]
    var_bars = int(sys.argv[2]) if len(sys.argv) > 2 else 4
    os.makedirs(outdir, exist_ok=True)
    man = []
    for genre, seed in STYLES:
        st = style_gen.generate(genre, seed, var_bars)
        text, elems = spec(st)
        name = '%s_s%d' % (genre, seed)
        with open(os.path.join(outdir, name + '.spec.txt'), 'w') as f:
            f.write(text)
        drum_src = {e['name']: sorted([n['tick'] // style_gen.STEP, n['pitch']] for n in st['elements'][i]['notes'] if n['track'] == 'drum')
                    for i, e in st['elements'].items()}
        man.append({'name': name, 'genre': genre, 'seed': seed, 'qbpm': st['qbpm'], 'meter': list(st['meter']),
                    'var_bars': var_bars, 'elements': elems, 'drum_src': drum_src})
    with open(os.path.join(outdir, 'manifest.json'), 'w') as f:
        json.dump(man, f, indent=1)


if __name__ == '__main__':
    main()
