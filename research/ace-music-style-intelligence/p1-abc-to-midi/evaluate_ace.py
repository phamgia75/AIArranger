"""Part A of the Priority 4 protocol: the converter on ACE-layout ABC. Usage: evaluate_ace.py <ace_corpus dir> <out.json>"""
import glob, json, os, re, sys
from fractions import Fraction as F
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import abc2smf


def notes_of(song):
    out = {}
    for v in song['voices']:
        ns, _ = abc2smf.expand_repeats(v)
        out[v.id] = sorted((n['pitch'], n['start'], n['dur']) for n in ns)
    return out


def score(path):
    text = open(path).read()
    truth = json.load(open(path[:-4] + '.json'))
    r = {'file': os.path.basename(path)}
    # default mode: w: stays a located error
    try:
        abc2smf.convert(text)
        r['default_mode'] = 'ok'
    except abc2smf.ABCError as e:
        r['default_mode'] = f'error line {e.line} col {e.col}'
    want_default_error = truth['lyrics_lines'] > 0
    r['default_mode_ok'] = (r['default_mode'] != 'ok') == want_default_error and \
        (not want_default_error or (r['default_mode'].startswith('error line') and 'None' not in r['default_mode']))
    song, smf = abc2smf.convert(text, lyrics='ignore')
    import io, mido
    ts = [(m.numerator, m.denominator) for m in mido.MidiFile(file=io.BytesIO(smf)).tracks[0] if m.type == 'time_signature']
    r['time_signature_ok'] = ts == [tuple(truth['meter'])]     # added after the defect found in Part B (not a frozen floor)
    got = notes_of(song)
    want = {v: sorted((n['pitch'], F(n['start']), F(n['dur'])) for n in ns) for v, ns in truth['voices'].items()}
    gw = sum(len(v) for v in want.values())
    matched = sum(len(set(got.get(v, [])) & set(ns)) for v, ns in want.items())
    extra = sum(len(ns) for ns in got.values()) - matched
    r['notes'] = [matched, gw, extra]
    gc = sorted((c[1], c[2]) for c in song['chords'])
    wc = sorted((F(t), s) for t, s in truth['chords'])
    r['chords'] = [len(set(gc) & set(wc)), len(wc), len(gc) - len(set(gc) & set(wc))]
    r['bad_bars'] = len(abc2smf.bar_check(song))
    lw = [w for w in song['warnings'] if 'lyrics' in w]
    r['lyric_warnings'] = [len(lw), truth['lyrics_lines']]
    r['lyric_warnings_located'] = all(re.match(r'^line \d+, col 1: ', w) for w in lw)
    kept = repr([(v.id, v.notes, getattr(v, 'chordsyms', [])) for v in song['voices']]) + repr(song['chords']) + \
        repr(song['sections']) + repr(song['warnings'])
    r['lyric_text_kept'] = ' la ' in kept or "'la" in kept
    r['sections'] = [[str(t), n] for t, n in song['sections']] == truth['sections']
    r['pass'] = (matched == gw and extra == 0 and r['chords'][0] == len(wc) and r['chords'][2] == 0 and r['bad_bars'] == 0
                 and len(lw) == truth['lyrics_lines'] and r['lyric_warnings_located'] and not r['lyric_text_kept']
                 and r['default_mode_ok'])
    return r


def main(corpus, out):
    rows = [score(p) for p in sorted(glob.glob(os.path.join(corpus, 'ace_*.abc')))]
    tot = {'tunes': len(rows), 'pass': sum(r['pass'] for r in rows),
           'notes': [sum(r['notes'][0] for r in rows), sum(r['notes'][1] for r in rows), sum(r['notes'][2] for r in rows)],
           'chords': [sum(r['chords'][0] for r in rows), sum(r['chords'][1] for r in rows), sum(r['chords'][2] for r in rows)],
           'bad_bars': sum(r['bad_bars'] for r in rows),
           'lyric_lines': sum(r['lyric_warnings'][1] for r in rows), 'lyric_warnings': sum(r['lyric_warnings'][0] for r in rows),
           'sections_match': sum(r['sections'] for r in rows), 'time_signature_ok': sum(r['time_signature_ok'] for r in rows)}
    rep = {'total': tot, 'all_pass': tot['pass'] == tot['tunes'], 'tunes': rows}
    json.dump(rep, open(out, 'w'), indent=1)
    print(json.dumps({'total': tot, 'all_pass': rep['all_pass'], 'failing': [r for r in rows if not r['pass']]}, indent=1))
    return 0 if rep['all_pass'] else 1


if __name__ == '__main__':
    sys.exit(main(sys.argv[1], sys.argv[2]))
