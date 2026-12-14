"""Test the tests: every injected fault must be reported by the P3 checks. Usage: python3 -I mutation_check.py"""
import copy
import sys
sys.path.insert(0, __import__('os').path.dirname(__import__('os').path.abspath(__file__)))
import genres
import p3


def groove_fails(ge):
    return ge['mean_ms'] > 5 or ge['max_ms'] > 15 or ge['vel_corr'] < 0.95 or ge['unmatched'] > 0


def main():
    total = caught = 0
    missed = []
    for gf in genres.GENRES:
        g = gf()
        perf = genres.perform(g)
        for n_bars in (1, 2, 4):
            base = p3.extract_loop(perf, 4, g['bar'], g['grid'], 0, n_bars)
            p3.normalize(base, *g['src'])
            L = base['loop_len']
            pitched = [i for i, n in enumerate(base['notes']) if n['track'] != 'drum']
            drums = [i for i, n in enumerate(base['notes']) if n['track'] == 'drum']
            muts = {}

            def loop_mut(name, f):
                lp = copy.deepcopy(base)
                f(lp)
                muts[name] = lambda lp=lp: bool(p3.check_loop(lp, g['template'], 4, 0, n_bars, g['grid']))

            def groove_mut(name, f):
                lp = copy.deepcopy(base)
                f(lp)
                muts[name] = lambda lp=lp: groove_fails(p3.groove_error(lp, g['template'], 4, 0, g['qbpm']))

            def render_mut(name, f, root=5, q='min'):
                r = p3.render(base, root, q)
                r['bar_ticks'] = g['bar']
                f(r)
                muts[name] = lambda r=r: bool(p3.check_rules(r, base))

            loop_mut('hung_note', lambda lp: lp['notes'][-1].__setitem__('dur', L - lp['notes'][-1]['tick']))
            loop_mut('gap_at_wrap', lambda lp: lp.__setitem__('notes', [n for n in lp['notes']
                                                                        if not (n['track'] == 'drum' and n['tick'] < g['grid'] * 2)]))
            groove_mut('onset_plus_20ms', lambda lp: lp['notes'][drums[1]].__setitem__('ms', lp['notes'][drums[1]]['ms'] + 20))
            groove_mut('dropped_note', lambda lp: lp['notes'].pop(pitched[0]))
            groove_mut('velocity_flattened', lambda lp: [n.__setitem__('vel', 80) for n in lp['notes']])
            render_mut('bass_wrong_pc', lambda r: r['notes'][pitched[0]].__setitem__('pitch', r['notes'][pitched[0]]['pitch'] + 1))
            render_mut('pitched_out_of_range', lambda r: r['notes'][pitched[-1]].__setitem__('pitch', r['notes'][pitched[-1]]['pitch'] + 36))
            render_mut('drum_transposed', lambda r: r['notes'][drums[0]].__setitem__('pitch', r['notes'][drums[0]]['pitch'] + 2))
            render_mut('render_changed_velocity', lambda r: r['notes'][drums[0]].__setitem__('vel', r['notes'][drums[0]]['vel'] - 10))
            chord_i = [i for i in pitched if base['notes'][i]['track'] == 'chord']
            render_mut('b7_on_major_triad', lambda r: r['notes'][chord_i[0]].__setitem__('pitch', r['notes'][chord_i[0]]['pitch'] - (r['notes'][chord_i[0]]['pitch'] - 5) % 12 + 10), 5, 'maj')
            for name, f in muts.items():
                total += 1
                if f():
                    caught += 1
                else:
                    missed.append((g['name'], n_bars, name))
    print(f'mutants caught {caught}/{total}')
    for m in missed:
        print('MISSED', m)
    return 0 if caught == total else 1


if __name__ == '__main__':
    sys.exit(main())
