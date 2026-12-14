"""Run the P3 groundwork checks on the synthetic slice and write results JSON.
Usage: python3 -I run_p3.py OUT_JSON"""
import json
import sys
sys.path.insert(0, __import__('os').path.dirname(__import__('os').path.abspath(__file__)))
import genres
import p3

THRESH = {'loop_pass_rate': 1.0, 'rule_pass_rate': 1.0, 'groove_mean_ms': 5.0, 'groove_max_ms': 15.0,
          'vel_corr': 0.95, 'unmatched': 0}
TARGETS = [(r, q) for r in range(12) for q in ('maj', 'min', '7')]


def run():
    res = {'thresholds': THRESH, 'cases': []}
    for gf in genres.GENRES:
        g = gf()
        perf = genres.perform(g)
        for n_bars in (1, 2, 4):
            loop = p3.extract_loop(perf, 4, g['bar'], g['grid'], 0, n_bars)
            p3.normalize(loop, *g['src'])
            lb = p3.check_loop(loop, g['template'], 4, 0, n_bars, g['grid'])
            ge = p3.groove_error(loop, g['template'], 4, 0, g['qbpm'])
            rule_fail = 0
            examples = []
            for root, q in TARGETS:
                r = p3.render(loop, root, q)
                r['bar_ticks'] = g['bar']
                b = p3.check_rules(r, loop)
                if b:
                    rule_fail += 1
                    examples.append((p3.NAMES[root] + q, b[:3]))
            res['cases'].append({'genre': g['name'], 'bars': n_bars, 'notes': len(loop['notes']),
                                 'loop_violations': lb, 'groove': ge,
                                 'renders': len(TARGETS), 'render_failures': rule_fail, 'examples': examples[:3]})
    c = res['cases']
    res['summary'] = {
        'loop_pass_rate': sum(not x['loop_violations'] for x in c) / len(c),
        'rule_pass_rate': sum(x['renders'] - x['render_failures'] for x in c) / sum(x['renders'] for x in c),
        'groove_mean_ms': max(x['groove']['mean_ms'] for x in c),
        'groove_max_ms': max(x['groove']['max_ms'] for x in c),
        'vel_corr': min(x['groove']['vel_corr'] for x in c),
        'unmatched': sum(x['groove']['unmatched'] for x in c)}
    s = res['summary']
    res['pass'] = (s['loop_pass_rate'] >= 1 and s['rule_pass_rate'] >= 1 and s['groove_mean_ms'] <= 5
                   and s['groove_max_ms'] <= 15 and s['vel_corr'] >= 0.95 and s['unmatched'] == 0)
    return res


if __name__ == '__main__':
    r = run()
    json.dump(r, open(sys.argv[1], 'w'), indent=1)
    for x in r['cases']:
        print(x['genre'], x['bars'], 'notes', x['notes'], 'loopbad', len(x['loop_violations']),
              'renderfail', x['render_failures'], 'groove mean/max %.2f/%.2f vel %.3f unmatched %d' % (
                  x['groove']['mean_ms'], x['groove']['max_ms'], x['groove']['vel_corr'], x['groove']['unmatched']),
              x['examples'][:1], x['loop_violations'][:2])
    print('SUMMARY', r['summary'], 'PASS' if r['pass'] else 'FAIL')
