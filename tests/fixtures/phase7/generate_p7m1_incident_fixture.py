#!/usr/bin/env python3
"""
CC0 Synthetic Incident Reproduction Fixture Generator (Phase 7 P7-M1).

Generates `corpus/p7m1_synthetic_rockballad_incident.sty` — a 100% original,
zero-copyright, deterministic Yamaha SFF2-format synthetic Rock Ballad style
designed specifically to reproduce every code-confirmed failure mechanism
found in the Phase 7 P7-M1 forensic audit of AIArranger baseline c8d960fe:

  1. Yamaha Panel/S.Art/MegaVoice MSB=8 banks on Guitar tracks (`StGt`,
     `StGt FX`, `DsGt 5th`, `NyGt`, `60sCl`) with non-GM PCs (1, 5, 90)
     triggering Signal 1g GM-PC taxonomy collapse -> Piano / EP / Pad at
     score 95 (`EXACT`) + MegaVoice sanitizer family veto.
  2. Multi-section SFF2 CASM `CSEG` headers:
     - >64-byte comma-separated `Sdec` ("Main A,Main B,Main C,Main D,Fill In AA,Fill In BB,Fill In CC,Fill In DD" = 71 bytes) exercising `sff1_reader.cpp:702` `sub_size <= 64` silent drop.
     - Comma-separated `Sdec` ("Intro A,Intro B,Intro C" and "Ending A,Ending B,Ending C,Fill In BA") exercising `sff1_mapper.cpp:470` exact-string mismatch.
     - Single-name `Sdec` ("Main A") populating global `chanConfig` first-wins fallback.
  3. Simultaneous incompatible channel merging onto the same Korg destination
     channel (`StGt` ch 11 + `StGt FX` ch 1 -> `dest=11`) with differing tick-0
     `CC7`/`CC11` values + overlapping same-pitch notes, plus a channel routed
     to `dest=3` (`< 8`) exercising silent `kDropChannel`.
  4. `SInt` initializing Bank/PC/CC7/CC10 WITHOUT `CC11`, combined with:
     - `Intro A/B/C` carrying local tick-0 `CC7`/`CC11` (colliding with `SInt`
       copy in `sff1_mapper.cpp:440-446`).
     - `Ending A` fading `CC11` down to `0` before subsequent elements
       (`Ending B`, `Ending C`, `Fill In BA`) in sequential Format-0 SMF export.
     - `Main B` fading `CC11` down to `40` (above `< 32` guard) on an
       accompaniment track.
  5. Melodic `Intro B/C` and `Ending B/C` phrases extending above `G5 (79)`
     and below `F#2 (42)` to reproduce unconditional register clamping & LIL
     mud lift on melodic sections in Mode A.
  6. Rock Ballad descending bass (`C-B-A-G`, including low `< 28` notes) and
     passing `B` tone in `Acc1` + low orchestral strings (`36..39`) to reproduce
     Mode B genre-blind `jazz_cv_melody_split`, note-count explosion, `bass_register_guard`,
     and `register_out_of_idiom_notes` inflation.

License: CC0 1.0 Universal (Public Domain Dedication).
"""

import argparse
import os
import struct
from pathlib import Path
from typing import List, Tuple

PPQN = 1920
BAR_TICKS = PPQN * 4  # 7680 ticks per 4/4 bar
TEMPO_US = 857143     # 70 BPM


def vlq(value: int) -> bytes:
    if value < 0:
        raise ValueError(f"Negative VLQ: {value}")
    out = [value & 0x7F]
    value >>= 7
    while value:
        out.append((value & 0x7F) | 0x80)
        value >>= 7
    out.reverse()
    return bytes(out)


def meta_event(meta_type: int, payload: bytes) -> bytes:
    return bytes([0xFF, meta_type]) + vlq(len(payload)) + payload


def marker_event(name: str) -> bytes:
    return meta_event(0x06, name.encode("ascii"))


def cc_event(ch: int, cc: int, val: int) -> bytes:
    return bytes([0xB0 | (ch & 0x0F), cc & 0x7F, val & 0x7F])


def pc_event(ch: int, pc: int) -> bytes:
    return bytes([0xC0 | (ch & 0x0F), pc & 0x7F])


def note_on(ch: int, pitch: int, vel: int) -> bytes:
    return bytes([0x90 | (ch & 0x0F), pitch & 0x7F, vel & 0x7F])


def note_off(ch: int, pitch: int) -> bytes:
    return bytes([0x80 | (ch & 0x0F), pitch & 0x7F, 0])


def add_note(events: List[Tuple[int, int, bytes]], tick: int, dur: int,
             ch: int, pitch: int, vel: int) -> None:
    events.append((tick, 30, note_on(ch, pitch, vel)))
    events.append((tick + dur, 20, note_off(ch, pitch)))


def add_cc(events: List[Tuple[int, int, bytes]], tick: int, ch: int,
           cc: int, val: int, order: int = 15) -> None:
    events.append((tick, order, cc_event(ch, cc, val)))


def add_voice(events: List[Tuple[int, int, bytes]], tick: int, ch: int,
              msb: int, lsb: int, pc: int, vol: int, pan: int,
              expr: int = -1, order: int = 10) -> None:
    events.append((tick, order, cc_event(ch, 0, msb)))
    events.append((tick, order + 1, cc_event(ch, 32, lsb)))
    events.append((tick, order + 2, pc_event(ch, pc)))
    events.append((tick, order + 3, cc_event(ch, 7, vol)))
    events.append((tick, order + 4, cc_event(ch, 10, pan)))
    if expr >= 0:
        events.append((tick, order + 5, cc_event(ch, 11, expr)))


def make_ctb2(src_ch: int, name: str, dest_ch: int,
              chord_mask: int = 0x03FFFFFFFF,
              note_mask: int = 0x0FFF,
              src_root: int = 0, src_type: int = 0,
              ntr: int = 0, ntt: int = 2,
              high_key: int = 0x0B, note_lo: int = 0, note_hi: int = 127,
              rtr: int = 1) -> bytes:
    """Build a 47-byte Yamaha SFF2 Ctb2 sub-chunk payload."""
    buf = bytearray(47)
    buf[0] = src_ch & 0x0F
    name_bytes = name.encode("ascii")[:8].ljust(8, b" ")
    buf[1:9] = name_bytes
    buf[9] = dest_ch & 0x0F
    buf[10] = 0x01  # editable
    buf[11] = (note_mask >> 8) & 0x0F
    buf[12] = note_mask & 0xFF
    buf[13] = (chord_mask >> 32) & 0x03
    buf[14] = (chord_mask >> 24) & 0xFF
    buf[15] = (chord_mask >> 16) & 0xFF
    buf[16] = (chord_mask >> 8) & 0xFF
    buf[17] = chord_mask & 0xFF
    buf[18] = src_root & 0x7F
    buf[19] = src_type & 0x7F
    buf[20] = 0    # low zone unused
    buf[21] = 127  # high zone unused
    # Middle zone [28..33]: NTR, NTT, HighKey, NoteLo, NoteHi, RTR
    buf[28] = ntr & 0xFF
    buf[29] = ntt & 0xFF
    buf[30] = high_key & 0x7F
    buf[31] = note_lo & 0x7F
    buf[32] = note_hi & 0x7F
    buf[33] = rtr & 0xFF
    return b"Ctb2" + struct.pack(">I", len(buf)) + bytes(buf)


def make_cseg(sdec_text: str, ctb2_blocks: List[bytes]) -> bytes:
    sdec_payload = sdec_text.encode("ascii")
    sdec = b"Sdec" + struct.pack(">I", len(sdec_payload)) + sdec_payload
    body = sdec + b"".join(ctb2_blocks)
    return b"CSEG" + struct.pack(">I", len(body)) + body


def build_casm_chunk() -> bytes:
    # Shared Ctb2 definitions for our Rock Ballad channels:
    #   Ch 8  -> Perc (dest 8)
    #   Ch 9  -> Drums (dest 9)
    #   Ch 10 -> Bass (dest 10)
    #   Ch 11 -> StGt (dest 11 / Acc1)
    #   Ch 1  -> StGt FX (dest 11 / Acc1 — merged with StGt!)
    #   Ch 12 -> DsGt 5th (dest 12 / Acc2)
    #   Ch 13 -> NyGt (dest 13 / Acc3)
    #   Ch 14 -> 60sCl (dest 14 / Acc4)
    #   Ch 15 -> OrchStr (dest 15 / Acc5)
    #   Ch 2  -> CondPad (dest 15 / Acc5 — minor-only chord_mute_mask -> CV split)
    #   Ch 3  -> SubLead (dest 3 < 8 -> silent kDropChannel!)
    MINOR_MASK = 0x0000010000  # non-major conditional mask to exercise CV split

    def standard_blocks(melodic_bypass: bool = False) -> List[bytes]:
        ntr = 2 if melodic_bypass else 0
        ntt = 0 if melodic_bypass else 2
        return [
            make_ctb2(9,  "Drums",    9,  ntr=0, ntt=0),
            make_ctb2(8,  "Perc",     8,  ntr=0, ntt=0),
            make_ctb2(10, "Bass",     10, ntr=ntr, ntt=1),
            make_ctb2(11, "StGt",     11, ntr=ntr, ntt=ntt),
            make_ctb2(1,  "StGt FX",  11, ntr=ntr, ntt=ntt),
            make_ctb2(12, "DsGt 5th", 12, ntr=ntr, ntt=ntt),
            make_ctb2(13, "NyGt",     13, ntr=ntr, ntt=ntt),
            make_ctb2(14, "60sCl",    14, ntr=ntr, ntt=ntt),
            make_ctb2(15, "OrchStr",  15, ntr=ntr, ntt=ntt),
            make_ctb2(2,  "CondPad",  15, chord_mask=MINOR_MASK, ntr=ntr, ntt=ntt),
            make_ctb2(3,  "SubLead",  3,  ntr=ntr, ntt=ntt),
        ]

    # CSEG #1: >64-byte multi-section Sdec (71 bytes) -> triggers sff1_reader.cpp:702 drop!
    long_sdec = "Main A,Main B,Main C,Main D,Fill In AA,Fill In BB,Fill In CC,Fill In DD"
    assert len(long_sdec) == 71

    # CSEG #2: Comma-separated Intro Sdec (23 bytes <= 64) -> triggers sff1_mapper.cpp:470 mismatch!
    intro_sdec = "Intro A,Intro B,Intro C"

    # CSEG #3: Comma-separated Ending/Break Sdec (37 bytes <= 64) -> triggers mismatch!
    ending_sdec = "Ending A,Ending B,Ending C,Fill In BA"

    # CSEG #4: Single-name Main A Sdec so global chanConfig gets populated
    # (and demonstrates first-wins fallback overriding Intro melodic bypass).
    casm_body = (
        make_cseg(long_sdec, standard_blocks(melodic_bypass=False))
        + make_cseg("Main A", standard_blocks(melodic_bypass=False))
        + make_cseg(intro_sdec, standard_blocks(melodic_bypass=True))
        + make_cseg(ending_sdec, standard_blocks(melodic_bypass=True))
    )
    return b"CASM" + struct.pack(">I", len(casm_body)) + casm_body


def populate_drum_bar(events: List[Tuple[int, int, bytes]], bar_start: int,
                      energy: int) -> None:
    """Simple 4/4 ballad drum & percussion pattern scaled by energy (1..4)."""
    # Kick on 1 & 3 (extra syncopation on higher energy), Snare on 2 & 4
    add_note(events, bar_start, 240, 9, 36, 82 + energy * 6)
    add_note(events, bar_start + PPQN, 240, 9, 38, 76 + energy * 7)
    add_note(events, bar_start + PPQN * 2, 240, 9, 36, 80 + energy * 6)
    if energy >= 2:
        add_note(events, bar_start + PPQN * 2 + PPQN // 2, 200, 9, 36, 74 + energy * 5)
    add_note(events, bar_start + PPQN * 3, 240, 9, 38, 78 + energy * 7)
    # Hi-hat / ride eighth notes
    hat = 51 if energy >= 3 else 42
    for step in range(8):
        add_note(events, bar_start + step * (PPQN // 2), 180, 9, hat, 58 + energy * 6)
    # Shaker / tambourine on Perc ch 8
    for step in range(4):
        add_note(events, bar_start + step * PPQN + PPQN // 2, 160, 8, 54 if energy >= 3 else 70, 52 + energy * 5)


def populate_fill_bar(events: List[Tuple[int, int, bytes]], bar_start: int,
                      intensity: int) -> None:
    """Distinct 1-bar fill with tom cascade and crash."""
    toms = [48, 47, 45, 43, 41]
    for i in range(8):
        pitch = toms[min(i // 2, len(toms) - 1)] if i >= 4 else 38
        add_note(events, bar_start + i * (PPQN // 2), 200, 9, pitch, 72 + intensity * 6 + i * 2)
    add_note(events, bar_start, 360, 9, 36, 95)
    add_note(events, bar_start + PPQN * 3 + PPQN // 2, 240, 9, 49, 92 + intensity * 5)
    # Bass pickup into next section
    add_note(events, bar_start, PPQN * 2, 10, 36, 84)
    add_note(events, bar_start + PPQN * 2, PPQN, 10, 31, 86)
    add_note(events, bar_start + PPQN * 3, PPQN - 60, 10, 35, 88)
    # Clean guitar swell
    add_note(events, bar_start, PPQN * 3, 14, 60, 74)
    add_note(events, bar_start + PPQN * 2, PPQN * 2 - 60, 14, 67, 78)


def populate_main_section(events: List[Tuple[int, int, bytes]], start: int,
                          bars: int, var_idx: int) -> None:
    """
    Generate distinctly orchestrated Main A..D (var_idx 1..4) in C major.
    Includes:
      - Rock Ballad descending bass (C-B-A-G + low notes < 28 on Main C/D)
      - MegaVoice bass high-vel fret noise (vel 124)
      - StGt (ch 11) + StGt FX (ch 1) merged onto dest=11 with differing tick-0 CC7/CC11
        and overlapping same-pitch notes + high articulation triggers (>=96)
      - DsGt 5th (ch 12) power chords on Main C/D
      - NyGt (ch 13) arpeggios spanning 36..82 (triggers 36..39 out-of-idiom & >79 clamp)
      - 60sCl (ch 14) chordal picking including B passing tone (pc 11 -> triggers jazz_cv_melody_split!)
      - OrchStr (ch 15) lush pad with low cello 36..39 + high violin 81..84
      - CondPad (ch 2) minor-only conditional pad
      - SubLead (ch 3) routed to dest=3 (<8 -> silently dropped!)
    """
    # Section tick-0 CCs with deliberate difference between ch 11 (StGt) & ch 1 (StGt FX)
    add_cc(events, start, 11, 7, 104, order=12)
    add_cc(events, start, 11, 11, 110, order=13)
    add_cc(events, start, 1, 7, 72, order=14)
    add_cc(events, start, 1, 11, 88, order=15)
    add_cc(events, start, 12, 7, 98, order=12)
    add_cc(events, start, 13, 7, 96, order=12)
    add_cc(events, start, 14, 7, 92, order=12)
    add_cc(events, start, 15, 7, 94, order=12)

    # Descending rock ballad bass line per bar (triggers walking-bass heuristic!)
    bass_lines = {
        1: [36, 35, 33, 31],          # C2, B1, A1, G1
        2: [36, 35, 33, 31],
        3: [36, 26, 24, 31],          # includes D1(26), C1(24) < 28 -> bass_register_guard
        4: [24, 26, 28, 31],          # low pedal bass < 28
    }

    for b in range(bars):
        bt = start + b * BAR_TICKS
        populate_drum_bar(events, bt, var_idx)

        # Bass (ch 10)
        line = bass_lines[var_idx]
        for beat in range(4):
            pitch = line[(b + beat) % 4]
            add_note(events, bt + beat * PPQN, PPQN - 120, 10, pitch, 82 + var_idx * 4)
        # MegaVoice bass fret-noise trigger (vel 124, high pitch 98)
        add_note(events, bt + PPQN * 3 + PPQN // 2, 120, 10, 98, 124)

        # StGt (ch 11) — arpeggio + overlapping same-pitch + high MegaVoice FX note (102)
        stgt_arp = [48, 55, 60, 64, 67, 71, 72, 67]  # includes B4 (71) -> pc 11!
        for i, p in enumerate(stgt_arp):
            # Intentional overlap on repeating pitch 67 (dur > step)
            dur = PPQN if p == 67 else PPQN // 2 - 40
            add_note(events, bt + i * (PPQN // 2), dur, 11, p, 72 + var_idx * 5)
        add_note(events, bt + PPQN * 3 + 240, 160, 11, 102, 122)  # guitar fret noise trigger

        # StGt FX (ch 1) — harmonic slide & strum merged onto same dest=11
        add_note(events, bt, PPQN * 2, 1, 60, 66)
        add_note(events, bt + PPQN * 2, PPQN * 2 - 120, 1, 67, 68)
        add_note(events, bt + PPQN, 200, 1, 104, 120)

        # DsGt 5th (ch 12) — active in Main B/C/D (power chords)
        if var_idx >= 2:
            for beat in (0, 2):
                add_note(events, bt + beat * PPQN, PPQN * 2 - 120, 12, 48, 80 + var_idx * 5)
                add_note(events, bt + beat * PPQN, PPQN * 2 - 120, 12, 55, 78 + var_idx * 5)
                if var_idx >= 3:
                    add_note(events, bt + beat * PPQN, PPQN * 2 - 120, 12, 60, 76 + var_idx * 4)

        # NyGt (ch 13) — wide acoustic arpeggio including low 36, 38 and high 81
        ny_notes = [36, 48, 52, 55, 64, 72, 76, 81]
        for i, p in enumerate(ny_notes):
            add_note(events, bt + i * (PPQN // 2), PPQN // 2 - 60, 13, p, 68 + var_idx * 4)

        # 60sCl (ch 14) — clean guitar ballad chords with B passing tone
        for p in (52, 55, 60, 71):
            add_note(events, bt, PPQN * 2 - 80, 14, p, 64 + var_idx * 4)
        for p in (55, 60, 64, 72):
            add_note(events, bt + PPQN * 2, PPQN * 2 - 80, 14, p, 66 + var_idx * 4)

        # OrchStr (ch 15) — orchestral strings pad with low cello 36, 38 and high violin 82, 84
        if var_idx >= 2:
            for p in (36, 38, 60, 64, 67, 82, 84):
                add_note(events, bt, BAR_TICKS - 120, 15, p, 62 + var_idx * 5)

        # CondPad (ch 2) — minor-only conditional pad routed to dest=15 (Main D only,
        # leaving Main A/B/C CV1-only so Mode B jazz_cv_melody_split triggers on them!)
        if var_idx == 4:
            for p in (57, 60, 64, 69):
                add_note(events, bt, BAR_TICKS - 160, 2, p, 64)

        # SubLead (ch 3) — routed to dest=3 (< 8 -> dropped silently!)
        add_note(events, bt, PPQN * 2, 3, 72 + var_idx, 78)
        add_note(events, bt + PPQN * 2, PPQN * 2 - 120, 3, 76, 80)

    # On Main B, fade CC11 on Acc4 (ch 14) down to 40 (above <32 guard in mix_normalizer.h:543!)
    if var_idx == 2:
        fade_base = start + (bars - 1) * BAR_TICKS
        for step, val in enumerate((100, 80, 60, 40)):
            add_cc(events, fade_base + step * PPQN, 14, 11, val, order=18)


def populate_intro_section(events: List[Tuple[int, int, bytes]], start: int,
                           bars: int, intro_idx: int) -> None:
    """
    Generate melodic Intro A/B/C with:
      - Local tick-0 CC7/CC11 colliding with SInt copy in sff1_mapper.cpp:440-446
      - Wide melodic phrases spanning 36..84 (exceeding [42..79] clamp!)
    """
    # Section-local tick-0 CC7/CC11 that differ from SInt values (reproduces Intro collision)
    add_cc(events, start, 11, 7, 90 + intro_idx * 4, order=12)
    add_cc(events, start, 11, 11, 102, order=13)
    add_cc(events, start, 13, 7, 88 + intro_idx * 4, order=12)
    add_cc(events, start, 15, 7, 96, order=12)

    melody_by_intro = {
        1: [60, 64, 67, 72, 71, 67, 64, 60],          # Intro A: modest motif
        2: [64, 67, 72, 76, 81, 84, 79, 76],          # Intro B: soaring high melody > 79!
        3: [40, 48, 55, 64, 72, 79, 83, 84],          # Intro C: full cinematic sweep 40..84!
    }
    mel = melody_by_intro[intro_idx]

    for b in range(bars):
        bt = start + b * BAR_TICKS
        if intro_idx >= 2:
            populate_drum_bar(events, bt, intro_idx)
        add_note(events, bt, BAR_TICKS - 120, 10, 36 if b % 2 == 0 else 31, 80)
        # Melodic line on NyGt (ch 13) + OrchStr (ch 15)
        for i in range(4):
            p = mel[(b * 2 + i) % len(mel)]
            add_note(events, bt + i * PPQN, PPQN - 80, 13, p, 78 + intro_idx * 4)
            add_note(events, bt + i * PPQN, PPQN - 80, 15, p, 72 + intro_idx * 3)
        # StGt accompaniment chord
        for p in (48, 55, 60, 64):
            add_note(events, bt, BAR_TICKS - 120, 11, p, 70)


def populate_ending_section(events: List[Tuple[int, int, bytes]], start: int,
                            bars: int, end_idx: int) -> None:
    """
    Generate Ending A/B/C with:
      - Melodic cadence spanning up to 84
      - Authentic Yamaha CC11 fade-out down to 0 at end of Ending A & Ending B
        (reproducing cross-section CC11=0 leakage into Ending B, Ending C, and Break!).
    """
    # Deliberately do NOT emit tick-0 CC11 on Ending B/C (matching Yamaha SFF2 practice
    # where section boundaries rely on style engine resetting Expression to 127).
    mel = [76, 81, 84, 79, 76, 72, 67, 60]
    for b in range(bars):
        bt = start + b * BAR_TICKS
        populate_drum_bar(events, bt, max(1, 4 - end_idx))
        add_note(events, bt, BAR_TICKS - 120, 10, 36 if b < bars - 1 else 24, 78)
        for i in range(4):
            p = mel[(b * 2 + i) % len(mel)]
            add_note(events, bt + i * PPQN, PPQN - 100, 13, p, 76)
            add_note(events, bt + i * PPQN, PPQN - 100, 15, p, 72)
        for p in (48, 55, 60, 67):
            add_note(events, bt, BAR_TICKS - 120, 11, p, 72)
        for p in (52, 55, 60, 64):
            add_note(events, bt, BAR_TICKS - 120, 14, p, 68)

    # Fade-out CC11 -> 0 across the last bar on accompaniment channels (11, 13, 14, 15)
    # In Korg canonical order: e1cv1 -> e2cv1 -> e3cv1 -> br1.
    # Ending A's CC11=0 fade leaks straight into Ending B, Ending C, and Break!
    fade_bar = start + (bars - 1) * BAR_TICKS
    for step, val in enumerate((100, 64, 32, 8, 0)):
        t = fade_bar + min(step * (PPQN - 120), BAR_TICKS - 60)
        for ch in (10, 11, 13, 14, 15):
            add_cc(events, t, ch, 11, val, order=18)


def populate_break_section(events: List[Tuple[int, int, bytes]], start: int) -> None:
    """1-bar Break (`Fill In BA`) placed after Endings in Korg SMF order."""
    # Deliberately relies on implicit Expression=127 (no tick-0 CC11)
    add_note(events, start, 360, 9, 49, 104)
    add_note(events, start, 360, 9, 36, 102)
    add_note(events, start + PPQN * 3, 240, 9, 38, 96)
    add_note(events, start + PPQN * 3 + PPQN // 2, 240, 9, 38, 104)
    # Sustained ballad chord hits (will be completely silenced by Ending CC11=0 leak!)
    add_note(events, start, PPQN * 2, 10, 36, 92)
    for p in (48, 55, 60, 64):
        add_note(events, start, PPQN * 2, 11, p, 88)
        add_note(events, start, PPQN * 2, 13, p + 12, 84)
        add_note(events, start, PPQN * 2, 15, p + 12, 86)


def build_sty_bytes() -> bytes:
    events: List[Tuple[int, int, bytes]] = []

    # Tick 0: SFF2 header meta + SInt
    events.append((0, 0, meta_event(0x03, b"P7M1 Synthetic RockBallad")))
    events.append((0, 1, meta_event(0x51, TEMPO_US.to_bytes(3, "big"))))
    events.append((0, 2, meta_event(0x58, bytes([4, 2, 24, 8]))))
    events.append((0, 3, marker_event("SFF2")))
    events.append((0, 4, marker_event("SInt")))

    # SInt voice & mixer setup (NO CC11 in SInt — matches real Yamaha SFF2 practice)
    # Yamaha MSB=8 Panel / S.Art / MegaVoice banks with non-GM PCs!
    add_voice(events, 0, 9,  127, 0,  0,  112, 64)   # Drums (Standard Kit)
    add_voice(events, 0, 8,  127, 0,  16, 96,  64)   # Perc
    add_voice(events, 0, 10, 8,   60, 33, 108, 64)   # Bass (MegaVoice Finger Bass)
    add_voice(events, 0, 11, 8,   64, 1,  100, 44)   # StGt (MSB=8, PC=1 -> Piano bug!)
    add_voice(events, 0, 1,  8,   64, 1,  76,  84)   # StGt FX (merged onto dest=11!)
    add_voice(events, 0, 12, 8,   64, 5,  102, 82)   # DsGt 5th (MSB=8, PC=5 -> EP bug!)
    add_voice(events, 0, 13, 8,   64, 90, 98,  48)   # NyGt (MSB=8, PC=90 -> Polysynth Pad bug!)
    add_voice(events, 0, 14, 8,   64, 5,  94,  78)   # 60sCl (MSB=8, PC=5 -> EP bug / "cl" Clarinet!)
    add_voice(events, 0, 15, 0,   0,  48, 96,  64)   # OrchStr (GM Strings)
    add_voice(events, 0, 2,  0,   0,  89, 86,  64)   # CondPad (Warm Pad, minor-only)
    add_voice(events, 0, 3,  0,   0,  48, 88,  64)   # SubLead (dest=3 < 8 -> dropped!)

    # Sections layout (15 Yamaha sections)
    cur = BAR_TICKS  # SInt = 1 bar

    sections_plan = [
        ("Intro A",    2, lambda t, b: populate_intro_section(events, t, b, 1)),
        ("Intro B",    4, lambda t, b: populate_intro_section(events, t, b, 2)),
        ("Intro C",    4, lambda t, b: populate_intro_section(events, t, b, 3)),
        ("Main A",     4, lambda t, b: populate_main_section(events, t, b, 1)),
        ("Main B",     4, lambda t, b: populate_main_section(events, t, b, 2)),
        ("Main C",     4, lambda t, b: populate_main_section(events, t, b, 3)),
        ("Main D",     4, lambda t, b: populate_main_section(events, t, b, 4)),
        ("Fill In AA", 1, lambda t, b: populate_fill_bar(events, t, 1)),
        ("Fill In BB", 1, lambda t, b: populate_fill_bar(events, t, 2)),
        ("Fill In CC", 1, lambda t, b: populate_fill_bar(events, t, 3)),
        ("Fill In DD", 1, lambda t, b: populate_fill_bar(events, t, 4)),
        ("Ending A",   2, lambda t, b: populate_ending_section(events, t, b, 1)),
        ("Ending B",   4, lambda t, b: populate_ending_section(events, t, b, 2)),
        ("Ending C",   4, lambda t, b: populate_ending_section(events, t, b, 3)),
        ("Fill In BA", 1, lambda t, b: populate_break_section(events, t)),
    ]

    for name, bars, fn in sections_plan:
        events.append((cur, 0, marker_event(name)))
        fn(cur, bars)
        cur += bars * BAR_TICKS

    events.append((cur, 99, meta_event(0x2F, b"")))  # End of Track

    # Sort deterministically by (tick, order)
    events.sort(key=lambda e: (e[0], e[1]))

    # Encode MTrk
    mtrk_body = bytearray()
    prev_tick = 0
    for tick, _, raw in events:
        mtrk_body.extend(vlq(tick - prev_tick))
        mtrk_body.extend(raw)
        prev_tick = tick

    mthd = b"MThd" + struct.pack(">IHHH", 6, 0, 1, PPQN)
    mtrk = b"MTrk" + struct.pack(">I", len(mtrk_body)) + bytes(mtrk_body)
    casm = build_casm_chunk()
    return mthd + mtrk + casm


def main() -> None:
    default_out = Path(__file__).resolve().parent.parent / "corpus" / "p7m1_synthetic_rockballad_incident.sty"
    parser = argparse.ArgumentParser(description="Generate CC0 P7-M1 synthetic Rock Ballad incident fixture.")
    parser.add_argument("--out", type=Path, default=default_out, help="Output .sty path")
    args = parser.parse_args()

    data = build_sty_bytes()
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_bytes(data)
    print(f"Wrote {args.out.name}: {len(data)} bytes (CC0 synthetic SFF2 Rock Ballad fixture)")


if __name__ == "__main__":
    main()
