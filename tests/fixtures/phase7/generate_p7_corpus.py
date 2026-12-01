#!/usr/bin/env python3
"""CC0 Phase 7 synthetic corpus: 8 deterministic Yamaha-style .sty fixtures (Dev 4 / Held-Out 4).

Covers RC-01..08 and the SFF1 patterns: 81-byte comma Sdec, 27-byte Ctab + 2-byte Cntt, mid-stream Bank/PC,
disjoint vs overlapping chord masks, Fill In BA, Ending CC11->0 + CC64, Rock Ballad with B passing tones,
melodic Intro/Ending. 100% original; License: CC0 1.0 Universal.   usage: generate_p7_corpus.py OUT_DIR
"""
import struct, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
import generate_p7m1_incident_fixture as g  # helpers only (vlq, events, make_ctb2, make_cseg)

P, BAR = g.PPQN, g.BAR_TICKS
MAJ, MIN = 0x3FFFFFFFF & ~(1 << 8), 1 << 8


def ctab27(src, name, dest, chord_mask=0x3FFFFFFFF, ntr=0, ntt=2):
    b = bytearray(27)
    b[0] = src; b[1:9] = name.encode()[:8].ljust(8, b" "); b[9] = dest; b[10] = 1
    b[11] = 0x0F; b[12] = 0xFF
    for i, sh in enumerate((32, 24, 16, 8, 0)): b[13 + i] = (chord_mask >> sh) & (0x03 if i == 0 else 0xFF)
    b[20] = ntr; b[21] = ntt; b[22] = 11; b[23] = 0; b[24] = 127; b[25] = 1
    return b"Ctab" + struct.pack(">I", 27) + bytes(b)


def cntt2(src, ntt): return b"Cntt" + struct.pack(">I", 2) + bytes([src, ntt])


def drums(ev, t, v):
    for beat in range(4):
        g.add_note(ev, t + beat * P, 200, 9, 42, 70 + v)
    g.add_note(ev, t, 240, 9, 36, 100); g.add_note(ev, t + 2 * P, 240, 9, 36, 96)
    g.add_note(ev, t + P, 240, 9, 38, 92); g.add_note(ev, t + 3 * P, 240, 9, 38, 92 + v)


def fill(ev, t, v):
    for i in range(8): g.add_note(ev, t + i * (P // 2), 120, 9, 38 + (i % 3) * 2, 80 + i * 3)


def main_sec(ev, t, bars, v, o):
    for b in range(bars):
        bt = t + b * BAR; drums(ev, bt, v)
        for i, p in enumerate(o.get("bass", (36, 36, 43, 41))): g.add_note(ev, bt + i * P, P - 100, 10, p + (v - 1) % 2, 84 + v)
        for i, p in enumerate(o.get("acc1", (60, 64, 67, 72))):
            g.add_note(ev, bt + i * P, P - 80, 11, p + (v - 1) * (1 if v % 2 == 0 else 0), 70 + v * 4)
        if v >= 2:
            for p in o.get("acc2", (48, 55, 60)): g.add_note(ev, bt, BAR - 140, 12, p, 66 + v * 3)
        if v >= 3 and o.get("pad", True):
            for p in (52, 59, 64): g.add_note(ev, bt, BAR - 160, 14, p, 60 + v * 4)


def intro_sec(ev, t, bars, i, o):
    g.add_cc(ev, t, 11, 11, 100, order=13)
    mel = o.get("mel", {1: (60, 64, 67, 72), 2: (64, 72, 79, 84), 3: (40, 55, 72, 83)})[i]
    for b in range(bars):
        bt = t + b * BAR
        if i >= 2: drums(ev, bt, i)
        g.add_note(ev, bt, BAR - 120, 10, 36, 80)
        for k in range(4):
            g.add_note(ev, bt + k * P, P - 80, 13, mel[(b + k) % 4], 78); g.add_note(ev, bt + k * P, P - 80, 11, 48 + 4 * k, 66)


def end_sec(ev, t, bars, i, o):
    mel = (76, 81, 84, 79)
    for b in range(bars):
        bt = t + b * BAR; drums(ev, bt, 1)
        g.add_note(ev, bt, BAR - 120, 10, 36 if b < bars - 1 else 24, 78)
        for k in range(4):
            g.add_note(ev, bt + k * P, P - 100, 13 if o.get("mel_end", True) else 11, mel[k] if o.get("mel_end", True) else 60 + k, 74)
    if o.get("fade", True):
        fb = t + (bars - 1) * BAR
        for s, val in enumerate((100, 64, 32, 8, 0)):
            for ch in (10, 11, 13): g.add_cc(ev, fb + s * (P - 120), ch, 11, val, order=18)
    if o.get("cc64", False):
        g.add_cc(ev, t + 1, 11, 64, 127, order=19); g.add_cc(ev, t + bars * BAR - 2, 11, 64, 127, order=19)


def brk(ev, t):
    g.add_note(ev, t, 300, 9, 49, 104); g.add_note(ev, t, P * 2, 10, 36, 90)
    for p in (48, 55, 60): g.add_note(ev, t, P * 2, 11, p, 86)


def build(name, tempo, hdr, voices, casm, o):
    ev = []
    ev += [(0, 0, g.meta_event(0x03, name.encode())), (0, 1, g.meta_event(0x51, (60_000_000 // tempo).to_bytes(3, "big"))),
           (0, 2, g.meta_event(0x58, bytes([4, 2, 24, 8]))), (0, 3, g.marker_event(hdr)), (0, 4, g.marker_event("SInt"))]
    for ch, msb, lsb, pc, vol, pan in voices: g.add_voice(ev, 0, ch, msb, lsb, pc, vol, pan)
    cur = BAR
    plan = [("Intro A", 2, lambda t, b: intro_sec(ev, t, b, 1, o)), ("Intro B", 2, lambda t, b: intro_sec(ev, t, b, 2, o)),
            ("Intro C", 2, lambda t, b: intro_sec(ev, t, b, 3, o))]
    plan += [(f"Main {c}", 4, (lambda v: lambda t, b: main_sec(ev, t, b, v, o))(i + 1)) for i, c in enumerate("ABCD")]
    plan += [(f"Fill In {c}{c}", 1, (lambda v: lambda t, b: fill(ev, t, v))(i + 1)) for i, c in enumerate("ABCD")]
    plan += [("Ending A", 2, lambda t, b: end_sec(ev, t, b, 1, o)), ("Ending B", 2, lambda t, b: end_sec(ev, t, b, 2, o)),
             ("Ending C", 2, lambda t, b: end_sec(ev, t, b, 3, o)), ("Fill In BA", 1, lambda t, b: brk(ev, t))]
    for sn, bars, fn in plan:
        ev.append((cur, 0, g.marker_event(sn))); fn(cur, bars)
        if o.get("midstream") and sn == "Main B":   # mid-stream Bank/PC change (voice swap at bar 3)
            g.add_voice(ev, cur + 2 * BAR, 12, 0, 0, 25, 96, 60)
        cur += bars * BAR
    ev.append((cur, 99, g.meta_event(0x2F, b"")))
    ev.sort(key=lambda e: (e[0], e[1]))
    body = bytearray(); prev = 0
    for tk, _, raw in ev: body += g.vlq(tk - prev) + raw; prev = tk
    return b"MThd" + struct.pack(">IHHH", 6, 0, 1, P) + b"MTrk" + struct.pack(">I", len(body)) + bytes(body) + casm


GM = [(9, 127, 0, 0, 110, 64), (10, 0, 0, 33, 104, 64), (11, 0, 0, 25, 96, 40), (12, 0, 0, 27, 92, 80), (13, 0, 0, 73, 92, 60),
      (14, 0, 0, 48, 90, 64)]


def casm_of(*segs):
    body = b"".join(segs); return b"CASM" + struct.pack(">I", len(body)) + body


def std_ctb(extra=()):
    return [g.make_ctb2(9, "Drums", 9, ntr=0, ntt=0), g.make_ctb2(10, "Bass", 10, ntr=0, ntt=1), g.make_ctb2(11, "Acc1", 11),
            g.make_ctb2(12, "Acc2", 12), g.make_ctb2(13, "Lead", 13), g.make_ctb2(14, "Pad", 14)] + list(extra)


ALL = "Main B,Main C,Main D,Fill In AA,Fill In BB,Fill In CC,Fill In DD,Fill In BA,Break"
assert len(ALL) == 81, len(ALL)
FIXTURES = {
    # ── Dev ──
    "p7c_dev1_pop_81b_sdec": lambda: build("P7C Dev1 Pop", 110, "SFF2", GM,
        casm_of(g.make_cseg("Main A", std_ctb()), g.make_cseg(ALL, std_ctb()), g.make_cseg("Intro A,Intro B,Intro C", std_ctb()),
                g.make_cseg("Ending A,Ending B,Ending C", std_ctb())), {}),
    "p7c_dev2_sff1_ctab27_cntt2": lambda: build("P7C Dev2 SFF1", 100, "SFF1", GM,
        casm_of(g.make_cseg("Main A,Main B,Main C,Main D", [ctab27(9, "Drums", 9, ntr=0, ntt=0), ctab27(10, "Bass", 10, ntt=1), cntt2(10, 0x81),
                                                             ctab27(11, "Acc1", 11), cntt2(11, 2), ctab27(12, "Acc2", 12)]),
                g.make_cseg("Intro A,Intro B,Intro C,Ending A,Ending B,Ending C,Fill In AA,Fill In BB,Fill In CC,Fill In DD,Fill In BA", std_ctb())), {}),
    "p7c_dev3_midstream_disjoint": lambda: build("P7C Dev3 Mid", 96, "SFF2", GM,
        casm_of(g.make_cseg("Main A", std_ctb()), g.make_cseg(ALL, std_ctb([g.make_ctb2(2, "MajPad", 14, chord_mask=MAJ), g.make_ctb2(3, "MinPad", 14, chord_mask=MIN)])),
                g.make_cseg("Intro A,Intro B,Intro C,Ending A,Ending B,Ending C", std_ctb())), {"midstream": True}),
    "p7c_dev4_ending_fade_cc64": lambda: build("P7C Dev4 End", 90, "SFF2", GM,
        casm_of(g.make_cseg("Main A", std_ctb()), g.make_cseg(ALL, std_ctb()), g.make_cseg("Intro A,Intro B,Intro C,Ending A,Ending B,Ending C", std_ctb())),
        {"fade": True, "cc64": True}),
    # ── Held-Out ──
    "p7c_held1_rockballad_bpass": lambda: build("P7C Held1 RockBallad", 70, "SFF2", GM,
        casm_of(g.make_cseg("Main A", std_ctb()), g.make_cseg(ALL, std_ctb()), g.make_cseg("Intro A,Intro B,Intro C,Ending A,Ending B,Ending C", std_ctb())),
        {"acc1": (60, 71, 64, 67), "bass": (36, 35, 33, 31)}),
    "p7c_held2_overlap_masks": lambda: build("P7C Held2 Overlap", 120, "SFF2", GM,
        casm_of(g.make_cseg("Main A", std_ctb()), g.make_cseg(ALL, std_ctb([g.make_ctb2(2, "PadA", 14), g.make_ctb2(3, "PadB", 14)])),
                g.make_cseg("Intro A,Intro B,Intro C,Ending A,Ending B,Ending C", std_ctb())), {}),
    "p7c_held3_melodic_intro_end": lambda: build("P7C Held3 Melodic", 84, "SFF2", GM,
        casm_of(g.make_cseg("Main A", std_ctb()), g.make_cseg(ALL, std_ctb()), g.make_cseg("Intro A,Intro B,Intro C,Ending A,Ending B,Ending C", std_ctb())),
        {"mel": {1: (60, 62, 64, 65), 2: (72, 76, 81, 84), 3: (38, 52, 76, 86)}, "fade": False}),
    "p7c_held4_jazz_swing": lambda: build("P7C Held4 Jazz Swing", 140, "SFF2", GM,
        casm_of(g.make_cseg("Main A", std_ctb()), g.make_cseg(ALL, std_ctb()), g.make_cseg("Intro A,Intro B,Intro C,Ending A,Ending B,Ending C", std_ctb())),
        {"acc1": (60, 64, 67, 71), "acc2": (50, 57, 62, 65), "bass": (36, 38, 40, 41)}),
}

if __name__ == "__main__":
    out = Path(sys.argv[1]); out.mkdir(parents=True, exist_ok=True)
    for k, fn in FIXTURES.items():
        d = fn(); (out / f"{k}.sty").write_bytes(d); print(f"{k}.sty {len(d)} bytes")
