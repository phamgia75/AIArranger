"""Part B of the Priority 4 protocol: lead sheet → Style backing, checked on every 4/4 and 12/8 tune of the ACE-layout
corpus (4/4 with Bolero and Rumba, 12/8 with Slow Rock) and refusals for 3/4 and 6/8.
Usage: backing_check.py <ace_corpus dir> <out dir>   → results_backing.json next to this file, MIDI in <out dir>."""
import copy, glob, io, json, os, re, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import mido
import backing, abc2smf, p3

# declared tones per p3 quality, written here from the protocol (independent of p3.CHORD_PCS)
TONES = {'maj': {0, 4, 7}, 'min': {0, 3, 7}, '7': {0, 4, 7, 10}, 'maj7': {0, 4, 7, 11}, 'm7': {0, 3, 7, 10},
         'dim': {0, 3, 6}, 'aug': {0, 4, 8}, 'sus2': {0, 2, 7}, 'sus4': {0, 5, 7}, '6': {0, 4, 7, 9}, 'm6': {0, 3, 7, 9},
         'dim7': {0, 3, 6, 9}, 'm7b5': {0, 3, 6, 10}}


def chord_at(bk, tick):
    cs = bk['chords']
    if tick < bk['intro_ticks']:
        return cs[0][1]
    if tick >= bk['intro_ticks'] + bk['tune_bars'] * bk['bar_ticks']:
        return cs[-1][1]
    cur = cs[0][1]
    for t, s in cs:
        if t <= tick:
            cur = s
    return cur


def c_melody(bk, midi_bytes, abc_text):
    song, _ = abc2smf.convert(abc_text, lyrics='ignore')
    want = []
    for v in song['voices']:
        ns, _ = abc2smf.expand_repeats(v)
        want += [(n['pitch'], bk['intro_ticks'] + int(n['start'] * 1920), int(n['dur'] * 1920)) for n in ns]
    mf = mido.MidiFile(file=io.BytesIO(midi_bytes))
    got = []
    for tr in mf.tracks:
        name = next((m.name for m in tr if m.type == 'track_name'), '')
        if not name.startswith('Melody'):
            continue
        t, on = 0, {}
        for m in tr:
            t += m.time
            if m.type == 'note_on' and m.velocity > 0:
                on[m.note] = t
            elif m.type in ('note_off', 'note_on') and m.note in on:
                got.append((m.note, on[m.note], t - on.pop(m.note)))
    return [] if sorted(want) == sorted(got) else [f'melody differs: {len(set(want) ^ set(got))} notes']


def c_rules(bk):
    bad = []
    for track in ('bass', 'chord'):
        for n in bk['tracks'][track]:
            sym = chord_at(bk, n['tick'])
            root, q, sl = backing.chord_of(sym)
            pc = n['pitch'] % 12
            if track == 'bass' and n['role'] == 'R':
                want = {sl if sl is not None else root}
            elif n['role'] in ('R', '3', '5', '7'):
                iv = {'R': 0, '3': None, '5': None, '7': None}[n['role']]
                ordered = sorted(TONES[q])                   # R, 3-role, 5-role, 7-role in ascending order
                if n['role'] == 'R':
                    want = {root}
                elif n['role'] == '7' and len(ordered) < 4:
                    want = {root}                            # declared: a 7 on a triad becomes the root
                else:
                    want = {(root + ordered[{'3': 1, '5': 2, '7': 3}[n['role']]]) % 12}
            else:                                            # bass passing tone, fixed offset from the root
                want = {(root + int(n['role'][1:])) % 12}
            if pc not in want:
                bad.append(f"{track} {n['pitch']} at {n['tick']} role {n['role']} on {sym}")
            if track == 'chord' and (pc - root) % 12 not in TONES[q]:
                bad.append(f"chord part non-chord tone {n['pitch']} on {sym}")
    return bad


def c_changes(bk):
    bad = []
    for track in ('bass', 'chord'):
        for n in bk['tracks'][track]:
            for c in bk['changes']:
                if n['tick'] < c < n['end']:
                    bad.append(f"{track} {n['pitch']} {n['tick']}-{n['end']} across change at {c}")
    return bad


def c_grid(bk, midi_bytes, qpm):
    bad = []
    starts = {row[0] for row in bk['plan']}
    for i in range(bk['tune_bars']):
        if bk['intro_ticks'] + i * bk['bar_ticks'] not in starts:
            bad.append(f'tune bar {i + 1} not on a backing bar start')
    tempos = [m.tempo for m in mido.MidiFile(file=io.BytesIO(midi_bytes)).tracks[0] if m.type == 'set_tempo']
    if tempos != [int(60_000_000 / qpm)]:
        bad.append(f'tempo {tempos} vs Q {qpm}')
    return bad


def run_one(abc_text, genre, outmid):
    bk = backing.build(abc_text, genre)
    backing.write_midi(bk, outmid)
    data = open(outmid, 'rb').read()
    return bk, data, {'melody': c_melody(bk, data, abc_text), 'rules': c_rules(bk), 'changes': c_changes(bk),
                      'grid_tempo': c_grid(bk, data, bk['qpm'])}


def mutants(corpus, outdir):
    caught = {}
    # pick a 4/4 tune with a slash chord if there is one, else any 4/4 tune
    tunes = sorted(glob.glob(os.path.join(corpus, 'ace_*.abc')))
    t44 = [p for p in tunes if re.search(r'^M:4/4', open(p).read(), re.M)]
    t128 = [p for p in tunes if re.search(r'^M:12/8', open(p).read(), re.M)]
    slash = [p for p in t44 + t128 if re.search(r'"[A-G][#b]?/[A-G]', open(p).read())]
    p = t44[0]
    text = open(p).read()
    bk, data, _ = run_one(text, 'bolero', os.path.join(outdir, 'mut.mid'))
    # 1 wrong chord at one bar: the bass and chord notes of the first tune bar rendered one semitone up
    m = copy.deepcopy(bk)
    lo, hi = m['intro_ticks'], m['intro_ticks'] + m['bar_ticks']
    for tr in ('bass', 'chord'):
        for n in m['tracks'][tr]:
            if lo <= n['tick'] < hi:
                n['pitch'] += 1
    caught['wrong chord at one bar'] = bool(c_rules(m))
    # 2 a note across a change
    m = copy.deepcopy(bk)
    c = next(c for c in m['changes'] if c > m['intro_ticks'])
    n = max((n for n in m['tracks']['chord'] if n['tick'] < c), key=lambda n: n['tick'])
    n['end'] = c + 240
    caught['note across a change'] = bool(c_changes(m))
    # 3 melody shifted one tick
    m = copy.deepcopy(bk)
    v = next(iter(m['melody']))
    m['melody'][v][0]['tick'] += 1; m['melody'][v][0]['end'] += 1
    mp = os.path.join(outdir, 'mut3.mid'); backing.write_midi(m, mp)
    caught['melody shifted one tick'] = bool(c_melody(m, open(mp, 'rb').read(), text))
    # 4 slash bass ignored
    # the corpus has a slash chord only in a refused 6/8 tune, so a small 4/4 slash tune is written here
    caught['slash tune itself passes'] = not c_rules(backing.build(SLASH_TUNE, 'bolero'))
    caught['slash bass ignored'] = bool(c_rules(backing.build(SLASH_TUNE, 'bolero', slash=False)))
    # 5 refused meter accepted: the meter table opened to 3/4, the refusal check must fail
    t34 = next(p for p in tunes if re.search(r'^M:3/4', open(p).read(), re.M))
    saved = dict(backing.GENRES_FOR)
    backing.GENRES_FOR[(3, 4)] = ('bolero',)
    try:
        caught['refused meter accepted'] = bool(c_refusal(open(t34).read()))
    finally:
        backing.GENRES_FOR.clear(); backing.GENRES_FOR.update(saved)
    return caught, os.path.basename(p)


SLASH_TUNE = """X:99
M:4/4
L:1/16
Q:1/4=96
V: Vocal clef=treble name="Vocal Melody" snm="Vocal"
K:G
% verse
V: Vocal
"G"G4B4d8|"D/F#"A8F8|"Em"G4E4B,8|"C/G"c8"D7/A"A8|
"""


def c_refusal(text):
    """Empty list when the tune is refused with a message naming its meter; a failure otherwise."""
    sig = re.search(r'^M:(\S+)', text, re.M).group(1)
    try:
        backing.build(text, 'bolero')
        return [f'{sig} accepted']
    except backing.Refused as e:
        return [] if sig in str(e) else [f'refused without naming {sig}: {e}']
    except Exception as e:                                # anything but a clean refusal is a failure
        return [f'{sig} not refused cleanly: {type(e).__name__}']


def main(corpus, outdir):
    os.makedirs(outdir, exist_ok=True)
    rows, allpass = [], True
    for p in sorted(glob.glob(os.path.join(corpus, 'ace_*.abc'))):
        text = open(p).read()
        sig = re.search(r'^M:(\S+)', text, re.M).group(1)
        name = os.path.basename(p)[:-4]
        if sig in ('3/4', '6/8'):
            bad = c_refusal(text)
            rows.append({'tune': name, 'meter': sig, 'refused': not bad, 'pass': not bad, 'failures': bad})
            allpass &= not bad
            continue
        for genre in backing.GENRES_FOR[tuple(map(int, sig.split('/')))]:
            bk, data, checks = run_one(text, genre, os.path.join(outdir, f'{name}_{genre}.mid'))
            ok = all(not v for v in checks.values())
            allpass &= ok
            rows.append({'tune': name, 'meter': sig, 'genre': genre, 'pass': ok, 'tune_bars': bk['tune_bars'],
                         'chords': len(bk['chords']), 'notes': {k: len(v) for k, v in bk['tracks'].items()},
                         'plan': [r[1] for r in bk['plan']], 'n_failures': {k: len(v) for k, v in checks.items()},
                         'failures': {k: v[:5] for k, v in checks.items() if v}})
    caught, mut_tune = mutants(corpus, outdir)
    allpass &= all(caught.values())
    rep = {'renders': sum('genre' in r for r in rows), 'renders_pass': sum(r['pass'] for r in rows if 'genre' in r),
           'refusals': sum('refused' in r for r in rows), 'refusals_pass': sum(r['pass'] for r in rows if 'refused' in r),
           'mutants_caught': caught, 'mutant_tune': mut_tune, 'all_pass': allpass, 'rows': rows}
    json.dump(rep, open(os.path.join(HERE, 'results_backing.json'), 'w'), indent=1)
    print(json.dumps({k: v for k, v in rep.items() if k != 'rows'}, indent=1))
    print(json.dumps([r for r in rows if not r['pass']], indent=1)[:3000])
    return 0 if allpass else 1


if __name__ == '__main__':
    sys.exit(main(sys.argv[1], sys.argv[2]))
