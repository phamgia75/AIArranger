"""In-house ABC (subset) -> Standard MIDI File converter. No third-party dependencies.

Research prototype for AIArranger mission ACE Music & Style Intelligence (P1).
License: same as the AIArranger repository. Not product code.

Supported: X T M L Q K V headers and inline [K:][M:][L:][Q:][V:] fields; notes with ^ ^^ _ __ = accidentals
(bar-scoped), octave marks ' and , ; lengths (2, /2, 3/2, /, //); rests z x (and Z whole-bar rests, Zn);
ties (-); chords [CEG]; chord symbols "C" "Am7" "G/B"; triplets (3 and general (p:q:r; broken rhythm > <;
bar lines | || |] [| and repeats |: :| :: with first/second endings [1 [2 |1 |2; comments %; line continuation.
Not supported (reported as errors, never dropped silently): decorations !...!, grace notes {}, lyrics w:,
multiple-voice overlays &, unsupported K: modes beyond major/minor/church modes, macros.

Output: format-1 SMF, PPQ 480, track 0 = tempo/meter/key meta + chord symbols as text and as a "Chords" track.
"""
import re, sys, struct
from fractions import Fraction as F

PPQ = 480
# Accidental propagation inside a bar: 'octave' = same letter and octave only (our default, ABC 2.1 reading);
# 'pitch' = same letter in every octave (abc2midi's behaviour). Set via convert(..., propagate=...).
PROPAGATE = 'octave'
class ABCError(Exception):
    def __init__(self, msg, line=None, col=None):
        super().__init__(f"line {line}, col {col}: {msg}" if line else msg)
        self.line, self.col = line, col

NOTE_BASE = {'C':0,'D':2,'E':4,'F':5,'G':7,'A':9,'B':11}
SHARP_ORDER = 'FCGDAEB'
MODES = {'':0,'maj':0,'major':0,'ion':0,'m':-3,'min':-3,'minor':-3,'aeo':-3,'mix':-1,'dor':-2,'phr':-4,'lyd':1,'loc':-5}
TONIC_FIFTHS = {'C':0,'G':1,'D':2,'A':3,'E':4,'B':5,'F#':6,'C#':7,'F':-1,'Bb':-2,'Eb':-3,'Ab':-4,'Db':-5,'Gb':-6,'Cb':-7}

def key_signature(k):
    k = k.strip().split()[0] if k.strip() else 'C'
    if k.lower() in ('none','hp'): return {}, 0, 0
    m = re.match(r'^([A-G][#b]?)(.*)$', k)
    if not m: raise ABCError(f"unsupported key {k!r}")
    tonic, mode = m.group(1), m.group(2).lower()[:3] if len(m.group(2))>2 else m.group(2).lower()
    if mode not in MODES: raise ABCError(f"unsupported key mode {k!r}")
    if tonic not in TONIC_FIFTHS: raise ABCError(f"unsupported tonic {k!r}")
    fifths = TONIC_FIFTHS[tonic] + MODES[mode]
    if not -7 <= fifths <= 7: raise ABCError(f"key {k!r} out of range")
    acc = {}
    if fifths > 0:
        for n in SHARP_ORDER[:fifths]: acc[n] = 1
    else:
        for n in SHARP_ORDER[::-1][:-fifths]: acc[n] = -1
    minor = 1 if MODES[mode] == -3 else 0
    return acc, fifths if minor==0 else fifths, minor

def parse_frac(s, default):
    s = s.strip()
    if s == 'C': return F(4,4)
    if s == 'C|': return F(2,2)
    if '/' in s:
        a, b = s.split('/'); return F(int(a), int(b))
    return F(int(s)) if s else default

class Voice:
    def __init__(self, vid):
        self.id = vid; self.notes = []; self.t = F(0); self.bar_start = F(0)
        self.bar_acc = {}; self.ties = {}; self.bars = []  # (start, length, line, token)
        self.bar_meters = []  # meter in force when each bar closed (inline [M:] and M: lines change it)

def parse(text, lyrics='error'):
    hdr = {'M': F(4,4), 'L': None, 'Q': 120, 'K': 'C'}
    meter = F(4,4); unit = None; qpm = 120.0
    voices = {}; order = []; chords = []; errors = []; warnings = []; sections = []
    keyacc, fifths, minor = {}, 0, 0
    cur = None; in_body = False
    lines = text.replace('\\\n', '').split('\n')
    def voice(vid):
        nonlocal cur
        if vid not in voices:
            voices[vid] = Voice(vid); order.append(vid)
        cur = voices[vid]; return cur
    def set_field(f, val, ln):
        nonlocal meter, unit, qpm, keyacc, fifths, minor, in_body
        val = val.strip()
        if f == 'M':
            meter = parse_frac(val, F(4,4))
            hdr['M'] = meter
            v2 = val.strip()                  # the written signature: 4/4 and 2/2 (or 6/8 and 3/4) are not the same meter
            hdr['sig'] = (4, 4) if v2 == 'C' else (2, 2) if v2 == 'C|' else \
                tuple(int(x) for x in v2.split('/')) if re.match(r'^\d+/\d+$', v2) else (meter.numerator, meter.denominator)
        elif f == 'L': unit = parse_frac(val, F(1,8))
        elif f == 'Q':
            m = re.match(r'(?:(\d+/\d+)=)?(\d+)', val)
            if not m: raise ABCError(f"bad Q: {val!r}", ln)
            beat = parse_frac(m.group(1), F(1,4)) if m.group(1) else F(1,4)
            qpm = float(int(m.group(2)) * beat / F(1,4)); hdr['Q'] = qpm
        elif f == 'K':
            keyacc, fifths, minor = key_signature(val.split('clef')[0]); hdr['K'] = val; in_body = True
            hdr['fifths'], hdr['minor'] = fifths, minor
        elif f == 'V':
            voice(val.split()[0] if val else '1')
    i_line = 0
    for ln, raw in enumerate(lines, 1):
        if raw.startswith('%%'):
            warnings.append(f"line {ln}: directive ignored: {raw.strip()[:60]}")
        cm = re.match(r'^%(?!%)\s*([A-Za-z][\w -]*)\s*$', raw)
        if cm and in_body:                  # section comment such as "% verse": kept as a marker, notes unaffected
            sections.append((max([v.t for v in voices.values()] or [F(0)]), cm.group(1).strip().lower()))
        line = raw.split('%', 1)[0].rstrip()
        if not line.strip(): continue
        m = re.match(r'^([A-Za-z]):(.*)$', line)
        if m and not (in_body and m.group(1) in 'ABCDEFGabcdefg' and False):
            f, val = m.group(1), m.group(2)
            if f in 'MLQKV':
                try: set_field(f, val, ln)
                except ABCError as e:
                    if e.line: raise
                    raise ABCError(str(e), ln, 1)
            elif f in 'XTCORSNHZBDGPIwW':
                if f in 'wW':
                    if lyrics == 'ignore': warnings.append(f"line {ln}, col 1: lyrics (w:) ignored")
                    else: errors.append(ABCError("lyrics (w:) not supported", ln, 1))
            else: errors.append(ABCError(f"unsupported field {f}:", ln))
            continue
        if not in_body: raise ABCError("music before K: header", ln, 1)
        if unit is None: unit = F(1,16) if float(meter) < 0.75 else F(1,8)
        if cur is None: voice('1')
        parse_music(line, ln, lambda: cur, voice, lambda: (meter, unit, keyacc), chords, errors, set_field)
    if unit is None: unit = F(1,8)
    return {'meter': meter, 'sig': hdr.get('sig', (4, 4)), 'qpm': hdr['Q'], 'fifths': hdr.get('fifths',0), 'minor': hdr.get('minor',0),
            'voices': [voices[v] for v in order], 'chords': chords, 'errors': errors, 'warnings': warnings,
            'sections': sections}

TOK = re.compile(r'''(?P<cs>"[^"]*")|(?P<inl>\[[A-Za-z]:[^\]]*\])|(?P<bar>:\|\]|:\|:|::|:\||\|:|\|\]|\|\||\[\||\|\[?[12]|\[[12]|\|)
 |(?P<tup>\((\d)(?::(\d)?)?(?::(\d))?)|(?P<chord>\[(?:[\^_=]*[A-Ga-g][',]*[\d/]*-?)+\][\d/]*)
 |(?P<note>[\^_=]{0,2}[A-Ga-g][',]*[\d/]*)|(?P<rest>[zxZ][\d/]*)|(?P<tie>-)|(?P<brk>[<>]+)|(?P<sp>\s+)
 |(?P<deco>![^!]*!|\{[^}]*\}|&)''', re.X)

def length_of(s, unit):
    if not s: return unit
    m = re.match(r'^(\d*)(/*)(\d*)$', s)
    if not m: raise ABCError(f"bad length {s!r}")
    num = int(m.group(1)) if m.group(1) else 1
    if m.group(2):
        den = int(m.group(3)) if m.group(3) else 2 ** len(m.group(2))
    else: den = 1
    if den == 0 or num == 0: raise ABCError(f"bad length {s!r}")
    return unit * F(num, den)

def pitch_of(tok, keyacc, bar_acc):
    m = re.match(r'^([\^_=]{0,2})([A-Ga-g])([\',]*)', tok)
    acc, letter, octs = m.groups()
    up = letter.upper()
    midi = 60 + NOTE_BASE[up] + (12 if letter.islower() else 0) + 12*octs.count("'") - 12*octs.count(',')
    key = (up, midi // 12) if PROPAGATE == 'octave' else up
    if acc:
        a = {'^':1,'^^':2,'_':-1,'__':-2,'=':0}[acc]; bar_acc[key] = a
    elif key in bar_acc: a = bar_acc[key]
    else: a = keyacc.get(up, 0)
    return midi + a, m.end()

def parse_music(line, ln, getcur, voice, ctx, chords, errors, set_field):
    pos = 0; tup = None; brk = None
    while pos < len(line):
        mt = TOK.match(line, pos)
        if not mt: raise ABCError(f"unexpected {line[pos]!r}", ln, pos+1)
        kind = mt.lastgroup; tok = mt.group(0); pos = mt.end()
        v = getcur(); meter, unit, keyacc = ctx()
        if kind == 'sp': continue
        if kind == 'deco': errors.append(ABCError(f"unsupported construct {tok!r}", ln, mt.start()+1)); continue
        if kind == 'inl':
            f, val = tok[1], tok[3:-1]; set_field(f, val, ln); continue
        if kind == 'cs':
            try: parse_chord_symbol(tok[1:-1])
            except ABCError as e: raise ABCError(str(e), ln, mt.start()+1)
            chords.append((v.id, v.t, tok[1:-1])); v.chordsyms = getattr(v,'chordsyms',[]); v.chordsyms.append({'start': v.t, 'sym': tok[1:-1]}); continue
        if kind == 'bar':
            nz = getattr(v, 'pending_z', 0); v.pending_z = 0
            if nz > 1 and v.t - v.bar_start == meter * nz:      # Zn is n whole bars written as one
                for k in range(nz): v.bars.append((v.bar_start + meter * k, meter, ln, tok)); v.bar_meters.append(meter)
            else:
                v.bars.append((v.bar_start, v.t - v.bar_start, ln, tok)); v.bar_meters.append(meter)
            v.bar_start = v.t; v.bar_acc = {}
            v.marks = getattr(v, 'marks', []); v.marks.append((tok, len(v.notes), v.t)); continue
        if kind == 'tie':
            for n in v.last_group:
                n['tie'] = True; v.ties[n['pitch']] = n
            continue
        if kind == 'tup':
            p = int(mt.group(5)); q = mt.group(6); r = mt.group(7)
            q = int(q) if q else ({2:3,3:2,4:3,6:2,8:3}.get(p, 2))
            tup = [F(q, p), int(r) if r else p]; continue
        if kind == 'brk':
            brk = tok; continue
        if kind in ('note','chord','rest'):
            if kind == 'rest':
                if tok[0] == 'Z':
                    n = int(tok[1:] or 1); dur = meter * n; v.pending_z = n
                else: dur = length_of(tok[1:], unit)
                pitches = []
            elif kind == 'note':
                p, e = pitch_of(tok, keyacc, v.bar_acc)
                try: dur = length_of(tok[e:], unit)
                except ABCError as ex: raise ABCError(str(ex), ln, mt.start()+1)
                pitches = [p]
            else:
                inner, outer = tok[1:tok.rindex(']')], tok[tok.rindex(']')+1:]
                pitches = []; d0 = None
                for nm in re.finditer(r"[\^_=]{0,2}[A-Ga-g][',]*([\d/]*)-?", inner):
                    p, e = pitch_of(nm.group(0), keyacc, v.bar_acc); pitches.append(p)
                    if d0 is None: d0 = length_of(nm.group(1), unit)
                dur = d0 * (length_of(outer, F(1)) if outer else 1)
            if tup:
                dur *= tup[0]; tup[1] -= 1
                if tup[1] == 0: tup = None
            if brk:
                k = F(1, 2**len(brk)); prev = v.last_dur_items
                if brk[0] == '>': delta = v.last_dur * (1 - k)
                else: delta = -v.last_dur * (1 - k)
                for n in prev: n['dur'] += delta
                v.t += delta; dur -= delta; brk = None
            group = []
            for p in pitches:
                prevtie = v.ties.pop(p, None)
                if prevtie is not None and prevtie['start'] + prevtie['dur'] == v.t:
                    prevtie['dur'] += dur; prevtie['tie'] = False; group.append(prevtie); continue
                n = {'pitch': p, 'start': v.t, 'dur': dur, 'tie': False}; v.notes.append(n); group.append(n)
            for p, n in list(v.ties.items()): v.ties.pop(p)
            v.last_group = group; v.last_dur = dur; v.last_dur_items = group
            v.t += dur
            if pitches and '-' in tok:
                for n in group: n['tie'] = True
            for n in group:
                if n['tie']: v.ties[n['pitch']] = n
            continue

def expand_repeats(v, items=None):
    """Expand |: :| and first/second endings into a linear list of items (dicts with 'start')."""
    items = v.notes if items is None else items
    marks = getattr(v, 'marks', [])
    if not any(m[0] in (':|', '|:', '::', ':|:', ':|]', '|1', '|2', '[1', '[2', '|[1', '|[2') for m in marks):
        return items, v.t
    # Build segments between marks by time
    times = [(m[2], m[0]) for m in marks]
    out = []; t_out = F(0)
    def copy_span(a, b):
        nonlocal t_out
        for n in items:
            if a <= n['start'] < b:
                out.append({**n, 'start': n['start'] - a + t_out})
        t_out += b - a
    start = F(0); i = 0; ending1 = None
    while i < len(times):
        t, tok = times[i]
        if tok in ('|:', '[|'): start = t
        elif tok in ('|1', '[1', '|[1'): ending1 = t
        elif tok in (':|', ':|]', ':|:', '::'):
            if ending1 is not None:
                copy_span(start, t)            # body + ending 1
                copy_span(start, ending1)      # body again; ending 2 follows
                ending1 = None
                # skip to second ending marker
                j = i + 1
                while j < len(times) and times[j][1] not in ('|2', '[2', '|[2'): j += 1
                start = times[j][0] if j < len(times) else t
                i = j + 1 if j < len(times) else i + 1
                continue
            copy_span(start, t); copy_span(start, t); start = t
        i += 1
    copy_span(start, v.t)
    return out, t_out

def vlq(n):
    b = [n & 0x7F]; n >>= 7
    while n: b.append((n & 0x7F) | 0x80); n >>= 7
    return bytes(reversed(b))

def track(events):
    events.sort(key=lambda e: (e[0], e[1]))
    out = b''; last = 0
    for t, _, data in events:
        out += vlq(t - last) + data; last = t
    out += b'\x00\xff\x2f\x00'
    return b'MTrk' + struct.pack('>I', len(out)) + out

def ticks(x): 
    v = x * 4 * PPQ
    if v.denominator != 1: raise ABCError(f"duration {x} not representable at PPQ {PPQ}")
    return int(v)

CHORD_Q = {'':[0,4,7],'m':[0,3,7],'7':[0,4,7,10],'maj7':[0,4,7,11],'m7':[0,3,7,10],'dim':[0,3,6],'aug':[0,4,8],
           '+':[0,4,8],'sus2':[0,2,7],'sus4':[0,5,7],'sus':[0,5,7],'6':[0,4,7,9],'m6':[0,3,7,9],'9':[0,4,7,10,14],
           'dim7':[0,3,6,9],'m7b5':[0,3,6,10],'add9':[0,4,7,14],'M7':[0,4,7,11]}
def parse_chord_symbol(s):
    m = re.match(r'^([A-G])([#b]?)([^/]*)(?:/([A-G][#b]?))?$', s.strip())
    if not m or m.group(3) not in CHORD_Q: raise ABCError(f"unsupported chord symbol {s!r}")
    root = (NOTE_BASE[m.group(1)] + {'#':1,'b':-1,'':0}[m.group(2)]) % 12
    bass = None
    if m.group(4):
        b = m.group(4); bass = (NOTE_BASE[b[0]] + {'#':1,'b':-1}.get(b[1:], 0)) % 12
    return root, CHORD_Q[m.group(3)], bass

def to_smf(song, expand=True):
    num, den = song['sig']
    meta = [(0, 0, b'\xff\x51\x03' + int(60_000_000 / song['qpm']).to_bytes(3, 'big')),
            (0, 0, b'\xff\x58\x04' + bytes([num, den.bit_length()-1, 24, 8])),
            (0, 0, b'\xff\x59\x02' + struct.pack('>bB', song['fifths'], song['minor']))]
    tracks = [meta]
    for ch, v in enumerate(song['voices']):
        notes, _ = expand_repeats(v) if expand else (v.notes, v.t)
        name = f"Voice {v.id}".encode()
        ev = [(0, 0, b'\xff\x03' + vlq(len(name)) + name)]
        for n in notes:
            s, e = ticks(n['start']), ticks(n['start'] + n['dur'])
            ev.append((s, 1, bytes([0x90 | ch, n['pitch'], 80])))
            ev.append((e, 0, bytes([0x80 | ch, n['pitch'], 0])))
        tracks.append(ev)
    times = []; end = F(0)
    for v in song['voices']:
        cs = getattr(v, 'chordsyms', [])
        lin, vend = expand_repeats(v, cs) if expand else (cs, v.t)
        times += [(v.id, c['start'], c['sym']) for c in lin]; end = max(end, vend)
    times.sort(key=lambda c: c[1])
    if times:
        ev = [(0, 0, b'\xff\x03\x06Chords')]
        for i, (_, t, sym) in enumerate(times):
            root, ivs, bass = parse_chord_symbol(sym)
            t1 = times[i+1][1] if i+1 < len(times) else end
            txt = sym.encode(); ev.append((ticks(t), 0, b'\xff\x01' + vlq(len(txt)) + txt))
            ps = [48 + root + iv for iv in ivs] + ([36 + bass] if bass is not None else [36 + root])
            for p in ps:
                ev.append((ticks(t), 1, bytes([0x9F, p, 64]))); ev.append((ticks(t1), 0, bytes([0x8F, p, 0])))
        tracks.append(ev)
    return b'MThd' + struct.pack('>IHHH', 6, 1, len(tracks), PPQ) + b''.join(track(t) for t in tracks)

def bar_check(song):
    """Return list of (voice, line, start, length) for bars whose length != the meter in force for that bar (an inline
    [M:] or M: line changes it; pickup bar 1 and final bar exempt). Until 2026-12-15 every bar was compared with the
    last meter read, so a tune with meter changes was flagged wrongly (found on ACE output, local-ace E-25)."""
    bad = []
    for v in song['voices']:
        bars = [(b, m) for b, m in zip(v.bars, v.bar_meters) if b[1] > 0]
        for i, ((s, L, ln, tok), m) in enumerate(bars):
            if L != m and i != 0 and i != len(bars)-1: bad.append((v.id, ln, s, L))
    return bad

def convert(text, expand=True, propagate='octave', lyrics='error'):
    """lyrics='ignore' skips w:/W: lines with a located warning (lyric text is never kept); default is an error."""
    global PROPAGATE
    PROPAGATE = propagate
    song = parse(text, lyrics)
    for (_, _, sym) in song['chords']: parse_chord_symbol(sym)
    if song['errors']: raise song['errors'][0]
    return song, to_smf(song, expand)

if __name__ == '__main__':
    src, dst = sys.argv[1], sys.argv[2]
    try:
        song, data = convert(open(src).read())
    except ABCError as e:
        print(f"ERROR {src}: {e}", file=sys.stderr); sys.exit(2)
    open(dst, 'wb').write(data)
    bad = bar_check(song)
    for w in song['warnings']: print(f"WARNING {src}: {w}", file=sys.stderr)
    print(f"ok voices={len(song['voices'])} chords={len(song['chords'])} bad_bars={len(bad)} warnings={len(song['warnings'])}")
