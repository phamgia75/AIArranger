"""L2 (ABC validity), L4 (controllability) and L7 (ACE score -> Style backing) on the ACE score-only runs, per
LOCAL_ACE_BRIEF.md §4. Rules were fixed in the brief before any run. Needs abc2midi on PATH (GPL, separate program,
reference oracle only) and mido (MIT) for the P4 checks.
Usage: analyze.py <runs dir> <scratch dir for MIDI> <metrics.json>
Writes derived metrics only: no ABC text goes into metrics.json (ACE outputs stay outside the repo)."""
import json, os, re, subprocess, sys
from fractions import Fraction as F
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'p4-leadsheet-backing'))
import backing, backing_check, abc2smf  # noqa: E402  (backing puts p1/p3 on the path first)

sys.path.insert(0, HERE)
from run_ace import PROMPTS  # noqa: E402


def oracle(path, mid):
    p = subprocess.run(['abc2midi', path, '-o', mid], capture_output=True, text=True, timeout=60)
    lines = (p.stdout + p.stderr).splitlines()
    errors = [l for l in lines if re.search(r'\berror\b', l, re.I)]
    bars = [l for l in lines if re.search(r'\bbar\b.*\b(units|beats|length)\b|\bunits\b.*\bbar\b', l, re.I)]
    warnings = [l for l in lines if re.search(r'\bwarning\b', l, re.I)]
    return {'rc': p.returncode, 'errors': errors[:5], 'n_errors': len(errors), 'bar_warnings': bars[:5],
            'n_bar_warnings': len(bars), 'n_warnings': len(warnings), 'midi': os.path.exists(mid) and os.path.getsize(mid) > 14}


def p1(text):
    try:
        song, _ = abc2smf.convert(text, lyrics='ignore')
    except abc2smf.ABCError as e:
        return {'parse': False, 'error': str(e)[:200]}, None
    except Exception as e:  # a crash in the research converter is a converter finding, not an ACE one
        return {'parse': False, 'error': f'crash {type(e).__name__}: {e}'[:200]}, None
    strict, bad = 0, []
    for v in song['voices']:
        for i, (s, L, ln, tok) in enumerate(v.bars):
            if L > 0:
                strict += 1
                if L != song['meter']:
                    bad.append({'voice': v.id, 'line': ln, 'bar_index': i, 'length': str(L)})
    return {'parse': True, 'bars': strict, 'bad_bars_strict': len(bad), 'bad_bars_p1_exempt': len(abc2smf.bar_check(song)),
            'bad_examples': bad[:5], 'warnings': len(song['warnings'])}, song


def headers(text):
    """First M:, K:, Q: as written (header or first body occurrence)."""
    m = re.search(r'^M:\s*(\S+)', text, re.M)
    k = re.search(r'^K:\s*([A-G][#b]?)\s*(m|min|minor|maj|major|dor|mix|phr|lyd|loc|aeo|ion)?', text, re.M | re.I)
    q = re.search(r'^Q:\s*(?:"[^"]*"\s*)?(\d+)/(\d+)\s*=\s*(\d+(?:\.\d+)?)', text, re.M)
    meter = {'C': '4/4', 'C|': '2/2'}.get(m[1], m[1]) if m else None
    key = None
    if k:
        mode = (k[2] or '').lower()
        mode = 'minor' if mode in ('m', 'min', 'minor', 'aeo') else 'major' if mode in ('', 'maj', 'major', 'ion') else mode
        key = f'{k[1]} {mode}'
    qpm = float(q[3]) * 4 * int(q[1]) / int(q[2]) if q else None  # quarter notes per minute, as ACE's score_metas
    return {'M': meter, 'K': key, 'Q_raw': q[0][2:].strip() if q else None, 'Q_qpm': qpm,
            'n_M': len(re.findall(r'^M:', text, re.M)), 'n_K': len(re.findall(r'^K:', text, re.M)),
            'n_Q': len(re.findall(r'^Q:', text, re.M))}


def l4(h, genre):
    want = PROMPTS[genre]
    wm = f"{want['timesignature']}/{4 if want['timesignature'] < 6 else 8}"
    wk = want['keyscale'].replace('♭', 'b')
    ok = {'M': h['M'] == wm, 'K': (h['K'] or '').lower() == wk.lower(),
          'Q': h['Q_qpm'] is not None and abs(h['Q_qpm'] - want['bpm']) < 0.5}
    return {'want': {'M': wm, 'K': wk, 'qpm': want['bpm']}, 'match': ok, 'all': all(ok.values())}


def bar_of(msg, bk):
    t = re.search(r' at (\d+)| (\d+)-\d+ ', msg)
    if not t:
        return None
    tick = int(t[1] or t[2])
    return (tick - bk['intro_ticks']) // bk['bar_ticks'] + 1  # tune bar number (<= 0: intro)


def l7(text, genre, song, outmid):
    sig = tuple(song['sig'])
    if sig not in backing.GENRES_FOR:
        return {'eligible': False, 'reason': f'meter {sig[0]}/{sig[1]}'}
    g = genre if genre in backing.GENRES_FOR[sig] else backing.GENRES_FOR[sig][0]
    try:
        bk, _, checks = backing_check.run_one(text, g, outmid)
    except backing.Refused as e:
        return {'eligible': True, 'genre': g, 'pass': False, 'refused': str(e)[:200]}
    except Exception as e:
        return {'eligible': True, 'genre': g, 'pass': False, 'crash': f'{type(e).__name__}: {e}'[:200]}
    fails = {k: [{'msg': m, 'tune_bar': bar_of(m, bk)} for m in v[:3]] for k, v in checks.items() if v}
    return {'eligible': True, 'genre': g, 'pass': not fails, 'tune_bars': bk['tune_bars'],
            'n_failures': {k: len(v) for k, v in checks.items()}, 'failures': fails}


def main(runs_dir, scratch, out_json):
    os.makedirs(scratch, exist_ok=True)
    rows = []
    for runs in sorted(f for f in os.listdir(runs_dir) if f.startswith('runs') and f.endswith('.json')):
        for r in json.load(open(os.path.join(runs_dir, runs))):
            stem = f"{r['genre']}_s{r['seed']}{r['tag']}"
            row = dict(r)
            path = os.path.join(runs_dir, stem + '.abc')
            if not r['has_abc']:
                row.update(valid=False)
                rows.append(row)
                continue
            text = open(path).read()
            row['abc_bytes'] = len(text.encode())
            row['oracle'] = oracle(path, os.path.join(scratch, stem + '.abc2midi.mid'))
            row['p1'], song = p1(text)
            row['headers'] = headers(text)
            row['l4'] = l4(row['headers'], r['genre'])
            # valid: both tools parse it with no error, and neither finds a bar whose length differs from M:
            row['valid'] = (row['oracle']['rc'] == 0 and row['oracle']['n_errors'] == 0 and row['oracle']['midi']
                            and row['oracle']['n_bar_warnings'] == 0
                            and row['p1']['parse'] and row['p1']['bad_bars_strict'] == 0)
            row['l7'] = l7(text, r['genre'], song, os.path.join(scratch, stem + '.backing.mid')) if row['valid'] else None
            rows.append(row)
    n = len(rows)
    valid = sum(r['valid'] for r in rows)
    l4n = sum(bool(r.get('l4', {}).get('all')) for r in rows)
    elig = [r for r in rows if r.get('l7') and r['l7']['eligible']]
    summary = {
        'runs': n, 'with_abc': sum(r['has_abc'] for r in rows),
        'L2': {'valid': valid, 'pct': round(100 * valid / n, 1) if n else None,
               'oracle_clean': sum(r.get('oracle', {}).get('n_errors') == 0 and r.get('oracle', {}).get('rc') == 0 for r in rows),
               'oracle_no_bar_warnings': sum(r.get('oracle', {}).get('n_bar_warnings') == 0 for r in rows),
               'p1_parse': sum(bool(r.get('p1', {}).get('parse')) for r in rows),
               'p1_strict_bars_ok': sum(r.get('p1', {}).get('bad_bars_strict') == 0 for r in rows)},
        'L4': {'all_three': l4n, 'pct': round(100 * l4n / n, 1) if n else None,
               'controllable': bool(n) and l4n / n >= 0.9,
               **{h: sum(bool(r.get('l4', {}).get('match', {}).get(h)) for r in rows) for h in 'MKQ'}},
        'L7': {'eligible': len(elig), 'pass': sum(r['l7']['pass'] for r in elig),
               'pct': round(100 * sum(r['l7']['pass'] for r in elig) / len(elig), 1) if elig else None},
    }
    json.dump({'summary': summary, 'rows': rows}, open(out_json, 'w'), indent=1, default=str)
    print(json.dumps(summary, indent=1))


if __name__ == '__main__':
    main(*sys.argv[1:4])
