"""L8 (Part C on real ACE scores): header guard + bar pairing (P4 Part C, PHASE2_TEST_DESIGN.md; cloud E-27) on the
scores of a run_ace.py block. The request is the one each run sent (run_ace.PROMPTS). Every score is judged; checks
are the Part C ones: melody, rules, chord changes, and the paired grid with render tempo.
Usage: pair_real.py <runs dir> <scratch dir, outside the repo> <out json>
Writes derived numbers only: no ABC text goes into the JSON (ACE outputs stay outside the repo)."""
import json, os, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'p4-leadsheet-backing'))
import backing, backing_check as bc, pair_check as pc  # noqa: E402
sys.path.insert(0, HERE)
from run_ace import PROMPTS  # noqa: E402

METER = {4: (4, 4), 12: (12, 8)}


def one(text, genre, outmid):
    p = PROMPTS[genre]
    req = {'meter': METER[p['timesignature']], 'key': p['keyscale'], 'qpm': p['bpm']}
    try:
        bk = backing.build(text, genre, adapt=True, request=req)
    except backing.Refused as e:
        return {'decision': 'refuse', 'message': str(e)}
    except Exception as e:  # a score the converter cannot read: reported, not hidden
        return {'decision': 'error', 'message': f'{type(e).__name__}: {e}'}
    backing.write_midi(bk, outmid)
    data = open(outmid, 'rb').read()
    checks = {'melody': bc.c_melody(bk, data, text), 'rules': bc.c_rules(bk), 'changes': bc.c_changes(bk),
              'grid_tempo': pc.c_grid_pair(bk, data, bk['qpm'])}
    return {'decision': bk['guard']['decision'], 'score_meter': list(bk['score_meter']), 'score_bars': bk['score_bars'],
            'backing_bars': bk['tune_bars'], 'render_qpm': bk['qpm'],
            'notes': {k: bk['guard'][k] for k in ('key_note', 'tempo_note') if bk['guard'][k]},
            'pass': not any(checks.values()), 'n_failures': {k: len(v) for k, v in checks.items()},
            'first_failures': {k: v[:3] for k, v in checks.items() if v}}


def main(runs_dir, scratch, out_json):
    os.makedirs(scratch, exist_ok=True)
    rows = []
    for runs in sorted(f for f in os.listdir(runs_dir) if f.startswith('runs') and f.endswith('.json')):
        for r in json.load(open(os.path.join(runs_dir, runs))):
            stem = f"{r['genre']}_s{r['seed']}{r['tag']}"
            path = os.path.join(runs_dir, stem + '.abc')
            row = {'run': stem, 'genre': r['genre']}
            if not os.path.exists(path):
                row['decision'] = 'no score'
            else:
                row.update(one(open(path).read(), r['genre'], os.path.join(scratch, stem + '.pair.mid')))
            rows.append(row)
            print(stem, row['decision'], 'PASS' if row.get('pass') else row.get('first_failures') or row.get('message', ''), flush=True)
    rendered = [r for r in rows if 'pass' in r]
    summary = {'scores': len(rows), **{d: sum(r['decision'] == d for r in rows) for d in ('accept', 'pair', 'refuse', 'error', 'no score')},
               'rendered': len(rendered), 'rendered_pass': sum(r['pass'] for r in rendered),
               'pct_backable': round(100 * sum(r.get('pass', False) for r in rows) / len(rows), 1) if rows else None}
    json.dump({'summary': summary, 'rows': rows}, open(out_json, 'w'), indent=1)
    print(json.dumps(summary, indent=1))


if __name__ == '__main__':
    main(*sys.argv[1:4])
