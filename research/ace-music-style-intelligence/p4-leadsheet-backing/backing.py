"""Lead sheet (ABC) → Style backing, offline MIDI render for research. Not the realtime engine, not product code.

A tune read by the licence-clean ABC converter (P1, ACE layout supported) drives a Style from the P3 generator:
Intro1 (2 bars on the first chord), Var2 for verse bars and Var3 for chorus bars, Fill1 in the last bar before each
section change, End1 (2 bars on the last chord). Every bass and chord-part note is re-voiced for the chord symbol
sounding at its onset (p3 role rules); a slash chord's bass replaces the root in the bass part; no bass or chord-part
note is held across a chord change. Meters without a genre in the first slice are refused.
Usage: backing.py <tune.abc> <genre> <out.mid> [seed]"""
import os, sys
from fractions import Fraction as F
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'p1-abc-to-midi'))
sys.path.insert(0, os.path.join(HERE, '..', 'p3-style-pattern'))
import abc2smf, p3, style_gen as sg

PPQ = 480
GENRES_FOR = {(4, 4): ('bolero', 'rumba'), (12, 8): ('slow_rock',)}
# chord symbol quality (abc2smf.CHORD_Q key) → p3 quality; extensions dropped where declared
QUALITY = {'': 'maj', 'm': 'min', '7': '7', 'maj7': 'maj7', 'M7': 'maj7', 'm7': 'm7', 'dim': 'dim', 'aug': 'aug',
           '+': 'aug', 'sus2': 'sus2', 'sus4': 'sus4', 'sus': 'sus4', '6': '6', 'm6': 'm6', 'dim7': 'dim7',
           'm7b5': 'm7b5', '9': '7', 'add9': 'maj'}
INTRO, VERSE, CHORUS, FILL, END = 0, 4, 5, 7, 12


class Refused(Exception):
    pass


def chord_of(sym):
    """(root pc, p3 quality, slash bass pc or None) for a chord symbol."""
    s = sym.strip()
    base = s.split('/')[0]
    import re
    m = re.match(r'^([A-G][#b]?)(.*)$', base)
    q = m.group(2)
    if q not in QUALITY:
        raise Refused(f'chord symbol {sym!r} has no declared tones')
    root, _, bass = abc2smf.parse_chord_symbol(s)
    return root, QUALITY[q], bass


def plan(song, bar_ticks):
    """List of backing bars: (element index, bar inside element, chord source) and the tune bar count."""
    meter = song['meter']
    length = max(v.t for v in song['voices'])
    nb = length / meter
    if nb.denominator != 1:
        raise Refused(f'tune length {length} is not a whole number of {meter} bars')
    nb = int(nb)
    secs = sorted(song['sections']) or [(F(0), 'verse')]
    label = []
    for i in range(nb):
        t = i * meter
        lab = [n for s, n in secs if s <= t]
        label.append(lab[-1] if lab else secs[0][1])
    bars = [(INTRO, 0, 'first'), (INTRO, 1, 'first')]
    run = 0
    for i in range(nb):
        if i > 0 and label[i] != label[i - 1] or i > 0 and any(s == i * meter for s, _ in secs):
            run = 0
        last_of_section = i + 1 < nb and any(s == (i + 1) * meter for s, _ in secs)
        el = FILL if last_of_section else (CHORUS if label[i] == 'chorus' else VERSE)
        bars.append((el, 0 if el == FILL else run % 2, i))
        run += 1
    bars += [(END, 0, 'last'), (END, 1, 'last')]
    return bars, nb


def build(abc_text, genre, seed=1, slash=True):
    song, _ = abc2smf.convert(abc_text, lyrics='ignore')
    m = tuple(song['sig'])
    if m not in GENRES_FOR:
        raise Refused(f'meter {m[0]}/{m[1]} has no genre in the first slice (4/4: Bolero, Rumba; 12/8: Slow Rock)')
    if genre not in GENRES_FOR[m]:
        raise Refused(f'genre {genre} is not written in {m[0]}/{m[1]}')
    st = sg.generate(genre, seed)
    bt = st['bar']                                          # backing bar in 480-PPQ ticks
    whole = 4 * PPQ                                         # ticks per whole note
    assert bt == int(song['meter'] * whole)
    chords = sorted((int(t * whole), sym) for _, t, sym in song['chords'])
    if not chords:
        raise Refused('tune has no chord symbols')
    bars, nb = plan(song, bt)
    intro = 2 * bt
    changes = sorted({intro + t for t, _ in chords if t > 0} | {intro + nb * bt})

    def chord_at(tick):                                   # tick in the backing timeline
        if tick < intro:
            return chords[0][1]
        if tick >= intro + nb * bt:
            return chords[-1][1]
        cur = chords[0][1]
        for t, sym in chords:
            if intro + t <= tick:
                cur = sym
        return cur

    cache = {}
    out = {'drum': [], 'bass': [], 'chord': []}
    plan_rows = []
    for k, (el, b, src) in enumerate(bars):
        t0 = k * bt
        e = st['elements'][el]
        plan_rows.append([t0, e['name'], b, src])
        for idx, n in enumerate(e['notes']):
            if not (b * bt <= n['tick'] < (b + 1) * bt):
                continue
            on = t0 + n['tick'] - b * bt
            end = on + n['dur']
            end = min(end, t0 + bt)                         # an element bar never rings into the next backing bar
            if n['track'] == 'drum':
                out['drum'].append({'pitch': n['pitch'], 'tick': on, 'end': end, 'vel': n['vel'], 'ms': n['ms']})
                continue
            sym = chord_at(on)
            root, q, bass = chord_of(sym)
            key = (el, root, q)
            if key not in cache:
                cache[key] = p3.render(e, root, q)
            pitch = cache[key]['notes'][idx]['pitch']
            if n['track'] == 'bass' and n['role'] == 'R' and bass is not None and slash:
                shift = ((root - e['src'][0] + 6) % 12) - 6
                pitch = p3._place(bass, n['ref_pitch'] + shift, *p3.BASS_RANGE)
            nxt = [c for c in changes if c > on]
            if nxt:
                end = min(end, nxt[0])                      # no note across a chord change
            out[n['track']].append({'pitch': pitch, 'tick': on, 'end': max(end, on + 1), 'vel': n['vel'], 'ms': n['ms'],
                                    'role': n['role'], 'chord': sym})
    melody = {}
    for v in song['voices']:
        ns, _ = abc2smf.expand_repeats(v)
        melody[v.id] = [{'pitch': n['pitch'], 'tick': intro + int(n['start'] * whole), 'end': intro + int((n['start'] + n['dur']) * whole)}
                        for n in ns]
    return {'genre': genre, 'seed': seed, 'qpm': song['qpm'], 'meter': m, 'bar_ticks': bt, 'intro_ticks': intro,
            'tune_bars': nb, 'plan': plan_rows, 'changes': changes, 'chords': [[intro + t, s] for t, s in chords],
            'melody': melody, 'tracks': out, 'total_ticks': len(bars) * bt}


def write_midi(bk, path):
    """Format-1 SMF, PPQ 480, standard library only (abc2smf's writer helpers). Microtiming folded into ticks."""
    import struct
    tpms = bk['qpm'] * PPQ / 60000.0                      # ticks per millisecond
    num, den = bk['meter']
    meta = [(0, 0, b'\xff\x51\x03' + int(60_000_000 / bk['qpm']).to_bytes(3, 'big')),
            (0, 0, b'\xff\x58\x04' + bytes([num, den.bit_length() - 1, 24, 8]))]
    tracks = [meta]
    ch = 0
    for vid, ns in bk['melody'].items():
        name = f'Melody {vid}'.encode()
        ev = [(0, 0, b'\xff\x03' + abc2smf.vlq(len(name)) + name), (0, 0, bytes([0xC0 | ch, 73 if ch == 0 else 65]))]
        for n in ns:
            ev += [(n['tick'], 1, bytes([0x90 | ch, n['pitch'], 96])), (n['end'], 0, bytes([0x80 | ch, n['pitch'], 0]))]
        tracks.append(ev); ch += 1
    for track, chn, prog in (('bass', 2, 33), ('chord', 3, 24 if bk['genre'] != 'slow_rock' else 0), ('drum', 9, 0)):
        name = track.encode()
        ev = [(0, 0, b'\xff\x03' + abc2smf.vlq(len(name)) + name), (0, 0, bytes([0xC0 | chn, prog]))]
        for n in bk['tracks'][track]:
            on = max(0, n['tick'] + round(n['ms'] * tpms))
            end = max(on + 1, n['end'])
            ev += [(on, 1, bytes([0x90 | chn, n['pitch'], n['vel']])), (end, 0, bytes([0x80 | chn, n['pitch'], 0]))]
        tracks.append(ev)
    data = b'MThd' + struct.pack('>IHHH', 6, 1, len(tracks), PPQ) + b''.join(abc2smf.track(t) for t in tracks)
    open(path, 'wb').write(data)


if __name__ == '__main__':
    bk = build(open(sys.argv[1]).read(), sys.argv[2], int(sys.argv[4]) if len(sys.argv) > 4 else 1)
    write_midi(bk, sys.argv[3])
    print(sys.argv[3], bk['tune_bars'], 'tune bars,', len(bk['plan']), 'backing bars')
