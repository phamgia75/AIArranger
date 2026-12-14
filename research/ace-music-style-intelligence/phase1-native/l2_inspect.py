#!/usr/bin/env python3
"""Phase 1 L2: read-only structural inspection of real Pa5X Style files (.STG), run by the Owner on his own Mac.

What it does
  Reads every *.STG / *.stg file under INPUT_DIR (a folder of COPIES; never the Pa5X or its USB drive), parses the
  Root tree (Root / Branch / Leaf nodes, the layout in src/media/panative/root_tree.h), and summarises structure only:
  node paths, XML element / attribute names and short numeric or token values, MIDI event-type counts per track and
  same-pitch overlaps. It then compares that with the tree the repo's writer emits (writer_skeleton.json).

What it never does
  It opens input files read-only ('rb'), follows no symlinks, writes nothing inside INPUT_DIR, sends nothing over the
  network, and records no note data, no audio, no raw leaf bytes, no file names and no Style names. Files are
  identified only by the first 12 hex digits of their SHA-256.

Usage (Python 3.9+, standard library only):
  python3 l2_inspect.py INPUT_DIR [--out OUT_DIR]
  OUT_DIR defaults to results_l2/ next to this script and gets L2_SUMMARY.json and L2_SUMMARY.md.
  python3 l2_inspect.py --skeleton FILE.stg   prints one file's skeleton (used to make writer_skeleton.json).
"""
import argparse
import collections
import hashlib
import json
import os
import re
import struct
import sys
import xml.etree.ElementTree as ET

MAX_FILE = 64 * 1024 * 1024
MAX_DEPTH = 32
MAX_NODES = 65536
MAX_XML = 1024 * 1024
ELEMENTS = ['Intro1', 'Intro2', 'CountIn', 'Var1', 'Var2', 'Var3', 'Var4', 'Fill1', 'Fill2', 'Fill3', 'Fill4',
            'Break', 'End1', 'End2', 'End3']
REDACT_ATTRS = {'name', 'title', 'label', 'author', 'comment', 'text', 'description', 'path', 'file', 'filename'}
TOKEN = re.compile(r'^[A-Za-z0-9_./:+\-]{1,16}$')
HERE = os.path.dirname(os.path.abspath(__file__))


class ParseError(Exception):
    pass


def parse_root(b):
    if len(b) < 11 or b[:7] != b'Root\x00\x01\x00':
        raise ParseError('not a Root tree')
    if struct.unpack('>I', b[7:11])[0] != len(b) - 11:
        raise ParseError('Root length does not match file size')
    count = [0]
    return {'kind': 'Root', 'name': '\x01', 'children': _nodes(b, 11, len(b), 1, count)}


def _nodes(b, o, end, depth, count):
    if depth > MAX_DEPTH:
        raise ParseError('nesting too deep')
    out = []
    while o < end:
        te = b.find(b'\x00', o, end)
        if te < 0:
            raise ParseError('tag not terminated')
        tag = b[o:te].decode('latin-1')
        if tag not in ('Branch', 'Leaf'):
            raise ParseError('unknown node tag %r' % tag[:16])
        ne = b.find(b'\x00', te + 1, end)
        if ne < 0 or end - ne - 1 < 4:
            raise ParseError('name or length missing')
        name = b[te + 1:ne].decode('latin-1')
        ln = struct.unpack('>I', b[ne + 1:ne + 5])[0]
        body = ne + 5
        if ln > end - body:
            raise ParseError('node runs past parent')
        count[0] += 1
        if count[0] > MAX_NODES:
            raise ParseError('too many nodes')
        if tag == 'Leaf':
            out.append({'kind': 'Leaf', 'name': name, 'payload': b[body:body + ln]})
        else:
            out.append({'kind': 'Branch', 'name': name, 'children': _nodes(b, body, body + ln, depth + 1, count)})
        o = body + ln
    return out


def safe_name(n):
    """Node names are Korg format names (Main.ssn, Var1.scn, Drum.pdc ...) except the Style's own name on .stc."""
    stem, dot, ext = n.rpartition('.')
    if not dot:
        stem, ext = n, ''
    if ext.lower() == 'stc':
        return '<style>.stc'
    if not re.fullmatch(r'[A-Za-z0-9_\-]{1,32}', stem):
        return '<text>' + ('.' + ext if ext else '')
    return n


def leaf_kind(p):
    if p[:4] == b'MThd':
        return 'smf'
    s = p[:64].lstrip()
    if s[:1] == b'<':
        return 'xml'
    return 'other'


def xml_summary(p, schema, path):
    if len(p) > MAX_XML:
        schema.setdefault(path, {})['<too large>'] = {}
        return
    try:
        root = ET.fromstring(p.decode('utf-8', 'replace'))
    except ET.ParseError:
        schema.setdefault(path, {})['<unparsable>'] = {}
        return

    def walk(e, prefix):
        ep = prefix + '/' + e.tag
        attrs = schema.setdefault(path, {}).setdefault(ep, {})
        for k, v in e.attrib.items():
            c = attrs.setdefault(k, collections.Counter())
            if k.lower() in REDACT_ATTRS:
                c['<redacted>'] += 1
            elif TOKEN.match(v):
                c[v] += 1
            else:
                c['<text len %d>' % min(len(v), 999)] += 1
        if (e.text or '').strip():
            attrs.setdefault('#text', collections.Counter())['<text>'] += 1
        for ch in e:
            walk(ch, ep)
    walk(root, '')


def vlq(b, o):
    v = 0
    for _ in range(4):
        if o >= len(b):
            raise ParseError('vlq past end')
        c = b[o]
        o += 1
        v = (v << 7) | (c & 0x7f)
        if not c & 0x80:
            return v, o
    raise ParseError('vlq too long')


def smf_summary(p):
    """Counts per track; same-pitch overlap = note-on while the same channel+pitch still sounds."""
    if len(p) < 14 or struct.unpack('>I', p[4:8])[0] != 6:
        raise ParseError('bad MThd')
    fmt, ntr, div = struct.unpack('>HHH', p[8:14])
    o, tracks = 14, []
    for _ in range(ntr):
        if p[o:o + 4] != b'MTrk':
            raise ParseError('bad MTrk')
        ln = struct.unpack('>I', p[o + 4:o + 8])[0]
        t, e = o + 8, o + 8 + ln
        if e > len(p):
            raise ParseError('track past end')
        st = collections.Counter()
        cc, meta, sysex = collections.Counter(), collections.Counter(), collections.Counter()
        chans, sounding = set(), {}
        tick, run, overlaps, unmatched, hanging = 0, None, 0, 0, 0
        while t < e:
            d, t = vlq(p, t)
            tick += d
            s = p[t]
            if s == 0xff:
                mt = p[t + 1]
                ml, t = vlq(p, t + 2)
                meta['%02X' % mt] += 1
                t += ml
                continue
            if s in (0xf0, 0xf7):
                sl, t2 = vlq(p, t + 1)
                body = p[t2:t2 + sl]
                sysex['F0 %s len %d' % (('%02X' % body[0]) if body else '--', sl)] += 1
                t = t2 + sl
                continue
            if s & 0x80:
                run, t = s, t + 1
            elif run is None:
                raise ParseError('running status without status')
            hi, ch = run & 0xf0, run & 0x0f
            n = 1 if hi in (0xc0, 0xd0) else 2
            d1, d2 = p[t], (p[t + 1] if n == 2 else 0)
            t += n
            chans.add(ch + 1)
            key = (ch, d1)
            if hi == 0x90 and d2 > 0:
                st['note'] += 1
                if sounding.get(key, 0) > 0:
                    overlaps += 1
                sounding[key] = sounding.get(key, 0) + 1
            elif hi == 0x80 or (hi == 0x90 and d2 == 0):
                if sounding.get(key, 0) > 0:
                    sounding[key] -= 1
                else:
                    unmatched += 1
            elif hi == 0xb0:
                cc[d1] += 1
            else:
                st[{0xa0: 'polyAT', 0xc0: 'program', 0xd0: 'chanAT', 0xe0: 'pitchBend'}[hi]] += 1
        hanging = sum(v for v in sounding.values() if v > 0)
        tracks.append({'counts': dict(st), 'cc': {str(k): v for k, v in sorted(cc.items())}, 'meta': dict(meta),
                       'sysex': dict(sysex), 'channels': sorted(chans), 'sameKeyOverlaps': overlaps,
                       'unmatchedNoteOff': unmatched, 'hangingNotes': hanging, 'lengthTicks': tick})
        o = e
    return {'format': fmt, 'division': div, 'tracks': tracks}


def skeleton(tree):
    """Sorted list of node paths with kind, as safe names."""
    out = []

    def walk(n, prefix):
        for c in n.get('children', []):
            pth = prefix + '/' + safe_name(c['name'])
            out.append((pth, c['kind'] if c['kind'] == 'Branch' else 'Leaf:' + leaf_kind(c['payload'])))
            walk(c, pth)
    walk(tree, '')
    return sorted(set(out))


def generic(path):
    """Collapse element and track names so paths compare across files: Var1.scn -> <element>.scn."""
    parts = []
    for seg in path.split('/'):
        stem = seg.rsplit('.', 1)[0]
        if seg.endswith('.scn') and stem in ELEMENTS:
            seg = '<element>.scn'
        elif seg.endswith('.pdc'):
            seg = '<track>.pdc'
        parts.append(seg)
    return '/'.join(parts)


def inspect_file(b):
    tree = parse_root(b)
    rec = {'nodes': 0, 'elements': [], 'otherScenes': 0, 'tracksPerElement': {}, 'smf': [], 'smfErrors': 0}
    xml_schema = {}
    leaves = collections.Counter()

    def walk(n, prefix, element):
        for c in n.get('children', []):
            rec['nodes'] += 1
            nm = safe_name(c['name'])
            pth = prefix + '/' + nm
            el = element
            if c['name'].endswith('.scn'):
                stem = c['name'][:-4]
                if stem in ELEMENTS:
                    el = stem
                    rec['elements'].append(stem)
                elif stem != 'SongStyle1':
                    rec['otherScenes'] += 1
            if c['name'].endswith('.pdc') and el:
                rec['tracksPerElement'][el] = rec['tracksPerElement'].get(el, 0) + 1
            if c['kind'] == 'Leaf':
                k = leaf_kind(c['payload'])
                leaves[generic(pth) + ' [' + k + ']'] += 1
                if k == 'xml':
                    xml_summary(c['payload'], xml_schema, generic(pth))
                elif k == 'smf':
                    try:
                        s = smf_summary(c['payload'])
                        s['element'] = el or '-'
                        parent = prefix.rsplit('/', 1)[-1]
                        s['track'] = parent.rsplit('.', 1)[0] if parent.endswith('.pdc') else nm
                        rec['smf'].append(s)
                    except (ParseError, IndexError, struct.error):
                        rec['smfErrors'] += 1
            else:
                walk(c, pth, el)
    walk(tree, '', None)
    return tree, rec, xml_schema, leaves


def merge_schema(into, add):
    for path, els in add.items():
        for ep, attrs in els.items():
            dst = into.setdefault(path, {}).setdefault(ep, {})
            for k, c in attrs.items():
                dst.setdefault(k, collections.Counter()).update(c)


def is_inside(child, parent):
    child, parent = os.path.realpath(child), os.path.realpath(parent)
    return os.path.commonpath([child, parent]) == parent


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('input', help='folder of COPIES of .STG files')
    ap.add_argument('--out', default=os.path.join(HERE, 'results_l2'))
    ap.add_argument('--skeleton', action='store_true', help='print the skeleton of one file and exit')
    a = ap.parse_args()

    if a.skeleton:
        with open(a.input, 'rb') as f:
            t, _, schema, _ = inspect_file(f.read(MAX_FILE + 1))
        json.dump({'paths': sorted({generic(p) + ' ' + k for p, k in skeleton(t)}),
                   'xml': {p: {e: sorted(at) for e, at in els.items()} for p, els in schema.items()}},
                  sys.stdout, indent=1)
        return

    if not os.path.isdir(a.input):
        sys.exit('INPUT_DIR is not a folder: %s' % a.input)
    if is_inside(a.out, a.input):
        sys.exit('refusing: --out is inside INPUT_DIR; this tool writes nothing next to the Style files')

    files = []
    for root, dirs, names in os.walk(a.input, followlinks=False):
        dirs[:] = [d for d in dirs if not os.path.islink(os.path.join(root, d))]
        for n in names:
            fp = os.path.join(root, n)
            if n.lower().endswith('.stg') and os.path.isfile(fp) and not os.path.islink(fp):
                files.append(fp)
    files.sort()
    if not files:
        sys.exit('no .STG files found under %s' % a.input)

    writer = json.load(open(os.path.join(HERE, 'writer_skeleton.json')))
    writer_paths, writer_xml = set(writer['paths']), writer['xml']

    per_file, schema, leaves_all, path_files = [], {}, collections.Counter(), collections.Counter()
    errors = collections.Counter()
    elem_presence, tracks_per = collections.Counter(), collections.Counter()
    smf_tot = collections.Counter()
    cc_tot, meta_tot, sysex_tot, divisions = collections.Counter(), collections.Counter(), collections.Counter(), collections.Counter()
    overlap_tracks, overlap_by_track = 0, collections.Counter()
    for fp in files:
        if os.path.getsize(fp) > MAX_FILE:
            errors['larger than 64 MiB'] += 1
            continue
        with open(fp, 'rb') as f:
            b = f.read()
        fid = hashlib.sha256(b).hexdigest()[:12]
        try:
            tree, rec, sch, lv = inspect_file(b)
        except (ParseError, IndexError, struct.error) as e:
            errors[str(e)[:60]] += 1
            per_file.append({'id': fid, 'bytes': len(b), 'parsed': False, 'error': str(e)[:60]})
            continue
        merge_schema(schema, sch)
        leaves_all.update(lv)
        for p, k in skeleton(tree):
            path_files[generic(p) + ' ' + k] += 1
        for el in set(rec['elements']):
            elem_presence[el] += 1
        for el, n in rec['tracksPerElement'].items():
            tracks_per[n] += 1
        ov = 0
        for s in rec['smf']:
            divisions[s['division']] += 1
            for tr in s['tracks']:
                smf_tot.update(tr['counts'])
                cc_tot.update({int(k): v for k, v in tr['cc'].items()})
                meta_tot.update(tr['meta'])
                sysex_tot.update(tr['sysex'])
                if tr['sameKeyOverlaps']:
                    overlap_tracks += 1
                    overlap_by_track[s['track']] += 1
                    ov += tr['sameKeyOverlaps']
        per_file.append({'id': fid, 'bytes': len(b), 'parsed': True, 'nodes': rec['nodes'],
                         'elements': sorted(set(rec['elements']), key=ELEMENTS.index),
                         'var1': 'Var1' in rec['elements'], 'otherScenes': rec['otherScenes'],
                         'smfLeaves': len(rec['smf']), 'smfErrors': rec['smfErrors'], 'sameKeyOverlaps': ov})

    parsed = [r for r in per_file if r['parsed']]
    not_in_writer = sorted(p for p in path_files if p not in writer_paths)
    writer_only = sorted(p for p in writer_paths if p not in path_files)
    xml_new = {}
    for path, els in schema.items():
        for ep, attrs in els.items():
            known = set(writer_xml.get(path, {}).get(ep, []))
            extra = sorted(k for k in attrs if k not in known)
            if path not in writer_xml or ep not in writer_xml.get(path, {}) or extra:
                xml_new.setdefault(path, {})[ep] = extra if (path in writer_xml and ep in writer_xml[path]) else '<element not emitted by writer>'

    summary = {
        'tool': 'l2_inspect.py', 'files': len(files), 'parsed': len(parsed), 'parseErrors': dict(errors),
        'var1Missing': sum(1 for r in parsed if not r['var1']),
        'elementPresence': {e: elem_presence[e] for e in ELEMENTS},
        'otherScenesFiles': sum(1 for r in parsed if r['otherScenes']),
        'tracksPerElementHistogram': {str(k): v for k, v in sorted(tracks_per.items())},
        'smf': {'divisions': {str(k): v for k, v in divisions.items()}, 'eventCounts': dict(smf_tot),
                'cc': {str(k): v for k, v in sorted(cc_tot.items())}, 'meta': dict(meta_tot), 'sysex': dict(sysex_tot),
                'tracksWithSameKeyOverlap': overlap_tracks, 'sameKeyOverlapByTrack': dict(overlap_by_track),
                'filesWithSameKeyOverlap': sum(1 for r in parsed if r['sameKeyOverlaps'])},
        'pathsSeen': {p: n for p, n in sorted(path_files.items())},
        'pathsNotEmittedByWriter': not_in_writer,
        'writerPathsNotSeen': writer_only,
        'xmlNotEmittedByWriter': xml_new,
        'xmlSchema': {p: {e: {k: dict(c.most_common(12)) for k, c in at.items()} for e, at in els.items()} for p, els in schema.items()},
        'perFile': per_file,
    }
    os.makedirs(a.out, exist_ok=True)
    with open(os.path.join(a.out, 'L2_SUMMARY.json'), 'w') as f:
        json.dump(summary, f, indent=1, sort_keys=False)
    with open(os.path.join(a.out, 'L2_SUMMARY.md'), 'w') as f:
        f.write(markdown(summary))
    print('L2: %d files, %d parsed, Var1 missing in %d, files with same-key overlaps %d, %d paths the writer does not emit'
          % (summary['files'], summary['parsed'], summary['var1Missing'], summary['smf']['filesWithSameKeyOverlap'],
             len(not_in_writer)))
    print('wrote', os.path.join(a.out, 'L2_SUMMARY.json'), 'and L2_SUMMARY.md')


def markdown(s):
    L = ['# Phase 1 L2 summary (real Pa5X files, Owner-run)', '',
         'Structure only: no note data, names or raw bytes. Files are identified by SHA-256 prefix.', '',
         '| Measure | Value |', '|---|---|',
         '| Files / parsed | %d / %d |' % (s['files'], s['parsed']),
         '| Parse errors | %s |' % (json.dumps(s['parseErrors']) if s['parseErrors'] else 'none'),
         '| Var1 missing (check S1) | %d |' % s['var1Missing'],
         '| Files with same-pitch overlap (check S2) | %d |' % s['smf']['filesWithSameKeyOverlap'],
         '| Tracks with same-pitch overlap | %d |' % s['smf']['tracksWithSameKeyOverlap'],
         '| SMF divisions | %s |' % json.dumps(s['smf']['divisions']),
         '| Node paths not emitted by the writer | %d |' % len(s['pathsNotEmittedByWriter']),
         '| XML elements or attributes not emitted by the writer | %d |' % sum(len(v) for v in s['xmlNotEmittedByWriter'].values()),
         '', '## Element presence (files)', '', ', '.join('%s %d' % (e, n) for e, n in s['elementPresence'].items()), '',
         '## Node paths not emitted by the writer', '']
    L += ['- `%s` (%d files)' % (p, s['pathsSeen'][p]) for p in s['pathsNotEmittedByWriter']] or ['- none']
    L += ['', '## XML not emitted by the writer', '']
    for p, els in s['xmlNotEmittedByWriter'].items():
        for e, v in els.items():
            L.append('- `%s` `%s`: %s' % (p, e, v if isinstance(v, str) else ', '.join(v)))
    L += ['', '## MIDI', '', 'Event counts: %s' % json.dumps(s['smf']['eventCounts']),
          '', 'CC numbers: %s' % json.dumps(s['smf']['cc']), '', 'Meta types: %s' % json.dumps(s['smf']['meta']),
          '', 'SysEx (manufacturer, length): %s' % json.dumps(s['smf']['sysex']),
          '', 'Same-pitch overlap by track: %s' % json.dumps(s['smf']['sameKeyOverlapByTrack']), '']
    return '\n'.join(L) + '\n'


if __name__ == '__main__':
    main()
