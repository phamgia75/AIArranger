"""Listening renders for the AI Style Generator: plays one generated Style through a short chord progression as MIDI.
Order: Intro1, Var1 x2, Fill1, Var2 x2, Fill2, Var3 x2, Fill3, Var4 x2, Fill4, Break, End1. Chords change per bar and
each bar is re-voiced with p3.render. Needs pretty_midi. Usage: render_listen.py <genre> <seed> <out.mid>"""
import os, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import pretty_midi
import p3, style_gen as sg

PROG = {'bolero': [(9, 'min'), (2, 'min'), (4, '7'), (9, 'min')],
        'slow_rock': [(0, 'maj'), (9, 'min'), (5, 'maj'), (7, '7')],
        'rumba': [(2, 'min'), (7, '7'), (0, 'maj'), (9, '7')]}
ORDER = [0, 3, 3, 7, 4, 4, 8, 5, 5, 9, 6, 6, 10, 11, 12]
PROGRAM = {'bass': 33, 'chord': 0}


def main(genre, seed, out):
    st = sg.generate(genre, seed)
    spt = 60.0 / (st['qbpm'] * sg.PPQ)                    # seconds per 480-PPQ tick
    pm = pretty_midi.PrettyMIDI(initial_tempo=st['qbpm'])
    inst = {'drum': pretty_midi.Instrument(0, is_drum=True, name='drums'),
            'bass': pretty_midi.Instrument(PROGRAM['bass'], name='bass'),
            'chord': pretty_midi.Instrument(PROGRAM['chord'] if genre != 'rumba' else 24, name='chord')}
    if genre == 'bolero':
        inst['chord'].program = 24
    bar_no, t0 = 0, 0.0
    prog = PROG[genre]
    for idx in ORDER:
        el = st['elements'][idx]
        for b in range(el['bars']):
            ch = prog[bar_no % len(prog)] if idx not in (0, 12) else prog[0]
            r = p3.render(el, *ch)
            lo, hi = b * el['bar_ticks'], (b + 1) * el['bar_ticks']
            for n in r['notes']:
                if lo <= n['tick'] < hi:
                    s = t0 + (n['tick'] - lo) * spt + n['ms'] / 1000.0
                    inst[n['track']].notes.append(pretty_midi.Note(n['vel'], n['pitch'], max(s, 0.0),
                                                                   max(s, 0.0) + n['dur'] * spt))
            t0 += el['bar_ticks'] * spt
            bar_no += 1
    for i in inst.values():
        pm.instruments.append(i)
    pm.write(out)
    print(out, round(t0, 1), 's')


if __name__ == '__main__':
    main(sys.argv[1], int(sys.argv[2]), sys.argv[3])
