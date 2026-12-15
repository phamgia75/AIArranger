"""L3 (content inventory) and L6 (Ins voice usefulness) on the scores of run_ace.py blocks, per LOCAL_ACE_BRIEF.md §4/§7.
Descriptive only. Writes derived numbers only (no ABC text) to the JSON.
Usage: inventory.py <out json> <runs dir> [<runs dir> ...]"""
import collections, json, os, re, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'p1-abc-to-midi'))
import abc2smf  # noqa: E402


def body_without_quotes(text):
    return re.sub(r'"[^"]*"', '', '\n'.join(l for l in text.split('\n') if not re.match(r'^[A-Za-z]:|^%', l)))


def l3(text):
    body = body_without_quotes(text)
    return {
        'voices': list(dict.fromkeys(re.findall(r'^V:\s*(\S+)', text, re.M)))[:8],
        'L': sorted(set(re.findall(r'^L:\s*(\S+)', text, re.M))),
        'chord_symbols': dict(collections.Counter(re.findall(r'"([A-G][^"]*)"', text)).most_common()),
        'tuplets': len(re.findall(r'\(\d', body)),
        'ties': body.count('-'),
        'repeats': len(re.findall(r'\|:|:\||\[1|\[2', body)),
        'meter_changes': len(re.findall(r'\[M:', text)) + max(0, len(re.findall(r'^M:', text, re.M)) - 1),
        'key_changes': len(re.findall(r'\[K:', text)) + max(0, len(re.findall(r'^K:', text, re.M)) - 1),
        'dynamics_or_decorations': dict(collections.Counter(re.findall(r'![^!\s]+!', text)).most_common()),
        'midi_or_instrument_lines': len(re.findall(r'^%%MIDI|^%%instrument|program', text, re.M)),
        'sections': re.findall(r'^%\s*(\w[\w ]*)$', text, re.M)[:12],
    }


def l6(text):
    try:
        song, _ = abc2smf.convert(text, lyrics='ignore')
    except Exception as e:
        return {'error': f'{type(e).__name__}: {e}'}
    chords = sorted((t, s) for _, t, s in song['chords'])
    def chord_at(t):
        cur = None
        for ct, s in chords:
            if ct <= t: cur = s
            else: break
        return cur
    out = {}
    vocal_on = {(n['start'], n['pitch'] % 12) for v in song['voices'] if v.id.lower().startswith('voc') for n in v.notes}
    for v in song['voices']:
        notes = [n for n in v.notes if not n.get('tie')]
        if not notes:
            out[v.id] = {'notes': 0}
            continue
        in_chord = n_chord = 0
        for n in notes:
            s = chord_at(n['start'])
            if s is None: continue
            try:
                root, q, bass = abc2smf.parse_chord_symbol(s)
            except Exception:
                continue
            n_chord += 1
            pcs = {(root + i) % 12 for i in q} | ({bass} if bass is not None else set())
            in_chord += n['pitch'] % 12 in pcs
        onsets = collections.Counter(n['start'] for n in notes)
        bars = {int(n['start'] / song['meter']) for n in notes}
        out[v.id] = {'notes': len(notes), 'bars_with_notes': len(bars),
                     'max_simultaneous': max(onsets.values()), 'pct_chord_tones': round(100 * in_chord / n_chord, 1) if n_chord else None,
                     'pct_doubling_vocal': round(100 * sum((n['start'], n['pitch'] % 12) in vocal_on for n in notes) / len(notes), 1)
                     if not v.id.lower().startswith('voc') else None,
                     'pitch_range': [min(n['pitch'] for n in notes), max(n['pitch'] for n in notes)]}
    return out


def main(out_json, *dirs):
    rows = []
    for d in dirs:
        for runs in sorted(f for f in os.listdir(d) if f.startswith('runs') and f.endswith('.json')):
            for r in json.load(open(os.path.join(d, runs))):
                stem = f"{r['genre']}_s{r['seed']}{r['tag']}"
                p = os.path.join(d, stem + '.abc')
                if not os.path.exists(p):
                    continue
                t = open(p).read()
                rows.append({'dir': os.path.basename(os.path.normpath(d)), 'run': stem, 'variant': r.get('variant'),
                             'L3': l3(t), 'L6': l6(t)})
                print(stem, {k: (v.get('notes'), v.get('pct_chord_tones'), v.get('pct_doubling_vocal')) for k, v in rows[-1]['L6'].items()
                             if isinstance(v, dict)}, flush=True)
    agg = collections.Counter()
    for r in rows:
        agg.update(r['L3']['chord_symbols'])
    summary = {'scores': len(rows), 'chord_vocabulary': dict(agg.most_common()),
               'with_tuplets': sum(r['L3']['tuplets'] > 0 for r in rows), 'with_repeats': sum(r['L3']['repeats'] > 0 for r in rows),
               'with_meter_changes': sum(r['L3']['meter_changes'] > 0 for r in rows),
               'with_dynamics': sum(bool(r['L3']['dynamics_or_decorations']) for r in rows),
               'with_instrument_lines': sum(r['L3']['midi_or_instrument_lines'] > 0 for r in rows)}
    json.dump({'summary': summary, 'rows': rows}, open(out_json, 'w'), indent=1, default=str)
    print(json.dumps(summary, indent=1))


if __name__ == '__main__':
    main(*sys.argv[1:])
