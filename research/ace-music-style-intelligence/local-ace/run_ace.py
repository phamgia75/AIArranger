"""Drive ACE Music score-only runs (plan + ABC, no audio) through the local HTTP API, per LOCAL_ACE_BRIEF.md §4.
Standard library only. Raw scores and events go to OUT (outside the repo: ACE outputs fall under the ACE licence).
Usage: run_ace.py <port> <variant label> <out dir> [seeds, default 1-5] [repeat label]
Prompts are fixed here, before any run; bpm is ACE's plan tempo in quarter notes per minute (acemusic/options.py)."""
import json, os, sys, time, urllib.request

PROMPTS = {
    'bolero': {'caption': 'Vietnamese bolero ballad, slow and sentimental, nylon-string guitar, piano and strings, instrumental',
               'bpm': 70, 'keyscale': 'A minor', 'timesignature': 4},
    # 66 dotted-quarter beats per minute = 99 quarter notes per minute
    'slow_rock': {'caption': 'Slow rock ballad in 12/8 with a triplet feel, electric piano, clean guitar arpeggios, bass and drums, instrumental',
                  'bpm': 99, 'keyscale': 'C major', 'timesignature': 12},
    'rumba': {'caption': 'Latin rumba ballad, nylon-string guitar, congas and bongos, bass, warm and romantic, instrumental',
              'bpm': 100, 'keyscale': 'D minor', 'timesignature': 4},
}
COMMON = {'lyrics': '', 'abc': True, 'music': False, 'duration': 90}


def call(port, path, body=None):
    req = urllib.request.Request(f'http://127.0.0.1:{port}{path}', data=None if body is None else json.dumps(body).encode(),
                                 method='GET' if body is None else 'POST', headers={'Content-Type': 'application/json'})
    with urllib.request.urlopen(req, timeout=30) as r:
        return json.load(r)


def run_one(port, genre, seed, out, tag):
    body = dict(COMMON, **PROMPTS[genre], seed=seed)
    t0 = time.monotonic()
    song = call(port, '/api/sessions', body)
    sid, events, seen, t_final, status, last_abc = song['id'], [], 0, None, song['status'], None
    deadline = t0 + 900
    while time.monotonic() < deadline:
        page = call(port, f'/api/sessions/{sid}/events?since={seen}')
        for e in page['events']:
            seen = e['seq']
            # acemusic 0.1.2+15 sends no abc_final (docs/API.md lists it): the score is the last abc event,
            # finished at the abc stage_end
            if e['event'] == 'abc':
                last_abc = e['text']
            if t_final is None and (e['event'] == 'abc_final' or e['event'] == 'stage_end' and e.get('stage') == 'abc'):
                t_final = time.monotonic() - t0
            if e['event'] not in ('abc', 'lm_progress'):
                events.append(e)
        status = page['status']
        if status in ('complete', 'failed', 'stopped') and not page['events']:
            break
        time.sleep(0.25)
    final = next((e['text'] for e in events if e['event'] == 'abc_final'), last_abc)
    try:  # the service's stored score, to confirm the last abc event is the finished one
        stored = call(port, f'/api/sessions/{sid}/score', {})
        same_as_stored = stored.get('source') == 'song' and (stored.get('abc') or '').strip() == (final or '').strip()
        if stored.get('source') == 'song' and stored.get('abc'):
            final = stored['abc']  # the service's stored copy is the canonical finished score
    except Exception as e:
        same_as_stored = f'score endpoint: {e}'
    stem = os.path.join(out, f'{genre}_s{seed}{tag}')
    if final is not None:
        open(stem + '.abc', 'w').write(final)
    json.dump({'request': body, 'id': sid, 'status': status, 'events': events}, open(stem + '.events.json', 'w'), indent=1)
    stages = {e['stage']: {k: e.get(k) for k in ('reason', 'seconds', 'tokens')} for e in events if e['event'] == 'stage_end'}
    meta = next((e['metadata'] for e in events if e['event'] == 'metadata'), {})
    errors = [e.get('message') for e in events if e['event'] in ('error', 'warning')]
    return {'genre': genre, 'seed': seed, 'tag': tag, 'status': status, 'has_abc': final is not None,
            'wall_to_abc_end_s': None if t_final is None else round(t_final, 2),
            'server_elapsed_abc_end_s': next((e.get('elapsed') for e in events if e['event'] == 'abc_final'
                                             or e['event'] == 'stage_end' and e.get('stage') == 'abc'), None),
            'stages': stages, 'plan': {k: meta.get(k) for k in ('bpm', 'keyscale', 'timesignature', 'duration')},
            'same_as_stored_score': same_as_stored, 'messages': errors}


def main():
    port, variant, out = sys.argv[1], sys.argv[2], sys.argv[3]
    seeds = [int(s) for s in sys.argv[4].split(',')] if len(sys.argv) > 4 else [1, 2, 3, 4, 5]
    tag = sys.argv[5] if len(sys.argv) > 5 else ''
    os.makedirs(out, exist_ok=True)
    rows = []
    for genre in PROMPTS:
        for seed in seeds:
            r = run_one(port, genre, seed, out, tag)
            r['variant'] = variant
            rows.append(r)
            print(f"{variant} {genre} s{seed}{tag}: {r['status']} abc={r['has_abc']} t={r['wall_to_abc_end_s']}s "
                  f"abc_tokens={r['stages'].get('abc', {}).get('tokens')}", flush=True)
    path = os.path.join(out, f'runs{tag}.json')
    json.dump(rows, open(path, 'w'), indent=1)
    print('wrote', path)


if __name__ == '__main__':
    main()
