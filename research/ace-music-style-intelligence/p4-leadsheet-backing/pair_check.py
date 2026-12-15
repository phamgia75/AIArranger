"""Part C of the Priority 4 protocol (PHASE2_TEST_DESIGN.md, P4 Part C): header guard and bar pairing after ACE.
Usage: pair_check.py <ace_corpus dir> <pair_corpus dir> <out dir>   → results_pair.json next to this file."""
import copy, glob, io, json, os, re, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import mido
import backing, backing_check as bc

GENRES = {(6, 8): ('slow_rock',), (2, 4): ('bolero', 'rumba')}
# 12 header cases fixed with the protocol: 4 accept, 4 pair, 4 refuse (score, request, decision, key note?, tempo note?)
TABLE = [
    (((4, 4), 'Am', 70), ((4, 4), 'Am', 70), 'accept', False, False),
    (((4, 4), 'C', 70), ((4, 4), 'Am', 70), 'accept', True, False),          # relative major
    (((4, 4), 'Dm', 101), ((4, 4), 'Dm', 100), 'accept', False, False),      # 1 % off: kept
    (((12, 8), 'C', 80), ((12, 8), 'C', 99), 'accept', False, True),         # 19 % off: request tempo
    (((6, 8), 'C', 76), ((12, 8), 'C', 99), 'pair', False, True),
    (((6, 8), 'C', 100), ((12, 8), 'C', 99), 'pair', False, False),
    (((2, 4), 'Dm', 100), ((4, 4), 'Dm', 100), 'pair', False, False),
    (((2, 4), 'F', 100), ((4, 4), 'Dm', 104), 'pair', True, True),           # relative major, 4 % off
    (((4, 4), 'C', 100), ((12, 8), 'C', 99), 'refuse', False, False),
    (((3, 4), 'Am', 70), ((4, 4), 'Am', 70), 'refuse', False, False),
    (((6, 8), 'Am', 70), ((4, 4), 'Am', 70), 'refuse', False, False),
    (((2, 4), 'E', 100), ((12, 8), 'C', 99), 'refuse', True, False),          # other key
]


def c_table():
    bad = []
    for i, ((sm, sk, sq), (rm, rk, rq), dec, kn, tn) in enumerate(TABLE):
        g = backing.guard({'meter': sm, 'key': sk, 'qpm': sq}, {'meter': rm, 'key': rk, 'qpm': rq})
        got = (g['decision'], bool(g['key_note']), bool(g['tempo_note']), g['render_qpm'])
        want = (dec, kn, tn, rq if tn else sq)
        if got != want:
            bad.append(f'case {i + 1}: got {got}, want {want}')
    return bad


def c_grid_pair(bk, midi_bytes, qpm):
    bad = []
    starts = {row[0] for row in bk['plan']}
    tb = bk['bar_ticks'] // 2 if bk['paired'] else bk['bar_ticks']
    for k in range(bk['score_bars']):
        pos = bk['intro_ticks'] + k * tb
        on_start = k % 2 == 0 or not bk['paired']          # unpaired (accept): every score bar is a backing bar
        if on_start and pos not in starts:
            bad.append(f'score bar {k + 1} not on a backing bar start')
        if not on_start and (pos in starts or pos - tb not in starts):
            bad.append(f'score bar {k + 1} not in the middle of a backing bar')
    if bk['tune_bars'] * (2 if bk['paired'] else 1) < bk['score_bars']:
        bad.append(f"{bk['score_bars']} score bars, only {bk['tune_bars']} backing bars")
    tempos = [m.tempo for m in mido.MidiFile(file=io.BytesIO(midi_bytes)).tracks[0] if m.type == 'set_tempo']
    if tempos != [int(60_000_000 / qpm)]:
        bad.append(f'tempo {tempos} vs render tempo {qpm}')
    return bad


def tunes(ace_dir, pair_dir):
    out = []
    for p in sorted(glob.glob(os.path.join(ace_dir, 'ace_*.abc'))) + sorted(glob.glob(os.path.join(pair_dir, 'pair_*.abc'))):
        text = open(p).read()
        m = re.search(r'^M:(\d+)/(\d+)', text, re.M)
        meter = (int(m.group(1)), int(m.group(2)))
        if meter in GENRES:
            key = re.search(r'^K:\s*(\S+)', text, re.M).group(1)
            qpm = float(re.search(r'^Q:1/4=(\d+)', text, re.M).group(1))
            out.append((os.path.basename(p), text, meter, key, qpm))
    return out


def render(text, genre, request, outmid):
    bk = backing.build(text, genre, adapt=True, request=request)
    backing.write_midi(bk, outmid)
    return bk, open(outmid, 'rb').read()


def main(ace_dir, pair_dir, outdir):
    os.makedirs(outdir, exist_ok=True)
    rows, notes = [], []
    for name, text, meter, key, qpm in tunes(ace_dir, pair_dir):
        for genre in GENRES[meter]:
            req = {'meter': backing.PAIR[meter], 'key': key, 'qpm': round(qpm * 1.1)}   # 10 % off: request tempo
            outmid = os.path.join(outdir, f'{name[:-4]}_{genre}.mid')
            bk, data = render(text, genre, req, outmid)
            r = {'tune': name, 'genre': genre, 'score_meter': list(meter), 'score_bars': bk['score_bars'],
                 'backing_bars': bk['tune_bars'], 'checks': {'melody': bc.c_melody(bk, data, text), 'rules': bc.c_rules(bk),
                 'changes': bc.c_changes(bk), 'grid_tempo': c_grid_pair(bk, data, req['qpm'])},
                 'guard': {k: v for k, v in bk['guard'].items() if v}}
            r['pass'] = not any(r['checks'].values())
            rows.append(r)
            print(name, genre, 'PASS' if r['pass'] else {k: v[:2] for k, v in r['checks'].items() if v}, flush=True)
    table = c_table()
    # test the test: 4 faults, each must fail its check
    name, text, meter, key, qpm = next(t for t in tunes(ace_dir, pair_dir)
                                      if t[2] == (6, 8) and backing.build(t[1], 'slow_rock', adapt=True)['score_bars'] % 2)
    req = {'meter': (12, 8), 'key': key, 'qpm': round(qpm * 1.1)}
    bk, data = render(text, 'slow_rock', req, os.path.join(outdir, 'mutant.mid'))
    caught = {}
    m1 = copy.deepcopy(bk)                                   # odd score bar on a bar start
    tb = m1['bar_ticks'] // 2
    m1['plan'] = [[m1['intro_ticks'] + k * tb, 'x', 0, k] for k in range(m1['score_bars'])] + m1['plan']
    caught['odd bar on a bar start'] = bool(c_grid_pair(m1, data, req['qpm']))
    m2 = copy.deepcopy(bk); m2['tune_bars'] -= 1              # padding dropped
    caught['padding dropped'] = bool(c_grid_pair(m2, data, req['qpm']))
    saved = dict(backing.PAIR); backing.PAIR[(4, 4)] = (12, 8)   # guard accepts 4/4 for Slow Rock
    caught['guard pairs 4/4 into 12/8'] = bool(c_table())
    backing.PAIR.clear(); backing.PAIR.update(saved)
    m4 = copy.deepcopy(bk); m4['qpm'] = qpm                    # tempo left at the score's Q:
    p4 = os.path.join(outdir, 'mutant_tempo.mid'); backing.write_midi(m4, p4)
    caught['tempo left at score Q'] = bool(c_grid_pair(m4, open(p4, 'rb').read(), req['qpm']))
    res = {'renders': len(rows), 'renders_pass': sum(r['pass'] for r in rows),
           'by_meter': {f'{a}/{b}': sum(1 for r in rows if tuple(r['score_meter']) == (a, b)) for a, b in GENRES},
           'odd_score_bar_tunes': len({r['tune'] for r in rows if r['score_bars'] % 2}),
           'guard_table': {'cases': len(TABLE), 'failures': table}, 'mutant_tune': name, 'mutants_caught': caught,
           'rows': rows}
    res['all_pass'] = res['renders_pass'] == res['renders'] and not table and all(caught.values())
    json.dump(res, open(os.path.join(HERE, 'results_pair.json'), 'w'), indent=1)
    print(json.dumps({k: v for k, v in res.items() if k != 'rows'}, indent=1))


if __name__ == '__main__':
    main(*sys.argv[1:4])
