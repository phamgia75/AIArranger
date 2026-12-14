"""Builds Phase 1 golden CanonicalStyle fixtures from the P3 synthetic genre templates (Bolero, Slow Rock, Rumba).
Synthetic only: no Korg data, no owner files. Output: fixtures/<genre>.txt in the harness line format.
Mapping (research choice, not a Pa5X fact): drum->Drum(role 2, GM2 kit MSB120/LSB0/PC0), bass->Bass(role 1, MSB121/LSB0/PC33),
chord->Acc1(role 4, MSB121/LSB0/PC0 or PC24 for Rumba). P3 PPQ 480 -> 384; microtiming ms folded into ticks at the genre tempo."""
import os, sys
sys.path.insert(0, os.path.join(os.path.dirname(__file__), '..', 'p3-style-pattern'))
import genres

CLIPPED = [0]
ROLE = {'bass': 1, 'drum': 2, 'chord': 4}
# element index -> (name, template bars used, loop)
ELEMENTS = [(0, 'Intro1', [0, 1], 0), (3, 'Var1', [0, 1, 2, 3], 1), (4, 'Var2', [0, 1], 1), (7, 'Fill1', [3], 0), (12, 'End1', [0], 0)]


def build(g):
    num, den = map(int, g['meter'].split('/'))
    bar480 = g['bar']
    bar384 = num * (1536 // den)
    ms_to_tick = g['qbpm'] / 60000.0 * 384
    out = ['# P3 genre %s, synthetic' % g['name'], 'STYLE %s %d %d %d' % (g['name'], g['qbpm'], num, den)]
    for idx, _name, bars, loop in ELEMENTS:
        out.append('ELEM %d %d %d %d %d' % (idx, len(bars), num, den, loop))
        length = len(bars) * bar384
        for track in ('bass', 'drum', 'chord'):
            if track == 'drum':
                sel = (120, 0, 0)
            elif track == 'bass':
                sel = (121, 0, 33)
            else:
                sel = (121, 0, 24 if g['name'] == 'rumba' else 0)
            out.append('TRACK %d %d %d %d' % ((ROLE[track],) + sel))
            evs = []
            for j, b in enumerate(bars):
                for n in g['template']:
                    if n['track'] != track or not (b * bar480 <= n['tick'] < (b + 1) * bar480):
                        continue
                    t = round((n['tick'] - b * bar480 + j * bar480) * 384 / 480 + n['ms'] * ms_to_tick)
                    d = max(1, round(n['dur'] * 384 / 480))
                    t = min(max(t, 0), length - 1)
                    d = min(d, length - t)
                    evs.append((t, d, n['pitch'], n['vel']))
            evs.sort()
            # A single-channel SMF cannot hold two sounding notes of one pitch unambiguously, so a same-pitch
            # overlap (from microtiming) is resolved by ending the earlier note at the later onset. Counted below.
            last = {}
            evs = [list(e) for e in evs]
            for k, (t, d, p, v) in enumerate(evs):
                if p in last and evs[last[p]][0] + evs[last[p]][1] > t:
                    evs[last[p]][1] = t - evs[last[p]][0]
                    CLIPPED[0] += 1
                last[p] = k
            for t, d, p, v in evs:
                assert d >= 1
                out.append('NOTE %d %d %d %d' % (t, d, p, v))
    return '\n'.join(out) + '\n'


for f in genres.GENRES:
    g = f()
    with open(os.path.join(os.path.dirname(__file__) or '.', 'fixtures', g['name'] + '.txt'), 'w') as fh:
        fh.write(build(g))
    print(g['name'], 'ok', 'same-pitch clips so far', CLIPPED[0])
