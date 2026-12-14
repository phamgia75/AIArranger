"""P3 groundwork: extract a clean, loopable Style pattern from a humanized performance, normalize it to a
reference chord, re-voice it for any target chord, and check loopability / rule compliance / groove.

Research prototype only. Pure Python, no dependencies. Times are in ticks (PPQ 480) plus a per-onset microtiming
offset in milliseconds, so groove can be measured independently of the grid.

Track rules (declared here, tested in run_p3.py):
  DRUM  : never transposed.
  BASS  : each note has a role relative to the chord root: R, 3, 5, 7 or a fixed semitone offset from R
          (e.g. 'R-1' = chromatic approach). Role maps to the target chord's tone; a 7 on a triad becomes R.
          Octave: closest to the reference register, kept inside BASS_RANGE.
  CHORD : chord tones only (R/3/5/7). Same role mapping; voicing kept inside CHORD_RANGE with minimum movement
          from the reference voicing.
The reference chord is C major 7 by convention (the Korg Style convention is to be CONFIRMED in Phase 1; this
prototype does not depend on it being correct, the reference is a parameter).
"""
from statistics import median

PPQ = 480
BASS_RANGE = (28, 55)    # E1..G3
CHORD_RANGE = (52, 79)   # E3..G5
CHORD_PCS = {'maj': {'R': 0, '3': 4, '5': 7}, 'min': {'R': 0, '3': 3, '5': 7},
             '7': {'R': 0, '3': 4, '5': 7, '7': 10}, 'maj7': {'R': 0, '3': 4, '5': 7, '7': 11},
             'm7': {'R': 0, '3': 3, '5': 7, '7': 10},
             # added for P4 lead sheets (role -> declared tone; 6 chords put the 6th on the 7 role, sus on the 3 role)
             'dim': {'R': 0, '3': 3, '5': 6}, 'aug': {'R': 0, '3': 4, '5': 8}, 'sus2': {'R': 0, '3': 2, '5': 7},
             'sus4': {'R': 0, '3': 5, '5': 7}, '6': {'R': 0, '3': 4, '5': 7, '7': 9}, 'm6': {'R': 0, '3': 3, '5': 7, '7': 9},
             'dim7': {'R': 0, '3': 3, '5': 6, '7': 9}, 'm7b5': {'R': 0, '3': 3, '5': 6, '7': 10}}
NAMES = ['C', 'C#', 'D', 'Eb', 'E', 'F', 'F#', 'G', 'Ab', 'A', 'Bb', 'B']


def ms_per_tick(qbpm):
    return 60000.0 / (qbpm * PPQ)


def role_of(pc_interval, quality):
    for role, iv in CHORD_PCS[quality].items():
        if iv == pc_interval:
            return role
    return None


def target_pc(role, root, quality):
    """Declared rule: role -> pitch class on the target chord."""
    if role.startswith('R') and role != 'R':
        return (root + int(role[1:])) % 12          # fixed offset from root (approach / passing tone)
    tones = CHORD_PCS[quality]
    if role not in tones:                            # 7 on a triad -> R
        role = 'R'
    return (root + tones[role]) % 12


def extract_loop(perf, period_bars, bar_ticks, grid, start_bar, n_bars):
    """Quantize-free extraction: cluster onsets of every repetition of the chosen bars by (track, pitch, grid slot),
    keep the median microtiming offset, velocity and duration. Notes are truncated at the loop end (no hung notes)."""
    loop_len = n_bars * bar_ticks
    period = period_bars * bar_ticks
    clusters = {}
    for n in perf:
        pos = n['tick'] % period - start_bar * bar_ticks
        if not (0 <= pos < loop_len):
            continue
        slot = round(pos / grid)
        key = (n['track'], n['pitch'], slot)
        clusters.setdefault(key, []).append(n)
    out = []
    for (track, pitch, slot), ns in sorted(clusters.items(), key=lambda kv: (kv[0][2], kv[0][0], kv[0][1])):
        tick = slot * grid
        dur = int(median(x['dur'] for x in ns))
        dur = min(dur, loop_len - tick - 1)           # loopability: never cross the loop end
        out.append({'track': track, 'pitch': pitch, 'tick': tick, 'dur': max(dur, 1),
                    'ms': median(x['ms'] for x in ns), 'vel': round(median(x['vel'] for x in ns)),
                    'role': ns[0].get('role'), 'n_reps': len(ns)})
    return {'notes': out, 'loop_len': loop_len, 'bar_ticks': bar_ticks}


def normalize(loop, src_root, src_quality):
    """Attach a chord-relative role to every pitched note (the representation stored against the reference)."""
    for n in loop['notes']:
        if n['track'] == 'drum':
            continue
        iv = (n['pitch'] - src_root) % 12
        role = role_of(iv, src_quality)
        if role is None:
            if n['track'] == 'chord':
                raise ValueError(f"non-chord tone in chord track: pitch {n['pitch']}")
            role = 'R' + ('+' if iv < 6 else '-') + str(iv if iv < 6 else 12 - iv)
        n['role'] = role
        n['ref_pitch'] = n['pitch']
    loop['src'] = (src_root, src_quality)
    return loop


def _place(pc, near, lo, hi):
    cands = [p for p in range(lo, hi + 1) if p % 12 == pc]
    return min(cands, key=lambda p: (abs(p - near), p))


def render(loop, root, quality):
    """Re-voice the normalized loop for a target chord. Drums untouched; timing and velocity untouched."""
    src_root = loop['src'][0]
    shift = ((root - src_root + 6) % 12) - 6         # smallest root movement, -6..+5
    out = []
    for n in loop['notes']:
        m = dict(n)
        if n['track'] == 'bass':
            m['pitch'] = _place(target_pc(n['role'], root, quality), n['ref_pitch'] + shift, *BASS_RANGE)
        elif n['track'] == 'chord':
            m['pitch'] = _place(target_pc(n['role'], root, quality), n['ref_pitch'] + shift, *CHORD_RANGE)
        out.append(m)
    return {'notes': out, 'loop_len': loop['loop_len'], 'bar_ticks': loop['bar_ticks'], 'chord': (root, quality)}


# ---------------------------------------------------------------- checks (each returns a list of violations)

def check_loop(loop, source_template, period_bars, start_bar, n_bars, grid):
    """No hung note; per-track wrap inter-onset interval must not exceed the source IOI at the same boundary by
    more than one grid step (i.e. no new gap > 1/16 that the source does not have)."""
    bad = []
    L = loop['loop_len']
    bt = loop['bar_ticks']
    for n in loop['notes']:
        if n['tick'] + n['dur'] >= L:
            bad.append(f"hung note {n['track']} {n['pitch']} at {n['tick']}")
    period = period_bars * bt
    for track in {n['track'] for n in loop['notes']}:
        ons = sorted(n['tick'] for n in loop['notes'] if n['track'] == track)
        wrap_ioi = L - ons[-1] + ons[0]
        src = sorted({n['tick'] for n in source_template if n['track'] == track})
        boundary = ((start_bar + n_bars) * bt) % period
        before = max(t for t in src if t < boundary) if any(t < boundary for t in src) else src[-1] - period
        after = min((t for t in src if t >= boundary), default=src[0] + period)
        src_ioi = after - before
        if wrap_ioi > src_ioi + grid:
            bad.append(f"gap at wrap on {track}: {wrap_ioi} ticks vs source {src_ioi}")
    return bad


def check_rules(rendered, loop):
    bad = []
    root, quality = rendered['chord']
    for n, ref in zip(rendered['notes'], loop['notes']):
        if n['tick'] != ref['tick'] or n['ms'] != ref['ms'] or n['vel'] != ref['vel'] or n['dur'] != ref['dur']:
            bad.append(f"timing/velocity changed by render at {ref['tick']}")
        if n['track'] == 'drum':
            if n['pitch'] != ref['pitch']:
                bad.append(f"drum transposed {ref['pitch']}->{n['pitch']}")
            continue
        lo, hi = BASS_RANGE if n['track'] == 'bass' else CHORD_RANGE
        if not lo <= n['pitch'] <= hi:
            bad.append(f"{n['track']} out of range: {n['pitch']}")
        if n['pitch'] % 12 != target_pc(ref['role'], root, quality):
            bad.append(f"{n['track']} rule broken: role {ref['role']} -> pc {n['pitch'] % 12}")
        if n['track'] == 'chord' and (n['pitch'] - root) % 12 not in CHORD_PCS[quality].values():
            bad.append(f"chord track non-chord tone {n['pitch']}")
        if n['track'] == 'bass' and n['tick'] % rendered.get('bar_ticks', 1) == 0 and ref['role'] == 'R' \
                and n['pitch'] % 12 != root % 12:
            bad.append(f"bass downbeat not root at {n['tick']}")
    return bad


def groove_error(loop, template, period_bars, start_bar, qbpm):
    """Per-onset timing error (ms, grid + microtiming) and velocity correlation vs the ground-truth template."""
    bt = loop['bar_ticks']
    period = period_bars * bt
    want = {}
    for t in template:
        pos = t['tick'] % period - start_bar * bt
        if 0 <= pos < loop['loop_len']:
            want[(t['track'], t['pitch'], pos)] = t
    mpt = ms_per_tick(qbpm)
    errs, va, vb, missing = [], [], [], 0
    for n in loop['notes']:
        t = want.pop((n['track'], n['pitch'], n['tick']), None)
        if t is None:
            missing += 1
            continue
        errs.append(abs(n['ms'] - t['ms']))
        va.append(n['vel'])
        vb.append(t['vel'])
    missing += len(want)
    ma, mb = sum(va) / len(va), sum(vb) / len(vb)
    cov = sum((a - ma) * (b - mb) for a, b in zip(va, vb))
    sa = sum((a - ma) ** 2 for a in va) ** 0.5
    sb = sum((b - mb) ** 2 for b in vb) ** 0.5
    return {'mean_ms': sum(errs) / len(errs), 'max_ms': max(errs), 'vel_corr': cov / (sa * sb) if sa and sb else 0.0,
            'unmatched': missing, 'onsets': len(errs), 'ms_per_tick': mpt}
