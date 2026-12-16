"""D-1 checks K-1..K-5 (rules in docs/research/ace-music-style-intelligence/results/PA5X_TEST_STYLE.md, fixed first).
Usage: python3 check.py <pa5x_smf_tool> <outdir>   (outdir from make_pa5x_smf.py)  -> results_pa5x_smf.json
"""
import json
import os
import subprocess
import sys

import mido

EXPECT = ['i1cv1', 'v1cv1', 'v2cv1', 'v3cv1', 'v4cv1', 'f1cv1', 'f2cv1', 'f3cv1', 'f4cv1', 'e1cv1']
BARS = {'i': 2, 'v': None, 'f': 1, 'e': 2}
CHANNELS = {8, 9, 11}


def k34(path, man):
    bad = []
    mf = mido.MidiFile(path)
    if mf.type != 0 or len(mf.tracks) != 1:
        bad.append('not SMF format 0 with one track')
    num, den = man['meter']
    bar = mf.ticks_per_beat * 4 * num // den
    t, evs = 0, []
    for m in mf.tracks[0]:
        t += m.time
        evs.append((t, m))
    end = t
    marks = [(t, m.text) for t, m in evs if m.type == 'marker']
    if [x for _, x in marks] != EXPECT:
        bad.append('markers %s' % [x for _, x in marks])
    bounds = [t for t, _ in marks] + [end]
    for k, (t0, mk) in enumerate(marks):
        if not any(tt == t0 and m.type == 'time_signature' and (m.numerator, m.denominator) == (num, den) for tt, m in evs):
            bad.append('%s: no time signature at its start' % mk)
        want = (BARS[mk[0]] or man['var_bars']) * bar
        if bounds[k + 1] - t0 != want:
            bad.append('%s: length %d, want %d' % (mk, bounds[k + 1] - t0, want))
    per = {mk: {'ch': set(), 'drum': []} for _, mk in marks}
    open_ = {}
    for t, m in evs:
        if m.type not in ('note_on', 'note_off'):
            continue
        k = max(i for i in range(len(marks)) if marks[i][0] <= t)
        mk, t0, t1 = marks[k][1], marks[k][0], bounds[k + 1]
        if m.channel not in CHANNELS:
            bad.append('%s: channel %d' % (mk, m.channel + 1))
        on = m.type == 'note_on' and m.velocity > 0
        key = (m.channel, m.note)
        if on:
            if open_.get(key):
                bad.append('%s: same-pitch overlap ch%d n%d at %d' % (mk, m.channel + 1, m.note, t - t0))
            open_[key] = (mk, t)
            per[mk]['ch'].add(m.channel)
            if m.channel in (8, 11) and m.note <= 11:
                bad.append('%s: note %d on a chord-driven track' % (mk, m.note))
            if m.channel == 9:
                per[mk]['drum'].append([round((t - t0) / (mf.ticks_per_beat / 4)), m.note])
        else:
            st = open_.pop(key, None)
            if st is None:
                bad.append('%s: note-off without note' % mk)
            elif st[0] != mk or t >= t1:
                bad.append('%s: note crosses the element end' % mk)
    if open_:
        bad.append('notes left sounding: %d' % len(open_))
    for el in man['elements']:
        mk = el['marker']
        if mk[0] == 'v' and per.get(mk, {}).get('ch') != CHANNELS:
            bad.append('%s: tracks %s' % (mk, sorted(per.get(mk, {}).get('ch', []))))
        if sorted(per.get(mk, {}).get('drum', [])) != man['drum_src'][el['name']]:
            bad.append('%s: drum notes differ from the generator' % mk)
    return bad


def mutants(tool, spec_path, tmp):
    lines = open(spec_path).read().splitlines()
    first_elem = next(i for i, l in enumerate(lines) if l.startswith('ELEM'))
    first_ev = next(i for i, l in enumerate(lines) if l.startswith('EV') and int(l.split()[2]) & 0xF0 == 0x90)
    e = lines[first_elem].split()
    ev = lines[first_ev].split()
    muts = {
        'uppercase marker': lines[:first_elem] + [' '.join([e[0], e[1].upper()] + e[2:])] + lines[first_elem + 1:],
        'no time signature': lines[:first_elem] + [' '.join(e[:2] + ['0', '4'] + e[4:])] + lines[first_elem + 1:],
        'note past element end': lines[:first_elem + 1] + ['EV %s 153 60 90' % e[4]] + lines[first_elem + 1:],
        'note 5 on Bass': lines[:first_ev] + ['EV %s 152 5 90' % ev[1], 'EV %s 136 5 0' % ev[1]] + lines[first_ev:],
    }
    out = {}
    for name, ls in muts.items():
        p = os.path.join(tmp, 'mut.spec.txt')
        open(p, 'w').write('\n'.join(ls) + '\n')
        r = subprocess.run([tool, p], capture_output=True, text=True)
        out[name] = {'refused': r.returncode == 2 and bool(json.loads(r.stdout)['validate_errors']),
                     'errors': json.loads(r.stdout)['validate_errors'][:2]}
    return out


def main():
    tool, outdir = sys.argv[1], sys.argv[2]
    man = json.load(open(os.path.join(outdir, 'manifest.json')))
    res = {'rules': 'PA5X_TEST_STYLE.md K-1..K-5', 'files': {}}
    ok_all = True
    for m in man:
        spec = os.path.join(outdir, m['name'] + '.spec.txt')
        mid = os.path.join(outdir, m['name'] + '.mid')
        r = subprocess.run([tool, spec, mid], capture_output=True, text=True)
        t = json.loads(r.stdout)
        k1 = not t['validate_errors'] and t['written']
        k2 = t.get('parse_ok') and not t.get('parse_notes') and not t.get('differences')
        bad = k34(mid, m) if k1 else ['not written']
        size = os.path.getsize(mid) if k1 else 0
        res['files'][m['name']] = {'K1': bool(k1), 'K2': bool(k2), 'K3_K4': not bad, 'problems': bad,
                                   'meter': m['meter'], 'qbpm': m['qbpm'], 'bytes': size,
                                   'elements': [(e['marker'], e['bars'], len(e['notes'])) for e in m['elements']]}
        ok_all &= bool(k1 and k2 and not bad)
    res['K5'] = mutants(tool, os.path.join(outdir, man[0]['name'] + '.spec.txt'), outdir)
    ok_all &= all(v['refused'] for v in res['K5'].values())
    res['PASS'] = ok_all
    json.dump(res, open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'results_pa5x_smf.json'), 'w'), indent=1)
    print(json.dumps({k: (v['K1'], v['K2'], v['K3_K4'], v['problems'][:3]) for k, v in res['files'].items()}))
    print('K5', {k: v['refused'] for k, v in res['K5'].items()}, 'PASS', ok_all)


if __name__ == '__main__':
    main()
