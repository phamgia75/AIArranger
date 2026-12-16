"""P2 synthetic test set: 8-bar songs built from the P3 ground-truth genre templates re-voiced over a chord
progression, written as per-stem MIDI with exact microtiming, plus ground-truth JSON (notes, beats, downbeats,
chords). Audio is rendered with FluidSynth (LGPL, separate program) and the FluidR3_GM soundfont (MIT).
Audio is NOT committed; it is regenerated deterministically. Usage:
  python3 -I make_testset.py OUT_DIR SOUNDFONT.sf2   (set NO_AUDIO=1 to write MIDI + truth only)"""
import json
import os
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'p3-style-pattern'))
import genres  # noqa: E402
import p3  # noqa: E402

SONGS = {
    'bolero': [(9, 'min'), (9, 'min'), (2, 'min'), (2, 'min'), (4, '7'), (4, '7'), (9, 'min'), (9, 'min')],
    'slow_rock': [(7, 'maj'), (4, 'min'), (0, 'maj'), (2, 'maj'), (7, 'maj'), (4, 'min'), (0, 'maj'), (2, '7')],
    'rumba': [(5, 'maj'), (0, '7'), (5, 'maj'), (0, '7'), (10, 'maj'), (5, 'maj'), (0, '7'), (5, 'maj')],
}
PROGRAMS = {'bolero': {'bass': 33, 'chord': 24}, 'slow_rock': {'bass': 33, 'chord': 0}, 'rumba': {'bass': 32, 'chord': 0}}
TEMPO_SCALES = [1.0, 1.15]
# Held-out set: progressions and tempi never looked at while developing (use SET=heldout).
SONGS_HELDOUT = {
    'bolero': [(4, 'min'), (4, 'min'), (9, 'min'), (9, 'min'), (11, '7'), (11, '7'), (4, 'min'), (11, '7')],
    'slow_rock': [(2, 'maj'), (11, 'min'), (7, 'maj'), (9, '7'), (2, 'maj'), (6, 'min'), (7, 'maj'), (9, 'maj')],
    'rumba': [(7, 'min'), (2, '7'), (7, 'min'), (2, '7'), (0, 'min'), (7, 'min'), (2, '7'), (7, 'min')],
}
TEMPO_SCALES_HELDOUT = [0.9, 1.25]
# Held-out #2: made after held-out #1 was looked at; for chord v3 (2026-12-14).
SONGS_HELDOUT2 = {
    'bolero': [(2, 'min'), (2, 'min'), (7, 'min'), (7, 'min'), (9, '7'), (9, '7'), (2, 'min'), (2, 'min')],
    'slow_rock': [(9, 'maj'), (6, 'min'), (2, 'maj'), (4, '7'), (9, 'maj'), (1, 'min'), (2, 'maj'), (4, 'maj')],
    'rumba': [(0, 'min'), (7, '7'), (0, 'min'), (7, '7'), (5, 'min'), (0, 'min'), (7, '7'), (0, 'min')],
}
TEMPO_SCALES_HELDOUT2 = [0.95, 1.1]
# Held-out #3: made after chord v4 and the tempo prior were frozen (commit fd6c76f); keys, progressions and tempi
# not used before. Rootless-7 voicings come from the genre templates as in the other sets.
SONGS_HELDOUT3 = {
    'bolero': [(11, 'min'), (11, 'min'), (4, 'min'), (4, 'min'), (6, '7'), (6, '7'), (11, 'min'), (6, '7')],
    'slow_rock': [(5, 'maj'), (2, 'min'), (10, 'maj'), (0, '7'), (5, 'maj'), (9, 'min'), (10, 'maj'), (0, 'maj')],
    'rumba': [(4, 'min'), (11, '7'), (4, 'min'), (11, '7'), (9, 'min'), (4, 'min'), (11, '7'), (4, 'min')],
}
TEMPO_SCALES_HELDOUT3 = [0.85, 1.2]
# Held-out #4: made after the v5 chord front end was frozen (TREBLE_LO_V5=52, no HPSS); keys, progressions and
# tempi not used before. Judged once.
SONGS_HELDOUT4 = {
    'bolero': [(1, 'min'), (1, 'min'), (6, 'min'), (6, 'min'), (8, '7'), (8, '7'), (1, 'min'), (8, '7')],
    'slow_rock': [(3, 'maj'), (0, 'min'), (8, 'maj'), (10, '7'), (3, 'maj'), (7, 'min'), (8, 'maj'), (10, 'maj')],
    'rumba': [(10, 'min'), (5, '7'), (10, 'min'), (5, '7'), (3, 'min'), (10, 'min'), (5, '7'), (10, 'min')],
}
TEMPO_SCALES_HELDOUT4 = [0.8, 1.05]
# Held-out #5: made after the downbeat choice was frozen (downbeat.py, results_downbeat_dev.json); keys,
# progressions and tempo scales not used before. Judged once for downbeat (and re-reports beat and chord v5).
SONGS_HELDOUT5 = {
    'bolero': [(7, 'min'), (7, 'min'), (0, 'min'), (2, '7'), (7, 'min'), (7, 'min'), (0, 'min'), (2, '7')],
    'slow_rock': [(0, 'maj'), (9, 'min'), (5, 'maj'), (7, '7'), (0, 'maj'), (4, 'min'), (5, 'maj'), (7, 'maj')],
    'rumba': [(2, 'min'), (9, '7'), (2, 'min'), (9, '7'), (7, 'min'), (2, 'min'), (9, '7'), (2, 'min')],
}
TEMPO_SCALES_HELDOUT5 = [0.92, 1.18]
# Held-out #6: made after chord v6 was frozen (harm_s 0.6, half-bar lock, bass_w 0); keys, progressions and tempo
# scales not used before. Judged once for chord v6 (and re-reports beat, downbeat and chord v5).
SONGS_HELDOUT6 = {
    'bolero': [(5, 'min'), (5, 'min'), (10, 'min'), (0, '7'), (5, 'min'), (10, 'min'), (0, '7'), (5, 'min')],
    'slow_rock': [(4, 'maj'), (1, 'min'), (9, 'maj'), (11, '7'), (4, 'maj'), (8, 'min'), (9, 'maj'), (11, 'maj')],
    'rumba': [(9, 'min'), (4, '7'), (9, 'min'), (4, '7'), (2, 'min'), (9, 'min'), (4, '7'), (9, 'min')],
}
TEMPO_SCALES_HELDOUT6 = [0.87, 1.22]
# Held-out #7: made after separation, transcription and the end-to-end pipeline were frozen (results_septrans_dev.json,
# e2e_audio_to_stg.py); keys, progressions and tempo scales not used before. Judged once for all three.
SONGS_HELDOUT7 = {
    'bolero': [(0, 'min'), (0, 'min'), (5, 'min'), (7, '7'), (0, 'min'), (5, 'min'), (7, '7'), (0, 'min')],
    'slow_rock': [(10, 'maj'), (7, 'min'), (3, 'maj'), (5, '7'), (10, 'maj'), (2, 'min'), (3, 'maj'), (5, 'maj')],
    'rumba': [(3, 'maj'), (10, '7'), (3, 'maj'), (10, '7'), (8, 'maj'), (3, 'maj'), (10, '7'), (3, 'maj')],
}
TEMPO_SCALES_HELDOUT7 = [0.93, 1.13]
# Held-out #8: made after the Spleeter addendum was fixed (PHASE2_TEST_DESIGN.md, 2026-12-15); keys, progressions and
# tempo scales not used before. Judged once for Spleeter (and HPSS reported beside it).
SONGS_HELDOUT8 = {
    'bolero': [(2, 'min'), (2, 'min'), (7, 'min'), (9, '7'), (2, 'min'), (7, 'min'), (9, '7'), (2, 'min')],
    'slow_rock': [(4, 'maj'), (1, 'min'), (9, 'maj'), (11, '7'), (4, 'maj'), (8, 'min'), (9, 'maj'), (11, 'maj')],
    'rumba': [(5, 'min'), (0, '7'), (5, 'min'), (0, '7'), (10, 'min'), (5, 'min'), (0, '7'), (5, 'min')],
}
TEMPO_SCALES_HELDOUT8 = [0.89, 1.16]
# Held-out #9: made after Audio-to-Style v2 was frozen on dev (a2s_v2.py, results_a2s_v2_dev.json, 2026-12-16); tonics,
# progressions and tempo scales not used before. Judged once against AUDIO_TO_STYLE_V2_PLAN.md.
SONGS_HELDOUT9 = {
    'bolero': [(8, 'min'), (8, 'min'), (1, 'min'), (3, '7'), (8, 'min'), (1, 'min'), (3, '7'), (8, 'min')],
    'slow_rock': [(6, 'maj'), (3, 'min'), (11, 'maj'), (1, '7'), (6, 'maj'), (10, 'min'), (11, 'maj'), (1, 'maj')],
    'rumba': [(11, 'min'), (6, '7'), (11, 'min'), (6, '7'), (4, 'min'), (11, 'min'), (6, '7'), (11, 'min')],
}
TEMPO_SCALES_HELDOUT9 = [0.91, 1.19]
# Held-out #10: made after Audio-to-Style v3 was frozen on the dev pool (a2s_v2.py with A2S_VERSION=3, timbre_model.json,
# 2026-12-16); tonics, progressions and tempo scales not used before. Judged once against AUDIO_TO_STYLE_V2_PLAN.md.
SONGS_HELDOUT10 = {
    'bolero': [(10, 'min'), (10, 'min'), (3, 'min'), (5, '7'), (10, 'min'), (3, 'min'), (5, '7'), (10, 'min')],
    'slow_rock': [(8, 'maj'), (5, 'min'), (1, 'maj'), (3, '7'), (8, 'maj'), (0, 'min'), (1, 'maj'), (3, 'maj')],
    'rumba': [(6, 'min'), (1, '7'), (6, 'min'), (1, '7'), (11, 'min'), (6, 'min'), (1, '7'), (6, 'min')],
}
TEMPO_SCALES_HELDOUT10 = [0.86, 1.14]
# Held-out #11: made after the v3.1 timbre classifier was frozen (timbre_model.json, 2026-12-16); tonics, progressions
# and tempo scales not used before. Judged once (standard run and 16-bit WAV through a2s_v2.py --audio).
SONGS_HELDOUT11 = {
    'bolero': [(6, 'min'), (6, 'min'), (11, 'min'), (1, '7'), (6, 'min'), (11, 'min'), (1, '7'), (6, 'min')],
    'slow_rock': [(11, 'maj'), (8, 'min'), (4, 'maj'), (6, '7'), (11, 'maj'), (3, 'min'), (4, 'maj'), (6, 'maj')],
    'rumba': [(8, 'min'), (3, '7'), (8, 'min'), (3, '7'), (1, 'min'), (8, 'min'), (3, '7'), (8, 'min')],
}
TEMPO_SCALES_HELDOUT11 = [0.84, 1.23]
if __import__('os').environ.get('SET') == 'heldout11':
    SONGS, TEMPO_SCALES = SONGS_HELDOUT11, TEMPO_SCALES_HELDOUT11
if __import__('os').environ.get('SET') == 'heldout10':
    SONGS, TEMPO_SCALES = SONGS_HELDOUT10, TEMPO_SCALES_HELDOUT10
if __import__('os').environ.get('SET') == 'heldout9':
    SONGS, TEMPO_SCALES = SONGS_HELDOUT9, TEMPO_SCALES_HELDOUT9
if __import__('os').environ.get('SET') == 'heldout8':
    SONGS, TEMPO_SCALES = SONGS_HELDOUT8, TEMPO_SCALES_HELDOUT8
if __import__('os').environ.get('SET') == 'heldout7':
    SONGS, TEMPO_SCALES = SONGS_HELDOUT7, TEMPO_SCALES_HELDOUT7
if __import__('os').environ.get('SET') == 'heldout6':
    SONGS, TEMPO_SCALES = SONGS_HELDOUT6, TEMPO_SCALES_HELDOUT6
if __import__('os').environ.get('SET') == 'heldout5':
    SONGS, TEMPO_SCALES = SONGS_HELDOUT5, TEMPO_SCALES_HELDOUT5
if __import__('os').environ.get('SET') == 'heldout4':
    SONGS, TEMPO_SCALES = SONGS_HELDOUT4, TEMPO_SCALES_HELDOUT4
if __import__('os').environ.get('SET') == 'heldout3':
    SONGS, TEMPO_SCALES = SONGS_HELDOUT3, TEMPO_SCALES_HELDOUT3
if __import__('os').environ.get('SET') == 'heldout2':
    SONGS, TEMPO_SCALES = SONGS_HELDOUT2, TEMPO_SCALES_HELDOUT2
if __import__('os').environ.get('SET') == 'heldout':
    SONGS, TEMPO_SCALES = SONGS_HELDOUT, TEMPO_SCALES_HELDOUT
OUT_PPQ = 960


def song_notes(g, prog, tscale):
    """Absolute-time notes in seconds for one song."""
    qbpm = g['qbpm'] * tscale
    spt = 60.0 / (qbpm * p3.PPQ)
    loop = {'notes': [dict(n) for n in g['template']], 'loop_len': 4 * g['bar'], 'bar_ticks': g['bar']}
    p3.normalize(loop, *g['src'])
    notes = []
    for b, (root, q) in enumerate(prog):
        r = p3.render(loop, root, q)
        for n in r['notes']:
            if n['tick'] // g['bar'] != b % 4:
                continue
            tick = n['tick'] % g['bar'] + b * g['bar']
            on = tick * spt + n['ms'] / 1000.0
            notes.append({'track': n['track'], 'pitch': n['pitch'], 'on': round(on, 6),
                          'off': round(on + n['dur'] * spt, 6), 'vel': n['vel']})
    beat_ticks = (p3.PPQ * 3) // 2 if g['meter'] == '12/8' else p3.PPQ
    beats_per_bar = g['bar'] // beat_ticks
    beats = [round(i * beat_ticks * spt, 6) for i in range(len(prog) * beats_per_bar)]
    downbeats = beats[::beats_per_bar]
    end = len(prog) * g['bar'] * spt
    chords = [{'start': round(b * g['bar'] * spt, 6), 'end': round((b + 1) * g['bar'] * spt, 6),
               'label': p3.NAMES[root] + {'maj': ':maj', 'min': ':min', '7': ':7'}[q]} for b, (root, q) in enumerate(prog)]
    return notes, {'qbpm': qbpm, 'meter': g['meter'], 'beats': beats, 'downbeats': downbeats, 'chords': chords,
                   'duration': end}


def write_midi(path, notes, channel, program, qbpm):
    """Single-track SMF; seconds -> ticks at a constant tempo, PPQ 960 (sub-ms resolution at these tempi)."""
    tps = qbpm * OUT_PPQ / 60.0
    ev = []
    for n in notes:
        ev.append((round(n['on'] * tps), 1, 0x90 | channel, n['pitch'], n['vel']))
        ev.append((round(n['off'] * tps), 0, 0x80 | channel, n['pitch'], 0))
    ev.sort()
    def vlq(x):
        out = [x & 0x7F]
        x >>= 7
        while x:
            out.insert(0, (x & 0x7F) | 0x80)
            x >>= 7
        return bytes(out)
    mpq = round(60_000_000 / qbpm)
    data = vlq(0) + b'\xff\x51\x03' + mpq.to_bytes(3, 'big')
    if channel != 9:
        data += vlq(0) + bytes([0xC0 | channel, program])
    last = 0
    for t, _, st, p, v in ev:
        data += vlq(max(0, t - last)) + bytes([st, p, v])
        last = max(last, t)
    data += vlq(OUT_PPQ) + b'\xff\x2f\x00'
    with open(path, 'wb') as f:
        f.write(b'MThd' + struct.pack('>IHHH', 6, 0, 1, OUT_PPQ) + b'MTrk' + struct.pack('>I', len(data)) + data)


def main(out, sf2):
    os.makedirs(out, exist_ok=True)
    index = []
    for gf in genres.GENRES:
        g = gf()
        for ts in TEMPO_SCALES:
            name = f"{g['name']}_{int(round(g['qbpm'] * ts))}"
            notes, truth = song_notes(g, SONGS[g['name']], ts)
            truth['notes'] = notes
            truth['name'] = name
            with open(os.path.join(out, name + '.json'), 'w') as f:
                json.dump(truth, f, indent=0)
            stems = {}
            for track, ch in (('drum', 9), ('bass', 1), ('chord', 2)):
                mid = os.path.join(out, f'{name}.{track}.mid')
                write_midi(mid, [n for n in notes if n['track'] == track], ch,
                           PROGRAMS[g['name']].get(track, 0), truth['qbpm'])
                stems[track] = mid
            if not os.environ.get('NO_AUDIO'):
                for track, mid in stems.items():
                    subprocess.run(['fluidsynth', '-ni', '-q', '-g', '0.6', '-r', '44100', '-F',
                                    os.path.join(out, f'{name}.{track}.wav'), sf2, mid], check=True,
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            index.append(name)
    with open(os.path.join(out, 'index.json'), 'w') as f:
        json.dump(index, f)
    print('songs', len(index))


if __name__ == '__main__':
    main(sys.argv[1], sys.argv[2])
