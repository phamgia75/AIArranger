"""P1 evaluation against PHASE2_TEST_DESIGN.md thresholds. Usage: python3 -I evaluate.py CORPUS_DIR OUT_JSON"""
import glob, json, os, subprocess, sys, tempfile
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import abc2smf
import mido

def read_notes(path, skip_names=('Chords',)):
    m = mido.MidiFile(path); tpb = m.ticks_per_beat; notes = []; texts = []
    for tr in m.tracks:
        name = next((e.name for e in tr if e.type == 'track_name'), '')
        t = 0; on = {}
        for e in tr:
            t += e.time
            if e.type == 'text': texts.append((round(t / tpb, 6), e.text))
            if name in skip_names: continue
            if e.type == 'note_on' and e.velocity > 0: on.setdefault((e.channel, e.note), []).append(t)
            elif e.type in ('note_off', 'note_on') and (e.channel, e.note) in on and on[(e.channel, e.note)]:
                s = on[(e.channel, e.note)].pop(0)
                notes.append((round(s / tpb, 6), e.note, round((t - s) / tpb, 6)))
    return sorted(notes), sorted(texts)

def truth_notes(j):
    return sorted((round(n['start'], 6), n['pitch'], round(n['dur'], 6)) for n in j['notes'])

def compare(a, b):
    sa, sb = set(a), set(b); inter = len(sa & sb)
    return {'truth': len(b), 'got': len(a), 'matched': inter, 'missing': sorted(sb - sa)[:5], 'extra': sorted(sa - sb)[:5]}

def main(corpus, out):
    res = {'valid': [], 'malformed': [], 'oracle': []}
    tmp = tempfile.mkdtemp()
    for abc in sorted(glob.glob(f"{corpus}/valid/*.abc")):
        j = json.load(open(abc[:-4] + '.json')); name = os.path.basename(abc)
        mid = f"{tmp}/{name}.mid"
        try:
            song, data = abc2smf.convert(open(abc).read()); open(mid, 'wb').write(data)
        except Exception as e:
            res['valid'].append({'file': name, 'error': f"{type(e).__name__}: {e}"}); continue
        got, texts = read_notes(mid)
        c = compare(got, truth_notes(j))
        tc = sorted((round(t, 6), s) for t, s in j['chords'])
        c['chords_truth'] = len(tc); c['chords_matched'] = len(set(texts) & set(tc))
        c['bad_bars'] = len(abc2smf.bar_check(song)); c['file'] = name
        c.update({k: j[k] for k in ('meter', 'repeat', 'key_change')})
        res['valid'].append(c)
        # oracle: abc2midi (GPL, external tool, reference only). Compare melody notes, ignore its chord accompaniment.
        ref = f"{tmp}/{name}.ref.mid"
        p = subprocess.run(['abc2midi', abc, '-o', ref, '-NGUI', '-NFNP'], capture_output=True, text=True)
        if os.path.exists(ref):
            m = mido.MidiFile(ref); tpb = m.ticks_per_beat; rn = []
            for tr in m.tracks:
                t = 0; on = {}
                for e in tr:
                    t += e.time
                    if e.type == 'note_on' and e.velocity > 0 and e.channel == 0: on.setdefault(e.note, []).append(t)
                    elif e.type in ('note_off', 'note_on') and e.channel == 0 and on.get(e.note):
                        s = on[e.note].pop(0); rn.append((round(round(s / tpb * 24) / 24, 3), e.note))  # abc2midi adds a 1-tick offset; snap to 1/24 beat
            ours = sorted((round(round(s * 24) / 24, 3), p_) for s, p_, d in got); rn = sorted(rn)
            res['oracle'].append({'file': name, 'agree_onset_pitch': len(set(ours) & set(rn)), 'ours': len(ours), 'abc2midi': len(rn)})
    for abc in sorted(glob.glob(f"{corpus}/malformed/*.abc")):
        name = os.path.basename(abc)
        try:
            abc2smf.convert(open(abc).read()); r = {'file': name, 'outcome': 'ACCEPTED (should fail)'}
        except abc2smf.ABCError as e:
            r = {'file': name, 'outcome': 'located_error' if e.line else 'error_without_location', 'msg': str(e)}
        except Exception as e:
            r = {'file': name, 'outcome': 'CRASH', 'msg': f"{type(e).__name__}: {e}"}
        res['malformed'].append(r)
    v = res['valid']
    summ = {
        'files': len(v), 'conversion_errors': sum('error' in x for x in v),
        'notes_truth': sum(x.get('truth', 0) for x in v), 'notes_matched': sum(x.get('matched', 0) for x in v),
        'notes_extra': sum(x.get('got', 0) - x.get('matched', 0) for x in v),
        'chords_truth': sum(x.get('chords_truth', 0) for x in v), 'chords_matched': sum(x.get('chords_matched', 0) for x in v),
        'malformed_located': sum(x['outcome'] == 'located_error' for x in res['malformed']),
        'malformed_total': len(res['malformed']), 'malformed_crash': sum(x['outcome'] == 'CRASH' for x in res['malformed']),
        'oracle_agree': sum(x['agree_onset_pitch'] for x in res['oracle']), 'oracle_ours': sum(x['ours'] for x in res['oracle']),
    }
    res['summary'] = summ
    json.dump(res, open(out, 'w'), indent=1, default=str)
    print(json.dumps(summ, indent=1))

if __name__ == '__main__':
    main(sys.argv[1], sys.argv[2])
