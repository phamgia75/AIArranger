// Mission CCR-06 (Track A -> Track B Integration Stage 1):
// Comprehensive integration & adversarial fail-closed tests for
// REFERENCE_TRANSLATOR_V1 -> CanonicalStyle -> Native Pa5X .stg bridge.
//
// Strictly clean-room: uses ONLY self-contained synthetic SFF1 styles and
// in-repo fixtures/synthetic/*.sty. Zero private names/bytes, zero local paths.

#include "exporters/korg/genos_to_korg.h"
#include "exporters/korg/korg_style_smf.h"
#include "exporters/korg/sff1_route.h"
#include "importers/sff1/sff1_mapper.h"
#include "importers/sff1/sff1_reader.h"
#include "media/panative/canonical_style.h"
#include "media/panative/ccr_canonical_stg_bridge.h"
#include "media/panative/kst_builders.h"
#include "media/panative/root_tree.h"
#include "media/panative/stg_native_writer.h"
#include "media/panative/stg_validator.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using namespace ai_arranger;
using namespace ai_arranger::exporters::korg;
using namespace ai_arranger::media::panative;
namespace fs = std::filesystem;

namespace {

int g_passes = 0;
int g_failures = 0;

#define CHECK(name, expr) do { \
    if (!(expr)) { \
        std::fprintf(stderr, "  FAIL: %s (line %d)\n", (name), __LINE__); \
        ++g_failures; \
    } else { \
        std::printf("  PASS: %s\n", (name)); \
        ++g_passes; \
    } \
} while (0)

// ── Minimal deterministic SFF1/SFF2 binary builder for self-contained E2E test ──

struct RawMidiEv {
    uint32_t tick = 0;
    std::vector<uint8_t> bytes;
};

void appendVlq(std::vector<uint8_t>& out, uint32_t v) {
    uint8_t buf[5];
    int n = 0;
    buf[n++] = static_cast<uint8_t>(v & 0x7Fu);
    while ((v >>= 7u) != 0) buf[n++] = static_cast<uint8_t>((v & 0x7Fu) | 0x80u);
    while (n > 0) out.push_back(buf[--n]);
}

void appendBe32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void addMeta(std::vector<RawMidiEv>& evs, uint32_t tick, uint8_t type, const std::string& data) {
    std::vector<uint8_t> b = {0xFF, type};
    appendVlq(b, static_cast<uint32_t>(data.size()));
    b.insert(b.end(), data.begin(), data.end());
    evs.push_back({tick, std::move(b)});
}

void addTempo(std::vector<RawMidiEv>& evs, uint32_t tick, double bpm) {
    const uint32_t mpqn = static_cast<uint32_t>(std::llround(60'000'000.0 / bpm));
    evs.push_back({tick, {0xFF, 0x51, 0x03,
                          static_cast<uint8_t>((mpqn >> 16) & 0xFF),
                          static_cast<uint8_t>((mpqn >> 8) & 0xFF),
                          static_cast<uint8_t>(mpqn & 0xFF)}});
}

void addTimeSig(std::vector<RawMidiEv>& evs, uint32_t tick, uint8_t num, uint8_t den) {
    uint8_t dd = 2;
    if (den == 2) dd = 1;
    else if (den == 4) dd = 2;
    else if (den == 8) dd = 3;
    else if (den == 16) dd = 4;
    evs.push_back({tick, {0xFF, 0x58, 0x04, num, dd, 24, 8}});
}

void addCc(std::vector<RawMidiEv>& evs, uint32_t tick, uint8_t ch, uint8_t cc, uint8_t val) {
    evs.push_back({tick, {static_cast<uint8_t>(0xB0u | (ch & 0x0Fu)), cc, val}});
}

void addPitchBend(std::vector<RawMidiEv>& evs, uint32_t tick, uint8_t ch, uint16_t val14) {
    evs.push_back({tick, {static_cast<uint8_t>(0xE0u | (ch & 0x0Fu)),
                          static_cast<uint8_t>(val14 & 0x7Fu),
                          static_cast<uint8_t>((val14 >> 7) & 0x7Fu)}});
}

void addVoice(std::vector<RawMidiEv>& evs, uint32_t tick, uint8_t ch, uint8_t msb, uint8_t lsb, uint8_t pc) {
    addCc(evs, tick, ch, 0, msb);
    addCc(evs, tick, ch, 32, lsb);
    evs.push_back({tick, {static_cast<uint8_t>(0xC0u | (ch & 0x0Fu)), pc}});
}

void addNote(std::vector<RawMidiEv>& evs, uint32_t on, uint32_t off, uint8_t ch, uint8_t pitch, uint8_t vel) {
    evs.push_back({on, {static_cast<uint8_t>(0x90u | (ch & 0x0Fu)), pitch, vel}});
    evs.push_back({off, {static_cast<uint8_t>(0x80u | (ch & 0x0Fu)), pitch, 0}});
}

struct Ctb2Spec {
    uint8_t src_ch = 0;
    std::string name;
    uint8_t dest_ch = 0;
    uint8_t src_root = 0;
    uint8_t src_type = 0x00;
    uint8_t ntr = 0;
    uint8_t ntt = 1;
};

std::vector<uint8_t> buildCtb2Chunk(const Ctb2Spec& c) {
    std::vector<uint8_t> p(34, 0);
    p[0] = c.src_ch;
    for (size_t i = 0; i < 8; ++i) {
        p[1 + i] = (i < c.name.size()) ? static_cast<uint8_t>(c.name[i]) : static_cast<uint8_t>(' ');
    }
    p[9] = c.dest_ch;
    p[10] = 1;
    p[11] = 0x0F;
    p[12] = 0xFF;
    p[13] = 0x03;
    p[14] = 0xFF;
    p[15] = 0xFF;
    p[16] = 0xFF;
    p[17] = 0xFF;
    p[18] = c.src_root;
    p[19] = c.src_type;
    p[20] = 0;
    p[21] = 127;
    p[28] = c.ntr;
    p[29] = static_cast<uint8_t>(c.ntt & 0x7Fu);
    p[30] = 11;
    p[31] = 0;
    p[32] = 127;
    p[33] = 0;

    std::vector<uint8_t> out = {'C', 't', 'b', '2'};
    appendBe32(out, static_cast<uint32_t>(p.size()));
    out.insert(out.end(), p.begin(), p.end());
    return out;
}

std::vector<uint8_t> buildCseg(const std::string& sdecName, const std::vector<Ctb2Spec>& specs) {
    std::vector<uint8_t> body;
    body.insert(body.end(), {'S', 'd', 'e', 'c'});
    appendBe32(body, static_cast<uint32_t>(sdecName.size()));
    body.insert(body.end(), sdecName.begin(), sdecName.end());
    for (const auto& s : specs) {
        const auto ctb = buildCtb2Chunk(s);
        body.insert(body.end(), ctb.begin(), ctb.end());
    }
    std::vector<uint8_t> out = {'C', 'S', 'E', 'G'};
    appendBe32(out, static_cast<uint32_t>(body.size()));
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

std::vector<uint8_t> buildSyntheticMultiElementSty() {
    constexpr uint16_t kSrcPpqn = 480; // Deliberately non-384 source PPQN -> REFERENCE_TRANSLATOR_V1 resamples to 384!
    constexpr uint32_t kBar = kSrcPpqn * 4;
    std::vector<RawMidiEv> evs;

    addMeta(evs, 0, 0x03, "SYNTH_CCR06_MULTI_EL");
    addTimeSig(evs, 0, 4, 4);
    addTempo(evs, 0, 120.0);
    addMeta(evs, 0, 0x06, "SFF1");
    addMeta(evs, 0, 0x06, "SInt");

    // Source channels (0-based):
    // ch8 = Perc (Yamaha Rhythm1), ch9 = Drum (Yamaha Rhythm2), ch10 = Bass,
    // ch11 = MegaVoice Guitar (Acc1), ch12 = Piano (Acc2)
    addVoice(evs, 0, 8, 127, 0, 0);    // Percussion kit
    addVoice(evs, 0, 9, 127, 0, 0);    // Main drum kit
    addVoice(evs, 0, 10, 0, 0, 33);    // Finger Bass
    addVoice(evs, 0, 11, 8, 0, 25);    // Steel Guitar (MegaVoice bank MSB 8)
    addVoice(evs, 0, 12, 0, 0, 0);     // Acoustic Piano

    for (uint8_t ch : {uint8_t{8}, uint8_t{9}, uint8_t{10}, uint8_t{11}, uint8_t{12}}) {
        addCc(evs, 0, ch, 7, 104);
        addCc(evs, 0, ch, 10, 64);
        addCc(evs, 0, ch, 91, 32);
        addCc(evs, 0, ch, 93, 12);
    }

    uint32_t cursor = kBar;

    // Intro A: 2 bars with tempo ritardando (120 -> 96 -> 84 BPM) + sustain/expression/pitchbend
    addMeta(evs, cursor, 0x06, "Intro A");
    addTempo(evs, cursor, 120.0);
    addTempo(evs, cursor + kBar, 96.0);
    addTempo(evs, cursor + kBar + kSrcPpqn * 2, 84.0);
    addNote(evs, cursor + 0, cursor + 240, 9, 36, 100);
    addNote(evs, cursor + 480, cursor + 720, 8, 54, 88);
    addNote(evs, cursor + 0, cursor + 960, 10, 36, 95);
    addCc(evs, cursor + 120, 12, 64, 127);
    addCc(evs, cursor + 240, 12, 11, 110);
    addPitchBend(evs, cursor + 360, 12, 9216);
    addNote(evs, cursor + 0, cursor + 960, 12, 60, 90);
    addNote(evs, cursor + 960, cursor + 1900, 12, 64, 92);
    addCc(evs, cursor + 1800, 12, 64, 0);
    cursor += 2 * kBar;

    // Main A (Var1): 2 bars, root C major triad pattern (distinct Variation 1)
    addMeta(evs, cursor, 0x06, "Main A");
    addTempo(evs, cursor, 120.0);
    addNote(evs, cursor + 0, cursor + 240, 9, 36, 108);
    addNote(evs, cursor + 480, cursor + 720, 9, 38, 102);
    addNote(evs, cursor + 240, cursor + 400, 8, 54, 80);
    addNote(evs, cursor + 0, cursor + 900, 10, 36, 100);
    addNote(evs, cursor + 960, cursor + 1800, 10, 43, 96);
    // MegaVoice guitar on ch11: playable notes + FX high note (>= 96) + chord-range note (<= 11)
    addNote(evs, cursor + 0, cursor + 420, 11, 52, 85);
    addNote(evs, cursor + 480, cursor + 900, 11, 55, 118); // MegaVoice velocity zone
    addNote(evs, cursor + 960, cursor + 1080, 11, 104, 70); // FX trigger stripped by translator
    addNote(evs, cursor + 0, cursor + 120, 11, 7, 64);      // Chord-range trigger stripped
    addCc(evs, cursor + 240, 12, 11, 100);
    addNote(evs, cursor + 0, cursor + 800, 12, 60, 88);
    addNote(evs, cursor + 960, cursor + 1700, 12, 64, 86);
    cursor += 2 * kBar;

    // Main B (Var2): 2 bars, distinct notes & groove
    addMeta(evs, cursor, 0x06, "Main B");
    addNote(evs, cursor + 0, cursor + 240, 9, 36, 110);
    addNote(evs, cursor + 480, cursor + 720, 9, 38, 105);
    addNote(evs, cursor + 960, cursor + 1200, 9, 42, 92);
    addNote(evs, cursor + 480, cursor + 640, 8, 69, 85);
    addNote(evs, cursor + 0, cursor + 600, 10, 36, 102);
    addNote(evs, cursor + 720, cursor + 1200, 10, 40, 98);
    addNote(evs, cursor + 1440, cursor + 1800, 10, 43, 98);
    addNote(evs, cursor + 0, cursor + 400, 11, 55, 88);
    addNote(evs, cursor + 480, cursor + 880, 11, 60, 92);
    addNote(evs, cursor + 0, cursor + 900, 12, 67, 90);
    addNote(evs, cursor + 960, cursor + 1800, 12, 71, 90);
    cursor += 2 * kBar;

    // Main C (Var3): 2 bars, distinct higher voicing
    addMeta(evs, cursor, 0x06, "Main C");
    addNote(evs, cursor + 0, cursor + 240, 9, 36, 114);
    addNote(evs, cursor + 480, cursor + 720, 9, 38, 110);
    addNote(evs, cursor + 960, cursor + 1200, 9, 36, 112);
    addNote(evs, cursor + 1440, cursor + 1680, 9, 38, 110);
    addNote(evs, cursor + 0, cursor + 240, 8, 70, 88);
    addNote(evs, cursor + 0, cursor + 440, 10, 48, 104);
    addNote(evs, cursor + 480, cursor + 920, 10, 43, 100);
    addNote(evs, cursor + 960, cursor + 1400, 10, 40, 100);
    addNote(evs, cursor + 0, cursor + 420, 11, 60, 94);
    addNote(evs, cursor + 480, cursor + 900, 11, 64, 96);
    addNote(evs, cursor + 0, cursor + 900, 12, 72, 95);
    addNote(evs, cursor + 960, cursor + 1800, 12, 76, 95);
    cursor += 2 * kBar;

    // Main D (Var4): 2 bars, distinct climax pattern
    addMeta(evs, cursor, 0x06, "Main D");
    addNote(evs, cursor + 0, cursor + 240, 9, 36, 120);
    addNote(evs, cursor + 240, cursor + 420, 9, 42, 98);
    addNote(evs, cursor + 480, cursor + 720, 9, 38, 118);
    addNote(evs, cursor + 960, cursor + 1200, 9, 49, 115);
    addNote(evs, cursor + 1440, cursor + 1680, 9, 38, 116);
    addNote(evs, cursor + 960, cursor + 1200, 8, 56, 92);
    addNote(evs, cursor + 0, cursor + 440, 10, 36, 108);
    addNote(evs, cursor + 480, cursor + 920, 10, 43, 108);
    addNote(evs, cursor + 960, cursor + 1400, 10, 48, 108);
    addNote(evs, cursor + 1440, cursor + 1860, 10, 52, 106);
    addNote(evs, cursor + 0, cursor + 420, 11, 64, 98);
    addNote(evs, cursor + 480, cursor + 900, 11, 67, 100);
    addNote(evs, cursor + 0, cursor + 850, 12, 76, 100);
    addNote(evs, cursor + 960, cursor + 1800, 12, 79, 102);
    cursor += 2 * kBar;

    // Fill In AA (Fill1): 1 bar
    addMeta(evs, cursor, 0x06, "Fill In AA");
    addNote(evs, cursor + 0, cursor + 240, 9, 36, 112);
    addNote(evs, cursor + 960, cursor + 1200, 9, 45, 110);
    addNote(evs, cursor + 1440, cursor + 1680, 9, 41, 112);
    addNote(evs, cursor + 0, cursor + 900, 10, 43, 100);
    cursor += kBar;

    // Fill In BA (Break): 1 bar
    addMeta(evs, cursor, 0x06, "Fill In BA");
    addNote(evs, cursor + 0, cursor + 360, 9, 49, 116);
    addNote(evs, cursor + 0, cursor + 480, 10, 36, 104);
    cursor += kBar;

    // Ending A (End1): 2 bars with multi-tempo ritardando (120 -> 90 -> 72 BPM)
    addMeta(evs, cursor, 0x06, "Ending A");
    addTempo(evs, cursor, 120.0);
    addTempo(evs, cursor + kBar, 90.0);
    addTempo(evs, cursor + kBar + kSrcPpqn * 2, 72.0);
    addNote(evs, cursor + 0, cursor + 240, 9, 36, 104);
    addNote(evs, cursor + kBar, cursor + kBar + 480, 9, 49, 110);
    addNote(evs, cursor + 0, cursor + 960, 10, 43, 98);
    addNote(evs, cursor + kBar, cursor + kBar + 1600, 10, 36, 94);
    addNote(evs, cursor + 0, cursor + 900, 12, 67, 90);
    addNote(evs, cursor + kBar, cursor + kBar + 1600, 12, 60, 88);
    cursor += 2 * kBar;

    std::stable_sort(evs.begin(), evs.end(), [](const RawMidiEv& a, const RawMidiEv& b) { return a.tick < b.tick; });
    std::vector<uint8_t> mtrk;
    uint32_t cur = 0;
    for (const auto& e : evs) {
        const uint32_t dt = (e.tick >= cur) ? (e.tick - cur) : 0u;
        appendVlq(mtrk, dt);
        mtrk.insert(mtrk.end(), e.bytes.begin(), e.bytes.end());
        if (e.tick > cur) cur = e.tick;
    }
    const uint32_t eotDt = (cursor >= cur) ? (cursor - cur) : 0u;
    appendVlq(mtrk, eotDt);
    mtrk.insert(mtrk.end(), {0xFF, 0x2F, 0x00});

    std::vector<uint8_t> out = {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1,
                                static_cast<uint8_t>((kSrcPpqn >> 8) & 0xFF),
                                static_cast<uint8_t>(kSrcPpqn & 0xFF)};
    out.insert(out.end(), {'M', 'T', 'r', 'k'});
    appendBe32(out, static_cast<uint32_t>(mtrk.size()));
    out.insert(out.end(), mtrk.begin(), mtrk.end());

    const std::vector<Ctb2Spec> specs = {
        {8,  "Rhythm1 ", 8,  0, 0, 0, 0},
        {9,  "Rhythm2 ", 9,  0, 0, 0, 0},
        {10, "Bass    ", 10, 0, 0, 0, 1},
        {11, "MegaGtr ", 11, 0, 0, 0, 1},
        {12, "Piano   ", 12, 0, 0, 0, 1},
    };
    const auto cseg = buildCseg("Intro A,Main A,Main B,Main C,Main D,Fill In AA,Fill In BA,Ending A", specs);
    out.insert(out.end(), {'C', 'A', 'S', 'M'});
    appendBe32(out, static_cast<uint32_t>(cseg.size()));
    out.insert(out.end(), cseg.begin(), cseg.end());
    return out;
}

// ── Independent SMF leaf re-parser for verifying emitted .pdc/Main.mid ──

struct ParsedLeafNote {
    uint32_t tick = 0;
    uint32_t duration = 0;
    uint8_t pitch = 0;
    uint8_t velocity = 0;

    bool operator==(const ParsedLeafNote& o) const {
        return std::tie(tick, duration, pitch, velocity) == std::tie(o.tick, o.duration, o.pitch, o.velocity);
    }
    bool operator<(const ParsedLeafNote& o) const {
        return std::tie(tick, pitch, duration, velocity) < std::tie(o.tick, o.pitch, o.duration, o.velocity);
    }
};

struct ParsedLeafMidi {
    bool ok = false;
    uint16_t ppqn = 0;
    uint8_t timeSigNum = 0;
    uint8_t timeSigDen = 0;
    uint32_t mpqn = 0;
    int bankMsb = -1;
    int bankLsb = -1;
    int program = -1;
    uint32_t endTick = 0;
    std::vector<ParsedLeafNote> notes;
    std::vector<std::tuple<uint32_t, uint8_t, uint8_t>> ccs; // (tick, cc, val) excluding tick-0 CC0/CC32
    std::vector<std::pair<uint32_t, int>> pitchBends;
    std::vector<std::tuple<size_t, uint32_t, std::string>> sysexes;
};

ParsedLeafMidi parseLeafSmf(const std::string& bytes) {
    ParsedLeafMidi out;
    const auto* p = reinterpret_cast<const uint8_t*>(bytes.data());
    const size_t n = bytes.size();
    if (n < 14 || std::memcmp(p, "MThd", 4) != 0) return out;
    auto be32 = [&](size_t i) -> uint32_t {
        return (uint32_t(p[i]) << 24) | (uint32_t(p[i + 1]) << 16) | (uint32_t(p[i + 2]) << 8) | uint32_t(p[i + 3]);
    };
    auto vlq = [&](size_t& o, size_t end, uint32_t& v) -> bool {
        v = 0;
        for (int i = 0; i < 4 && o < end; ++i) {
            const uint8_t c = p[o++];
            v = (v << 7) | (c & 0x7Fu);
            if (!(c & 0x80u)) return true;
        }
        return false;
    };
    const uint32_t hl = be32(4);
    if (hl < 6 || 8 + hl > n) return out;
    out.ppqn = static_cast<uint16_t>((uint16_t(p[12]) << 8) | p[13]);

    size_t o = 8 + hl;
    size_t trackIdx = 0;
    std::map<uint8_t, std::pair<uint32_t, uint8_t>> active;
    while (o + 8 <= n) {
        if (std::memcmp(p + o, "MTrk", 4) != 0) return out;
        const uint32_t len = be32(o + 4);
        o += 8;
        if (len > n - o) return out;
        const size_t end = o + len;
        uint32_t tick = 0;
        uint8_t status = 0;
        while (o < end) {
            uint32_t delta = 0;
            if (!vlq(o, end, delta) || o >= end) return out;
            tick += delta;
            const uint8_t b0 = p[o];
            if (b0 == 0xFF) {
                if (end - o < 2) return out;
                const uint8_t metaType = p[o + 1];
                o += 2;
                uint32_t mlen = 0;
                if (!vlq(o, end, mlen) || mlen > end - o) return out;
                if (metaType == 0x58 && mlen == 4) {
                    out.timeSigNum = p[o];
                    out.timeSigDen = static_cast<uint8_t>(1u << p[o + 1]);
                } else if (metaType == 0x51 && mlen == 3) {
                    out.mpqn = (uint32_t(p[o]) << 16) | (uint32_t(p[o + 1]) << 8) | uint32_t(p[o + 2]);
                } else if (metaType == 0x2F && mlen == 0) {
                    out.endTick = std::max(out.endTick, tick);
                }
                o += mlen;
                status = 0;
            } else if (b0 == 0xF0 || b0 == 0xF7) {
                const size_t start = o++;
                uint32_t slen = 0;
                if (!vlq(o, end, slen) || slen > end - o) return out;
                o += slen;
                out.sysexes.emplace_back(trackIdx, tick, bytes.substr(start, o - start));
                status = 0;
            } else {
                if (b0 & 0x80u) {
                    status = b0;
                    ++o;
                }
                const uint8_t hi = status & 0xF0u;
                const size_t count = (hi == 0xC0u || hi == 0xD0u) ? 1u : 2u;
                if (count > end - o) return out;
                if (hi == 0xB0u) {
                    const uint8_t cc = p[o];
                    const uint8_t val = p[o + 1];
                    if (tick == 0 && cc == 0) out.bankMsb = val;
                    else if (tick == 0 && cc == 32) out.bankLsb = val;
                    else out.ccs.emplace_back(tick, cc, val);
                } else if (hi == 0xC0u) {
                    if (tick == 0) out.program = p[o];
                } else if (hi == 0x90u && p[o + 1] > 0) {
                    active[p[o]] = {tick, p[o + 1]};
                } else if (hi == 0x80u || (hi == 0x90u && p[o + 1] == 0)) {
                    auto it = active.find(p[o]);
                    if (it == active.end()) return out;
                    out.notes.push_back({it->second.first, tick - it->second.first, p[o], it->second.second});
                    active.erase(it);
                } else if (hi == 0xE0u) {
                    const int val = int(p[o]) | (int(p[o + 1]) << 7);
                    out.pitchBends.emplace_back(tick, val);
                }
                o += count;
            }
        }
        ++trackIdx;
    }
    if (!active.empty() || o != n) return out;
    std::sort(out.notes.begin(), out.notes.end());
    out.ok = true;
    return out;
}

roottree::Node* findChild(roottree::Node& n, const std::string& name) {
    for (auto& c : n.children) {
        if (c.name == name) return &c;
    }
    return nullptr;
}

roottree::Node* findStyleSession(roottree::Node& root, std::string* stcNameOut = nullptr) {
    auto* mainSsn = findChild(root, "Main.ssn");
    if (!mainSsn) return nullptr;
    auto* songScn = findChild(*mainSsn, "SongStyle1.scn");
    if (!songScn) return nullptr;
    for (auto& c : songScn->children) {
        if (c.kind == roottree::Node::Branch && c.name.size() > 4 &&
            c.name.compare(c.name.size() - 4, 4, ".stc") == 0) {
            if (stcNameOut) *stcNameOut = c.name;
            return findChild(c, "Main.ssn");
        }
    }
    return nullptr;
}

bool bytesContainAsciiCaseInsensitive(const std::string& haystack, const std::string& needle) {
    if (needle.empty() || haystack.size() < needle.size()) return false;
    for (size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
        bool match = true;
        for (size_t j = 0; j < needle.size(); ++j) {
            if (std::tolower(static_cast<unsigned char>(haystack[i + j])) !=
                std::tolower(static_cast<unsigned char>(needle[j]))) {
                match = false;
                break;
            }
        }
        if (match) return true;
    }
    return false;
}

bool treeHasForbiddenSoundArtifacts(const roottree::Node& node) {
    if (node.kind != roottree::Node::Root) {
        if (bytesContainAsciiCaseInsensitive(node.name, ".pcg") ||
            bytesContainAsciiCaseInsensitive(node.name, "ram.kmp") ||
            bytesContainAsciiCaseInsensitive(node.name, ".pcm") ||
            bytesContainAsciiCaseInsensitive(node.name, "userdk") ||
            bytesContainAsciiCaseInsensitive(node.name, "oc31")) {
            return true;
        }
        if (node.kind == roottree::Node::Leaf && node.payload.size() >= 4 &&
            (std::memcmp(node.payload.data(), "OC31", 4) == 0 ||
             std::memcmp(node.payload.data(), "KORF", 4) == 0)) {
            return true;
        }
    }
    for (const auto& c : node.children) {
        if (treeHasForbiddenSoundArtifacts(c)) return true;
    }
    return false;
}

const char* roleTrackName(int role) {
    static constexpr const char* kNames[8] = {"Bass", "Drum", "Perc", "Acc1", "Acc2", "Acc3", "Acc4", "Acc5"};
    return (role >= 1 && role <= 8) ? kNames[role - 1] : "";
}

// Helper to build a minimal valid KorgStyle for unit & adversarial tests.
KorgStyle makeMinimalValidKorgStyle() {
    KorgStyle s;
    s.ppqn = 384;
    s.mpqn = 500000; // 120 BPM
    Element v1;
    v1.marker = "v1cv1";
    v1.num = 4;
    v1.den = 4;
    v1.length = 1536; // 1 bar at 384 PPQN
    // Bass (ch0=8, 1-based ch9, role 1): factory melodic 121/0/33
    v1.events.push_back({0, static_cast<uint8_t>(0xB0u | kBassCh), 0, 121});
    v1.events.push_back({0, static_cast<uint8_t>(0xB0u | kBassCh), 32, 0});
    v1.events.push_back({0, static_cast<uint8_t>(0xC0u | kBassCh), 33, 0});
    v1.events.push_back({0, static_cast<uint8_t>(0x90u | kBassCh), 36, 100});
    v1.events.push_back({384, static_cast<uint8_t>(0x80u | kBassCh), 36, 0});
    // Drum (ch0=9, 1-based ch10, role 2): factory drum 120/0/0
    v1.events.push_back({0, static_cast<uint8_t>(0xB0u | kDrumCh), 0, 120});
    v1.events.push_back({0, static_cast<uint8_t>(0xB0u | kDrumCh), 32, 0});
    v1.events.push_back({0, static_cast<uint8_t>(0xC0u | kDrumCh), 0, 0});
    v1.events.push_back({0, static_cast<uint8_t>(0x90u | kDrumCh), 36, 110});
    v1.events.push_back({192, static_cast<uint8_t>(0x80u | kDrumCh), 36, 0});
    std::stable_sort(v1.events.begin(), v1.events.end(),
                     [](const Event& a, const Event& b) { return a.tick < b.tick; });
    s.elements.push_back(std::move(v1));
    return s;
}

void verifyStgLeavesMatchCanonical(
    const std::string& label,
    const std::string& stgBytes,
    const CanonicalStyle& expectedCanonical,
    bool requireAllVarsDistinct = true) {
    auto tree = roottree::parse(reinterpret_cast<const uint8_t*>(stgBytes.data()), stgBytes.size());
    CHECK((label + ": RootTree parses cleanly").c_str(), tree.ok);
    CHECK((label + ": zero forbidden sound artifacts in RootTree").c_str(), !treeHasForbiddenSoundArtifacts(tree.root));
    CHECK((label + ": zero .PCG/RAM.KMP/PCM/USERDK/OC31 strings in raw bytes").c_str(),
          !bytesContainAsciiCaseInsensitive(stgBytes, ".pcg") &&
              !bytesContainAsciiCaseInsensitive(stgBytes, "ram.kmp") &&
              !bytesContainAsciiCaseInsensitive(stgBytes, "pcm/") &&
              !bytesContainAsciiCaseInsensitive(stgBytes, "userdk") &&
              !bytesContainAsciiCaseInsensitive(stgBytes, "oc31"));

    auto* session = findStyleSession(tree.root);
    CHECK((label + ": style Main.ssn session exists").c_str(), session != nullptr);
    if (!session) return;

    size_t verifiedElements = 0;
    size_t verifiedTracks = 0;
    size_t verifiedNotes = 0;
    std::map<std::string, std::vector<std::tuple<int, uint32_t, uint8_t>>> varFingerprints;

    for (size_t i = 0; i < expectedCanonical.elements.size(); ++i) {
        const auto& el = expectedCanonical.elements[i];
        if (!el.present) continue;
        const std::string elName = kElementMappings[i].name;
        auto* scene = findChild(*session, elName + ".scn");
        CHECK((label + ": scene " + elName + ".scn present").c_str(), scene != nullptr);
        if (!scene) continue;
        ++verifiedElements;

        for (const auto& track : el.cvs[0].tracks) {
            const std::string pdcName = std::string(roleTrackName(track.role)) + ".pdc";
            auto* pdc = findChild(*scene, pdcName);
            auto* mid = pdc ? findChild(*pdc, "Main.mid") : nullptr;
            CHECK((label + ": " + elName + "/" + pdcName + "/Main.mid exists").c_str(), mid != nullptr);
            if (!mid) continue;

            const auto parsed = parseLeafSmf(mid->payload);
            CHECK((label + ": " + elName + "/" + pdcName + " SMF parses & 384 PPQN").c_str(),
                  parsed.ok && parsed.ppqn == 384);
            CHECK((label + ": " + elName + "/" + pdcName + " exact meter & bar length").c_str(),
                  parsed.timeSigNum == el.meter.numerator &&
                      parsed.timeSigDen == el.meter.denominator &&
                      parsed.endTick == static_cast<uint32_t>(el.loopEnd - el.loopStart));
            CHECK((label + ": " + elName + "/" + pdcName + " exact bank/program").c_str(),
                  parsed.bankMsb == track.sound.bankMsb &&
                      parsed.bankLsb == track.sound.bankLsb &&
                      parsed.program == track.sound.program);

            std::vector<ParsedLeafNote> expectedNotes;
            std::vector<std::tuple<uint32_t, uint8_t, uint8_t>> expectedCcs;
            std::vector<std::pair<uint32_t, int>> expectedPbs;
            for (const auto& ev : track.events) {
                const uint32_t relTick = static_cast<uint32_t>(ev.tick - el.loopStart);
                if (ev.kind == EventKind::Note) {
                    expectedNotes.push_back({relTick, static_cast<uint32_t>(ev.duration),
                                             static_cast<uint8_t>(ev.pitch), static_cast<uint8_t>(ev.velocity)});
                } else if (ev.kind == EventKind::ControlChange || ev.kind == EventKind::Sustain ||
                           ev.kind == EventKind::Expression || ev.kind == EventKind::Mix) {
                    expectedCcs.emplace_back(relTick, static_cast<uint8_t>(ev.controller),
                                             static_cast<uint8_t>(ev.value));
                } else if (ev.kind == EventKind::PitchBend) {
                    expectedPbs.emplace_back(relTick, ev.value);
                }
            }
            std::sort(expectedNotes.begin(), expectedNotes.end());

            CHECK((label + ": " + elName + "/" + pdcName + " exact note count & pitch/vel/dur parity").c_str(),
                  parsed.notes == expectedNotes);
            CHECK((label + ": " + elName + "/" + pdcName + " exact CC parity").c_str(),
                  parsed.ccs == expectedCcs);
            CHECK((label + ": " + elName + "/" + pdcName + " exact PitchBend parity").c_str(),
                  parsed.pitchBends == expectedPbs);

            ++verifiedTracks;
            verifiedNotes += parsed.notes.size();

            if (i >= 3 && i <= 6) { // Var1..Var4
                for (const auto& note : parsed.notes) {
                    varFingerprints[elName].emplace_back(track.role, note.tick, note.pitch);
                }
            }
        }
    }

    CHECK((label + ": verified all active elements & notes").c_str(),
          verifiedElements > 0 && verifiedTracks > 0 && verifiedNotes > 0);

    // Check Variation 1..4 distinctness if all 4 are present.
    if (requireAllVarsDistinct && varFingerprints.size() == 4) {
        const std::vector<std::string> vars = {"Var1", "Var2", "Var3", "Var4"};
        bool allDistinct = true;
        for (size_t a = 0; a < vars.size(); ++a) {
            for (size_t b = a + 1; b < vars.size(); ++b) {
                if (varFingerprints[vars[a]] == varFingerprints[vars[b]]) {
                    allDistinct = false;
                }
            }
        }
        CHECK((label + ": Var1..Var4 pairwise distinct in emitted .stg leaves").c_str(), allDistinct);
    }
}

// P2-2: Direct independent raw KorgStyle -> re-parsed .stg MIDI leaf parity verifier
// (bypasses CanonicalStyle completely so any event dropped/altered in the adapter is caught).
void verifyStgLeavesMatchRawKorgStyle(
    const std::string& label,
    const std::string& stgBytes,
    const KorgStyle& rawKorgStyle,
    bool verifyIntroEndingPresent = false) {
    auto tree = roottree::parse(reinterpret_cast<const uint8_t*>(stgBytes.data()), stgBytes.size());
    CHECK((label + " [raw-parity]: RootTree parses cleanly").c_str(), tree.ok);
    auto* session = findStyleSession(tree.root);
    CHECK((label + " [raw-parity]: style session exists").c_str(), session != nullptr);
    if (!tree.ok || !session) return;

    auto markerToElementIdx = [](const std::string& marker) -> int {
        if (marker == "br") return 11;
        if (marker.size() != 5) return -1;
        const int num = marker[1] - '1';
        switch (marker[0]) {
            case 'i': return num;
            case 'v': return 3 + num;
            case 'f': return 7 + num;
            case 'e': return 12 + num;
            default: return -1;
        }
    };

    auto scaleExact = [&](uint32_t tick) -> uint32_t {
        return static_cast<uint32_t>((uint64_t(tick) * 384ull) / rawKorgStyle.ppqn);
    };

    struct RawTrackExpectation {
        int bankMsb = -1;
        int bankLsb = -1;
        int program = -1;
        std::vector<ParsedLeafNote> notes;
        std::vector<std::tuple<uint32_t, uint8_t, uint8_t>> ccs;
        std::vector<std::pair<uint32_t, int>> pitchBends;
        bool hasMusical = false;
    };

    std::map<int, std::map<int, RawTrackExpectation>> expectedBySceneRole;
    std::map<int, std::tuple<uint8_t, uint8_t, uint32_t>> expectedSceneMeta;

    for (const auto& el : rawKorgStyle.elements) {
        const int idx = markerToElementIdx(el.marker);
        CHECK((label + " [raw-parity]: valid raw marker '" + el.marker + "'").c_str(), idx >= 0 && idx < 15);
        if (idx < 0 || idx >= 15) continue;
        expectedSceneMeta[idx] = {el.num, el.den, scaleExact(el.length)};

        std::map<int, RawTrackExpectation> tracks;
        std::map<std::pair<int, uint8_t>, std::pair<uint32_t, uint8_t>> active;
        for (const auto& ev : el.events) {
            const uint8_t hi = ev.status & 0xF0u;
            const int role = int(ev.status & 0x0Fu) - 7; // ch0 8..15 -> role 1..8
            auto& tr = tracks[role];
            const uint32_t tk = scaleExact(ev.tick);
            if (hi == 0xB0u) {
                if (ev.d1 == 0 && ev.tick == 0) tr.bankMsb = ev.d2;
                else if (ev.d1 == 32 && ev.tick == 0) tr.bankLsb = ev.d2;
                else {
                    tr.ccs.emplace_back(tk, ev.d1, ev.d2);
                    tr.hasMusical = true;
                }
            } else if (hi == 0xC0u && ev.tick == 0) {
                tr.program = ev.d1;
            } else if (hi == 0x90u && ev.d2 > 0) {
                active[{role, ev.d1}] = {tk, ev.d2};
            } else if (hi == 0x80u || (hi == 0x90u && ev.d2 == 0)) {
                auto it = active.find({role, ev.d1});
                CHECK((label + " [raw-parity]: raw NoteOff matches NoteOn").c_str(), it != active.end());
                if (it != active.end()) {
                    tr.notes.push_back({it->second.first, tk - it->second.first, ev.d1, it->second.second});
                    tr.hasMusical = true;
                    active.erase(it);
                }
            } else if (hi == 0xE0u) {
                tr.pitchBends.emplace_back(tk, int(ev.d1) | (int(ev.d2) << 7));
                tr.hasMusical = true;
            }
        }
        bool anyMusical = false;
        for (const auto& [r, tr] : tracks) {
            (void)r;
            if (tr.hasMusical) anyMusical = true;
        }
        for (auto& [r, tr] : tracks) {
            std::sort(tr.notes.begin(), tr.notes.end());
            if (tr.hasMusical || !anyMusical) {
                expectedBySceneRole[idx].emplace(r, std::move(tr));
            }
        }
    }

    size_t introNotesVerified = 0;
    size_t endingNotesVerified = 0;

    // Walk ALL 15 scenes in emitted .stg to verify exact 1:1 raw KorgStyle parity AND zero ghost tracks/scenes!
    for (size_t i = 0; i < kElementMappings.size(); ++i) {
        const std::string elName = kElementMappings[i].name;
        auto* scene = findChild(*session, elName + ".scn");
        CHECK((label + " [raw-parity]: scene " + elName + ".scn exists").c_str(), scene != nullptr);
        if (!scene) continue;

        const auto expSceneIt = expectedBySceneRole.find(static_cast<int>(i));
        std::set<std::string> emittedPdcNames;
        for (auto& ch : scene->children) {
            if (ch.kind == roottree::Node::Branch && ch.name.size() > 4 &&
                ch.name.compare(ch.name.size() - 4, 4, ".pdc") == 0) {
                emittedPdcNames.insert(ch.name);
            }
        }

        if (expSceneIt == expectedBySceneRole.end()) {
            // Scene absent from raw KorgStyle must contain zero musical tracks.
            for (const auto& pdcName : emittedPdcNames) {
                auto* pdc = findChild(*scene, pdcName);
                auto* mid = pdc ? findChild(*pdc, "Main.mid") : nullptr;
                const auto parsed = mid ? parseLeafSmf(mid->payload) : ParsedLeafMidi{};
                CHECK((label + " [raw-parity]: absent scene " + elName + "/" + pdcName + " has zero ghost events").c_str(),
                      parsed.ok && parsed.notes.empty() && parsed.ccs.empty() && parsed.pitchBends.empty());
            }
            continue;
        }

        const auto [expNum, expDen, expLen] = expectedSceneMeta.at(static_cast<int>(i));
        std::set<std::string> expectedPdcNames;
        for (const auto& [role, expTrack] : expSceneIt->second) {
            const std::string pdcName = std::string(roleTrackName(role)) + ".pdc";
            expectedPdcNames.insert(pdcName);
            auto* pdc = findChild(*scene, pdcName);
            auto* mid = pdc ? findChild(*pdc, "Main.mid") : nullptr;
            CHECK((label + " [raw-parity]: " + elName + "/" + pdcName + "/Main.mid exists").c_str(), mid != nullptr);
            if (!mid) continue;

            const auto parsed = parseLeafSmf(mid->payload);
            CHECK((label + " [raw-parity]: " + elName + "/" + pdcName + " 384 PPQN & exact meter/length").c_str(),
                  parsed.ok && parsed.ppqn == 384 && parsed.timeSigNum == expNum &&
                      parsed.timeSigDen == expDen && parsed.endTick == expLen);
            CHECK((label + " [raw-parity]: " + elName + "/" + pdcName + " exact raw bank/PC").c_str(),
                  parsed.bankMsb == expTrack.bankMsb && parsed.bankLsb == expTrack.bankLsb &&
                      parsed.program == expTrack.program);
            CHECK((label + " [raw-parity]: " + elName + "/" + pdcName + " exact raw notes (tick/dur/pitch/vel)").c_str(),
                  parsed.notes == expTrack.notes);
            CHECK((label + " [raw-parity]: " + elName + "/" + pdcName + " exact raw CCs").c_str(),
                  parsed.ccs == expTrack.ccs);
            CHECK((label + " [raw-parity]: " + elName + "/" + pdcName + " exact raw PitchBends").c_str(),
                  parsed.pitchBends == expTrack.pitchBends);

            if (i <= 2) introNotesVerified += parsed.notes.size();
            if (i >= 12) endingNotesVerified += parsed.notes.size();
        }
        // Any extra .pdc in an active scene not in rawKorgStyle must have zero ghost musical events.
        for (const auto& pdcName : emittedPdcNames) {
            if (expectedPdcNames.count(pdcName)) continue;
            auto* pdc = findChild(*scene, pdcName);
            auto* mid = pdc ? findChild(*pdc, "Main.mid") : nullptr;
            const auto parsed = mid ? parseLeafSmf(mid->payload) : ParsedLeafMidi{};
            CHECK((label + " [raw-parity]: extra track " + elName + "/" + pdcName + " has zero ghost events").c_str(),
                  parsed.ok && parsed.notes.empty() && parsed.ccs.empty() && parsed.pitchBends.empty());
        }
    }

    if (verifyIntroEndingPresent) {
        CHECK((label + " [raw-parity]: authored Intro and Ending notes verified directly against raw KorgStyle").c_str(),
              introNotesVerified > 0 && endingNotesVerified > 0);
    }
}

void testEndToEndSyntheticSff1ToNativeStg() {
    std::printf("\n[Suite 1] E2E Synthetic SFF1 -> REFERENCE_TRANSLATOR_V1 -> CanonicalStyle -> Native .stg (Structural + Template)\n");

    const auto styBytes = buildSyntheticMultiElementSty();
    importers::sff1::Sff1Reader reader;
    const auto parsed = reader.parseBuffer(styBytes, "SYNTH_CCR06_MULTI_EL.sty");
    CHECK("SFF1 synthetic style parses cleanly", parsed.success);

    importers::sff1::Sff1ToUasfMapper mapper;
    const auto uasfRes = mapper.map(parsed);
    CHECK("SFF1 -> UASF succeeds with 8 sections", uasfRes.success && uasfRes.style.sections.size() == 8);

    MapOptions mapOpt = MapOptions::referenceTranslatorV1();
    mapOpt.route = routeFromCasm(parsed);
    mapOpt.section_tempos = sectionTemposFromSff1(parsed);
    const auto mapped = mapToKorg(uasfRes.style, mapOpt);
    CHECK("mapToKorg(referenceTranslatorV1()) succeeds", mapped.ok);
    CHECK("KorgStyle is 384 PPQN with 8 elements", mapped.style.ppqn == 384 && mapped.style.elements.size() == 8);
    CHECK("Intro/Ending ritardando baked by REFERENCE_TRANSLATOR_V1", mapped.report.rubato_elements_baked >= 2);

    // ── Mode 1: Structural Builder ──
    NativeStgBridgeOptions structOpts;
    structOpts.canonical.identity = "SynthCcr06";
    structOpts.canonical.provenance = "REFERENCE_TRANSLATOR_V1";
    structOpts.canonical.source = SourceKind::YamahaSff;

    const auto structRes = exportKorgStyleToNativeStg(mapped.style, mapped.report, structOpts);
    CHECK("Structural Builder exportKorgStyleToNativeStg succeeds", structRes.ok());
    CHECK("Structural Builder validateStgBytes passes", validateStgBytes(structRes.stgBytes).ok());
    CHECK("Structural Builder emitMode == StructuralBuilder",
          structRes.summary.emitMode == NativeStgEmitMode::StructuralBuilder);
    CHECK("Structural Builder epistemicLabel honest",
          structRes.summary.epistemicLabel == "STRUCTURALLY VALID - NOT VERIFIED ON A PA5X");
    CHECK("Structural Builder hardwareVerified == false", !structRes.summary.hardwareVerified);
    CHECK("Structural Builder l3Status == NOT_TESTED", structRes.summary.l3Status == "NOT_TESTED");
    CHECK("Structural Builder nativeSoundWriteHoldActive == true", structRes.summary.nativeSoundWriteHoldActive);
    CHECK("Structural Builder activeElementCount == 8", structRes.summary.activeElementCount == 8);
    CHECK("Structural Builder totalNoteCount > 0 & totalControlEventCount > 0",
          structRes.summary.totalNoteCount > 0 && structRes.summary.totalControlEventCount > 0);
    CHECK("Structural Builder diagnosticSmfBytes empty when emitDiagnosticSmf == false",
          structRes.diagnosticSmfBytes.empty());

    // Verify unresolved blockers & params are explicitly populated.
    std::set<std::string> paramNames;
    for (const auto& up : structRes.summary.unresolvedParams) paramNames.insert(up.name);
    CHECK("Unresolved params explicitly list CHORD_TABLE, CV2..CV6, NTT, Wrap, BassInv, GuitarMode, KorgSysExSubtypes",
          paramNames.count("CHORD_TABLE") == 1 &&
              paramNames.count("CV2..CV6") == 1 &&
              paramNames.count("NTT") == 1 &&
              paramNames.count("Wrap") == 1 &&
              paramNames.count("BassInv") == 1 &&
              paramNames.count("GuitarMode") == 1 &&
              paramNames.count("KorgSysExSubtypes") == 1);

    verifyStgLeavesMatchCanonical("Structural", structRes.stgBytes, structRes.canonicalStyle);
    verifyStgLeavesMatchRawKorgStyle("Structural", structRes.stgBytes, mapped.style, true);

    // Optional diagnostic SMF must NOT alter stgBytes.
    NativeStgBridgeOptions diagOpts = structOpts;
    diagOpts.emitDiagnosticSmf = true;
    const auto diagRes = exportKorgStyleToNativeStg(mapped.style, mapped.report, diagOpts);
    CHECK("emitDiagnosticSmf=true succeeds", diagRes.ok());
    CHECK("emitDiagnosticSmf=true produces valid Korg SMF in diagnosticSmfBytes",
          !diagRes.diagnosticSmfBytes.empty() &&
              diagRes.diagnosticSmfBytes.size() >= 4 &&
              std::memcmp(diagRes.diagnosticSmfBytes.data(), "MThd", 4) == 0);
    CHECK("emitDiagnosticSmf=true leaves stgBytes byte-for-byte identical",
          diagRes.stgBytes == structRes.stgBytes);

    // Determinism check (Structural Builder).
    const auto structRes2 = exportKorgStyleToNativeStg(mapped.style, mapped.report, structOpts);
    CHECK("Structural Builder determinism: identical stgBytes across repeated runs",
          structRes2.ok() && structRes2.stgBytes == structRes.stgBytes &&
              structRes2.summary.totalNoteCount == structRes.summary.totalNoteCount);

    // ── Mode 2: Template Patcher with NF-12A compatible minimal synthetic template ──
    auto tmplTree = roottree::parse(
        reinterpret_cast<const uint8_t*>(structRes.stgBytes.data()), structRes.stgBytes.size());
    CHECK("Template base RootTree parses", tmplTree.ok);
    std::string stcName;
    auto* tmplSession = findStyleSession(tmplTree.root, &stcName);
    CHECK("Template style session located", tmplSession != nullptr && !stcName.empty());

    // Add NF-12A verified-compatible XML metadata: matching Stage Tempo/Signature, neutral Track9Params,
    // uniform CV1-only CHORD_TABLE on Var1/Bass, and standard tick-0 GM2 System On reset header.
    const std::string kGm2ResetSysex("\xf0\x05\x7e\x7f\x09\x03\xf7", 7);
    auto* stageDesc = findChild(tmplTree.root, "StageDescription.xml");
    auto* var1Scn = findChild(*tmplSession, "Var1.scn");
    auto* var1Bass = var1Scn ? findChild(*var1Scn, "Bass.pdc") : nullptr;
    auto* intro1Scn = findChild(*tmplSession, "Intro1.scn");
    auto* intro1Drum = intro1Scn ? findChild(*intro1Scn, "Drum.pdc") : nullptr;
    CHECK("Template target scenes/tracks exist",
          stageDesc != nullptr && var1Bass != nullptr && intro1Drum != nullptr);

    {
        const auto pos = stageDesc->payload.find("</PARAMS>");
        CHECK("StageDescription.xml has </PARAMS>", pos != std::string::npos);
        stageDesc->payload.insert(pos,
            "    <Track9Params fxGroup=\"0\" mute=\"0\" />\n  ");
    }
    const std::string expectedStageXml = stageDesc->payload;

    auto* var1BassClipXml = findChild(*var1Bass, "ClipDescription.xml");
    CHECK("Var1/Bass ClipDescription.xml located", var1BassClipXml != nullptr);
    {
        CHECK("Var1/Bass ClipDescription.xml already carries uniform CV1 CHORD_TABLE",
              var1BassClipXml->payload.find("<CHORD_TABLE>") != std::string::npos);
        const auto pos = var1BassClipXml->payload.find("</PARAMS>");
        CHECK("Var1/Bass ClipDescription.xml has </PARAMS>", pos != std::string::npos);
        var1BassClipXml->payload.insert(pos, "    <Pitch transposition=\"0\" />\n  ");
    }
    const std::string expectedBassClipXml = var1BassClipXml->payload;

    auto* var1BassMid = findChild(*var1Bass, "Main.mid");
    CHECK("Template Var1/Bass/Main.mid located", var1BassMid != nullptr);
    {
        auto head = build::detail::head(true, 120);
        build::detail::select(head, {121, 0, 33});
        head.push_back({0, 6, kGm2ResetSysex});
        var1BassMid->payload = build::detail::smf(1, {build::detail::track(head, 3072),
                                                      build::detail::notesTrack({}, 3072)});
    }

    std::string templateBytes;
    std::string writeErr;
    CHECK("Template RootTree serializes cleanly", roottree::write(tmplTree.root, templateBytes, writeErr));
    CHECK("Template passes validateStgBytes before patching", validateStgBytes(templateBytes).ok());

    NativeStgBridgeOptions patchOpts = structOpts;
    patchOpts.templateBytes = templateBytes;

    const auto patchRes = exportKorgStyleToNativeStg(mapped.style, mapped.report, patchOpts);
    CHECK("Template Patcher exportKorgStyleToNativeStg succeeds", patchRes.ok());
    CHECK("Template Patcher emitMode == TemplatePatcher",
          patchRes.summary.emitMode == NativeStgEmitMode::TemplatePatcher);
    CHECK("Template Patcher validateStgBytes passes", validateStgBytes(patchRes.stgBytes).ok());
    CHECK("Template Patcher compatibility report audited and COMPATIBLE",
          patchRes.templateCompatibility.audited && patchRes.templateCompatibility.compatible &&
              patchRes.templateCompatibility.totalBlocked() == 0u);

    verifyStgLeavesMatchCanonical("TemplatePatcher", patchRes.stgBytes, patchRes.canonicalStyle);
    verifyStgLeavesMatchRawKorgStyle("TemplatePatcher", patchRes.stgBytes, mapped.style, true);

    // Verify compatible XML leaves and tick-0 GM2 reset header survived byte-for-byte!
    auto patchedTree = roottree::parse(
        reinterpret_cast<const uint8_t*>(patchRes.stgBytes.data()), patchRes.stgBytes.size());
    CHECK("Patched RootTree parses", patchedTree.ok);
    auto* pSession = findStyleSession(patchedTree.root);
    auto* pVar1Bass = findChild(*findChild(*pSession, "Var1.scn"), "Bass.pdc");
    auto* pStageDesc = findChild(patchedTree.root, "StageDescription.xml");
    auto* pVar1ClipXml = findChild(*pVar1Bass, "ClipDescription.xml");
    auto* pVar1BassMid = findChild(*pVar1Bass, "Main.mid");

    CHECK("Template Patcher preserves StageDescription.xml byte-for-byte",
          pStageDesc != nullptr && pStageDesc->payload == expectedStageXml);
    CHECK("Template Patcher preserves Var1/Bass/ClipDescription.xml (uniform CV1 CHORD_TABLE) byte-for-byte",
          pVar1ClipXml != nullptr && pVar1ClipXml->payload == expectedBassClipXml);

    const auto pVar1Parsed = parseLeafSmf(pVar1BassMid->payload);
    bool sysexPreserved = false;
    for (const auto& [trIdx, tick, raw] : pVar1Parsed.sysexes) {
        if (trIdx == 0 && tick == 0 && raw == kGm2ResetSysex) sysexPreserved = true;
    }
    CHECK("Template Patcher preserves tick-0 GM2 reset header at exact track/tick", sysexPreserved);

    // NF-12A Families 8 & 10: unverified Korg SysEx F0 42 7F 01 F7 and unknown OpaqueMeta.xml MUST be rejected fail-closed!
    {
        auto unkTree = roottree::parse(
            reinterpret_cast<const uint8_t*>(templateBytes.data()), templateBytes.size());
        auto* uBass = findChild(*findChild(*findStyleSession(unkTree.root), "Var1.scn"), "Bass.pdc");
        uBass->children.push_back(build::detail::leaf("OpaqueMeta.xml", "<PARAMS opaque_vendor_field=\"x\"/>"));
        std::string unkBytes, uErr;
        CHECK("Unverified OpaqueMeta.xml template serializes", roottree::write(unkTree.root, unkBytes, uErr));
        NativeStgBridgeOptions unkOpts = structOpts;
        unkOpts.templateBytes = unkBytes;
        const auto unkRes = exportKorgStyleToNativeStg(mapped.style, mapped.report, unkOpts);
        CHECK("NF-12A Family 10: unverified OpaqueMeta.xml rejected fail-closed with empty stgBytes",
              !unkRes.ok() && unkRes.error == BridgeError::TemplateCompatibilityBlocked && unkRes.stgBytes.empty());
    }
    {
        auto sxTree = roottree::parse(
            reinterpret_cast<const uint8_t*>(templateBytes.data()), templateBytes.size());
        auto* sxMid = findChild(*findChild(*findChild(*findStyleSession(sxTree.root), "Var1.scn"), "Bass.pdc"), "Main.mid");
        auto sxHead = build::detail::head(true, 120);
        build::detail::select(sxHead, {121, 0, 33});
        sxHead.push_back({0, 6, std::string("\xf0\x04\x42\x7f\x01\xf7", 6)});
        sxMid->payload = build::detail::smf(1, {build::detail::track(sxHead, 3072),
                                                build::detail::notesTrack({}, 3072)});
        std::string sxBytes, sxErr;
        CHECK("Unverified Korg SysEx template serializes", roottree::write(sxTree.root, sxBytes, sxErr));
        NativeStgBridgeOptions sxOpts = structOpts;
        sxOpts.templateBytes = sxBytes;
        const auto sxRes = exportKorgStyleToNativeStg(mapped.style, mapped.report, sxOpts);
        CHECK("NF-12A Family 8: unverified Korg F0 42 7F SysEx rejected fail-closed with empty stgBytes",
              !sxRes.ok() && sxRes.error == BridgeError::TemplateCompatibilityBlocked && sxRes.stgBytes.empty() &&
                  sxRes.templateCompatibility.sysexKorg7fCount == 1u);
    }

    // Collect exact patched Main.mid paths and verify verifyOpaqueLeavesPreserved() PASS.
    std::set<std::string> patchedPaths;
    for (size_t i = 0; i < patchRes.canonicalStyle.elements.size(); ++i) {
        const auto& el = patchRes.canonicalStyle.elements[i];
        if (!el.present) continue;
        for (const auto& track : el.cvs[0].tracks) {
            patchedPaths.insert("/Main.ssn/SongStyle1.scn/" + stcName + "/Main.ssn/" +
                                std::string(kElementMappings[i].name) + ".scn/" +
                                std::string(roleTrackName(track.role)) + ".pdc/Main.mid");
        }
    }
    CHECK("verifyOpaqueLeavesPreserved passes on full patched .stg",
          verifyOpaqueLeavesPreserved(templateBytes, patchRes.stgBytes, patchedPaths).ok());

    // Determinism check (Template Patcher).
    const auto patchRes2 = exportKorgStyleToNativeStg(mapped.style, mapped.report, patchOpts);
    CHECK("Template Patcher determinism: identical stgBytes across repeated runs",
          patchRes2.ok() && patchRes2.stgBytes == patchRes.stgBytes);
}

void testAll15MarkersAndAll8TrackRoles() {
    std::printf("\n[Suite 2] All 15 Korg Markers (I1..I3, V1..V4, F1..F4, BR, E1..E3) & All 8 Track Roles\n");

    const std::vector<std::string> markers = {
        "i1cv1", "i2cv1", "i3cv1",
        "v1cv1", "v2cv1", "v3cv1", "v4cv1",
        "f1cv1", "f2cv1", "f3cv1", "f4cv1",
        "br",
        "e1cv1", "e2cv1", "e3cv1"
    };

    KorgStyle s;
    s.ppqn = 384;
    s.mpqn = 500000;
    for (size_t m = 0; m < markers.size(); ++m) {
        Element el;
        el.marker = markers[m];
        el.num = 4;
        el.den = 4;
        el.length = 1536;
        for (uint8_t ch0 = 8; ch0 <= 15; ++ch0) {
            const bool isDrum = (ch0 == kDrumCh || ch0 == kPercCh);
            const uint8_t msb = isDrum ? 120u : 121u;
            const uint8_t lsb = 0u;
            const uint8_t pc = isDrum ? (ch0 == kDrumCh ? 0u : 8u)
                                      : static_cast<uint8_t>((ch0 - 8u) * 4u);
            el.events.push_back({0, static_cast<uint8_t>(0xB0u | ch0), 0, msb});
            el.events.push_back({0, static_cast<uint8_t>(0xB0u | ch0), 32, lsb});
            el.events.push_back({0, static_cast<uint8_t>(0xC0u | ch0), pc, 0});
            const uint8_t pitch = static_cast<uint8_t>(36u + (ch0 - 8u) * 3u + (m % 5u));
            el.events.push_back({0, static_cast<uint8_t>(0x90u | ch0), pitch, 96});
            el.events.push_back({384, static_cast<uint8_t>(0x80u | ch0), pitch, 0});
        }
        std::stable_sort(el.events.begin(), el.events.end(),
                         [](const Event& a, const Event& b) { return a.tick < b.tick; });
        s.elements.push_back(std::move(el));
    }

    const auto res = exportKorgStyleToNativeStg(s, MapReport{});
    CHECK("All 15 markers x 8 roles export succeeds", res.ok());
    CHECK("All 15 markers x 8 roles validateStgBytes passes", validateStgBytes(res.stgBytes).ok());
    CHECK("Summary reports 15 active elements, 120 active tracks, 120 notes",
          res.summary.activeElementCount == 15 &&
              res.summary.activeTrackCount == 120 &&
              res.summary.totalNoteCount == 120);
    verifyStgLeavesMatchCanonical("All15x8", res.stgBytes, res.canonicalStyle);
    verifyStgLeavesMatchRawKorgStyle("All15x8", res.stgBytes, s, true);
}

void testRepoSyntheticFixtureEndToEnd() {
    std::printf("\n[Suite 3] In-Repo Synthetic Fixture (SYNTH_FULL_SFF2.sty) E2E Bridge\n");

    const fs::path fixturePath = fs::path(REPO_DIR) / "fixtures" / "synthetic" / "SYNTH_FULL_SFF2.sty";
    std::ifstream in(fixturePath, std::ios::binary);
    CHECK("SYNTH_FULL_SFF2.sty fixture exists", static_cast<bool>(in));
    if (!in) return;

    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), {});
    importers::sff1::Sff1Reader reader;
    const auto parsed = reader.parseBuffer(bytes, "SYNTH_FULL_SFF2.sty");
    CHECK("SYNTH_FULL_SFF2.sty parses cleanly", parsed.success);

    importers::sff1::Sff1ToUasfMapper mapper;
    const auto uasfRes = mapper.map(parsed);
    CHECK("SYNTH_FULL_SFF2.sty -> UASF succeeds", uasfRes.success);
    MapOptions opt = MapOptions::referenceTranslatorV1();
    opt.route = routeFromCasm(parsed);
    opt.section_tempos = sectionTemposFromSff1(parsed);
    const auto mapped = mapToKorg(uasfRes.style, opt);
    CHECK("SYNTH_FULL_SFF2.sty mapToKorg(referenceTranslatorV1()) succeeds", mapped.ok);

    const auto stgRes = exportKorgStyleToNativeStg(mapped.style, mapped.report);
    CHECK("SYNTH_FULL_SFF2.sty exportKorgStyleToNativeStg succeeds", stgRes.ok());
    CHECK("SYNTH_FULL_SFF2.sty validateStgBytes passes", validateStgBytes(stgRes.stgBytes).ok());
    verifyStgLeavesMatchCanonical("SYNTH_FULL_SFF2", stgRes.stgBytes, stgRes.canonicalStyle, false);
    verifyStgLeavesMatchRawKorgStyle("SYNTH_FULL_SFF2", stgRes.stgBytes, mapped.style, true);
}

void testAdversarialFailClosedGates() {
    std::printf("\n[Suite 4] Adversarial Fail-Closed Tests (HOLD, Mid-Clip Bank, Cross-Contamination, Multi-CV, Disguised SMF)\n");

    // 1. User-bank MSB 121, LSB 64..75 (boundary LSB 64 and LSB 75)
    for (uint8_t lsb : {uint8_t{64}, uint8_t{75}}) {
        KorgStyle s = makeMinimalValidKorgStyle();
        for (auto& ev : s.elements[0].events) {
            if ((ev.status & 0x0Fu) == kBassCh && (ev.status & 0xF0u) == 0xB0u && ev.d1 == 32) {
                ev.d2 = lsb;
            }
        }
        const auto res = exportKorgStyleToNativeStg(s, MapReport{});
        CHECK(("User-bank MSB 121 LSB " + std::to_string(lsb) + " rejected with empty stgBytes").c_str(),
              !res.ok() && res.error == BridgeError::UserBankRejected && res.stgBytes.empty());
    }

    // 2. User-bank MSB 120, LSB 64..75 (Drum UserDK)
    for (uint8_t lsb : {uint8_t{64}, uint8_t{69}, uint8_t{75}}) {
        KorgStyle s = makeMinimalValidKorgStyle();
        for (auto& ev : s.elements[0].events) {
            if ((ev.status & 0x0Fu) == kDrumCh && (ev.status & 0xF0u) == 0xB0u && ev.d1 == 32) {
                ev.d2 = lsb;
            }
        }
        const auto res = exportKorgStyleToNativeStg(s, MapReport{});
        CHECK(("User-bank Drum MSB 120 LSB " + std::to_string(lsb) + " rejected with empty stgBytes").c_str(),
              !res.ok() && res.error == BridgeError::UserBankRejected && res.stgBytes.empty());
    }

    // 3. CanonicalStyle with isUserBank = true (even with non-user MSB/LSB)
    {
        const auto valid = buildCanonicalStyleFromKorgStyle(makeMinimalValidKorgStyle(), MapReport{});
        CHECK("Baseline canonical build succeeds", valid.ok());
        CanonicalStyle flagged = valid.canonicalStyle;
        flagged.elements[3].cvs[0].tracks[0].sound.isUserBank = true;
        const auto res = exportCanonicalStyleToNativeStg(flagged);
        CHECK("CanonicalStyle isUserBank=true rejected with empty stgBytes",
              !res.ok() && res.error == BridgeError::UserBankRejected && res.stgBytes.empty());
    }

    // 4. In-clip CC0/CC32 User-bank switch at tick > 0
    {
        KorgStyle s = makeMinimalValidKorgStyle();
        s.elements[0].events.push_back({192, static_cast<uint8_t>(0xB0u | kBassCh), 0, 121});
        s.elements[0].events.push_back({192, static_cast<uint8_t>(0xB0u | kBassCh), 32, 64});
        std::stable_sort(s.elements[0].events.begin(), s.elements[0].events.end(),
                         [](const Event& a, const Event& b) { return a.tick < b.tick; });
        const auto res = exportKorgStyleToNativeStg(s, MapReport{});
        CHECK("Mid-clip User-bank CC0/CC32 rejected with empty stgBytes",
              !res.ok() && res.error == BridgeError::MidClipBankSwitchRejected && res.stgBytes.empty());
    }

    // 5. Mid-clip factory bank switch at tick > 0
    {
        KorgStyle s = makeMinimalValidKorgStyle();
        s.elements[0].events.push_back({384, static_cast<uint8_t>(0xB0u | kBassCh), 0, 121});
        s.elements[0].events.push_back({384, static_cast<uint8_t>(0xB0u | kBassCh), 32, 2});
        std::stable_sort(s.elements[0].events.begin(), s.elements[0].events.end(),
                         [](const Event& a, const Event& b) { return a.tick < b.tick; });
        const auto res = exportKorgStyleToNativeStg(s, MapReport{});
        CHECK("Mid-clip factory CC0/CC32 bank switch rejected with empty stgBytes",
              !res.ok() && res.error == BridgeError::MidClipBankSwitchRejected && res.stgBytes.empty());
    }

    // 6. In-clip CC0 injected directly into CanonicalStyle::events
    {
        const auto valid = buildCanonicalStyleFromKorgStyle(makeMinimalValidKorgStyle(), MapReport{});
        CanonicalStyle injected = valid.canonicalStyle;
        CanonicalEvent badCc;
        badCc.kind = EventKind::ControlChange;
        badCc.tick = 192;
        badCc.channel = 9;
        badCc.controller = 0;
        badCc.value = 121;
        injected.elements[3].cvs[0].tracks[0].events.push_back(badCc);
        const auto res = exportCanonicalStyleToNativeStg(injected);
        CHECK("CanonicalStyle in-clip CC0 rejected with empty stgBytes",
              !res.ok() && res.error == BridgeError::MidClipBankSwitchRejected && res.stgBytes.empty());
    }

    // 7. Unknown/missing bank/program (KorgStyle missing PC, out-of-range PC > 127)
    {
        KorgStyle s = makeMinimalValidKorgStyle();
        s.elements[0].events.erase(
            std::remove_if(s.elements[0].events.begin(), s.elements[0].events.end(),
                           [](const Event& e) {
                               return (e.status & 0x0Fu) == kBassCh && (e.status & 0xF0u) == 0xC0u;
                           }),
            s.elements[0].events.end());
        const auto res = exportKorgStyleToNativeStg(s, MapReport{});
        CHECK("KorgStyle missing tick-0 Program Change rejected with empty stgBytes",
              !res.ok() && res.error == BridgeError::UnresolvedSoundSelection && res.stgBytes.empty());
    }
    {
        KorgStyle s = makeMinimalValidKorgStyle();
        for (auto& ev : s.elements[0].events) {
            if ((ev.status & 0x0Fu) == kBassCh && (ev.status & 0xF0u) == 0xC0u) {
                ev.d1 = 128; // out-of-range > 127
            }
        }
        const auto res = exportKorgStyleToNativeStg(s, MapReport{});
        CHECK("KorgStyle out-of-range PC=128 rejected with empty stgBytes",
              !res.ok() && res.error == BridgeError::UnresolvedSoundSelection && res.stgBytes.empty());
    }

    // 8. CanonicalStyle selectionKnown=false, negative bankMsb, bankLsb > 127
    {
        const auto valid = buildCanonicalStyleFromKorgStyle(makeMinimalValidKorgStyle(), MapReport{});
        CanonicalStyle unknown = valid.canonicalStyle;
        unknown.elements[3].cvs[0].tracks[0].sound.selectionKnown = false;
        const auto res1 = exportCanonicalStyleToNativeStg(unknown);
        CHECK("CanonicalStyle selectionKnown=false rejected with empty stgBytes",
              !res1.ok() && res1.error == BridgeError::UnresolvedSoundSelection && res1.stgBytes.empty());

        CanonicalStyle neg = valid.canonicalStyle;
        neg.elements[3].cvs[0].tracks[0].sound.bankMsb = -1;
        const auto res2 = exportCanonicalStyleToNativeStg(neg);
        CHECK("CanonicalStyle negative bankMsb rejected with empty stgBytes",
              !res2.ok() && res2.error == BridgeError::UnresolvedSoundSelection && res2.stgBytes.empty());

        CanonicalStyle high = valid.canonicalStyle;
        high.elements[3].cvs[0].tracks[0].sound.program = 128;
        const auto res3 = exportCanonicalStyleToNativeStg(high);
        CHECK("CanonicalStyle program > 127 rejected with empty stgBytes",
              !res3.ok() && res3.error == BridgeError::UnresolvedSoundSelection && res3.stgBytes.empty());
    }

    // 9. Drum/Melodic bank cross-contamination (Drum with MSB 121; Melodic Bass with MSB 120)
    {
        KorgStyle s = makeMinimalValidKorgStyle();
        for (auto& ev : s.elements[0].events) {
            if ((ev.status & 0x0Fu) == kDrumCh && (ev.status & 0xF0u) == 0xB0u && ev.d1 == 0) {
                ev.d2 = 121; // Melodic MSB on Drum track!
            }
        }
        const auto res = exportKorgStyleToNativeStg(s, MapReport{});
        CHECK("Drum track with melodic MSB 121 rejected with empty stgBytes",
              !res.ok() && res.error == BridgeError::BankRoleCrossContamination && res.stgBytes.empty());
    }
    {
        KorgStyle s = makeMinimalValidKorgStyle();
        for (auto& ev : s.elements[0].events) {
            if ((ev.status & 0x0Fu) == kBassCh && (ev.status & 0xF0u) == 0xB0u && ev.d1 == 0) {
                ev.d2 = 120; // Drum MSB on Melodic Bass track!
            }
        }
        const auto res = exportKorgStyleToNativeStg(s, MapReport{});
        CHECK("Melodic Bass track with drum MSB 120 rejected with empty stgBytes",
              !res.ok() && res.error == BridgeError::BankRoleCrossContamination && res.stgBytes.empty());
    }
    {
        const auto valid = buildCanonicalStyleFromKorgStyle(makeMinimalValidKorgStyle(), MapReport{});
        CanonicalStyle cross = valid.canonicalStyle;
        cross.elements[3].cvs[0].tracks[0].sound.bankMsb = 120; // Bass (role 1) with MSB 120
        const auto res = exportCanonicalStyleToNativeStg(cross);
        CHECK("CanonicalStyle melodic role with MSB 120 rejected with empty stgBytes",
              !res.ok() && res.error == BridgeError::BankRoleCrossContamination && res.stgBytes.empty());
    }

    // 10. Multi-CV (CV2 present) -> fail-closed with explicit unresolved blocker and empty stgBytes
    {
        KorgStyle s = makeMinimalValidKorgStyle();
        Element v1cv2 = s.elements[0];
        v1cv2.marker = "v1cv2";
        s.elements.push_back(std::move(v1cv2));
        const auto res = exportKorgStyleToNativeStg(s, MapReport{});
        bool hasCvBlocker = false;
        for (const auto& up : res.summary.unresolvedParams) {
            if (up.name == "CV2..CV6" && up.scope == "v1cv2") hasCvBlocker = true;
        }
        CHECK("Multi-CV v1cv2 in KorgStyle rejected fail-closed with CV2..CV6 blocker and empty stgBytes",
              !res.ok() && res.error == BridgeError::MultiCvUnresolved && res.stgBytes.empty() && hasCvBlocker);
    }
    {
        const auto valid = buildCanonicalStyleFromKorgStyle(makeMinimalValidKorgStyle(), MapReport{});
        CanonicalStyle multiCv = valid.canonicalStyle;
        CanonicalCv cv2 = multiCv.elements[3].cvs[0];
        cv2.cvIndex = 2;
        multiCv.elements[3].cvs.push_back(std::move(cv2));
        const auto res = exportCanonicalStyleToNativeStg(multiCv);
        CHECK("Multi-CV CV2 in CanonicalStyle rejected fail-closed with empty stgBytes",
              !res.ok() && res.error == BridgeError::MultiCvUnresolved && res.stgBytes.empty());
    }

    // 11. Raw SMF/MIDI bytes passed to validateStgBytes() -> rejected (never accepted as .stg)
    {
        const KorgStyle s = makeMinimalValidKorgStyle();
        const auto smfWrite = exporters::korg::write(s);
        CHECK("exporters::korg::write produces valid raw SMF bytes", smfWrite.ok && !smfWrite.bytes.empty());
        const std::string rawSmf(reinterpret_cast<const char*>(smfWrite.bytes.data()), smfWrite.bytes.size());
        const auto val = validateStgBytes(rawSmf);
        CHECK("Raw SMF/MIDI bytes rejected by validateStgBytes as DisguisedMidiRejected",
              !val.ok() && val.code == StgValidationCode::DisguisedMidiRejected);
    }

    // 12. Forbidden sound artifact (.PCG / RAM.KMP / PCM/ / USERDK / OC31) rejected by validateStgBytes()
    {
        const auto baseline = exportKorgStyleToNativeStg(makeMinimalValidKorgStyle(), MapReport{});
        CHECK("Baseline valid .stg built for artifact injection tests", baseline.ok());

        auto checkRejectedLeaf = [&](const std::string& leafName, const std::string& payload) {
            auto t = roottree::parse(
                reinterpret_cast<const uint8_t*>(baseline.stgBytes.data()), baseline.stgBytes.size());
            t.root.children.push_back(build::detail::leaf(leafName, payload));
            std::string mutated, err;
            const bool wrote = roottree::write(t.root, mutated, err);
            const auto val = validateStgBytes(mutated);
            CHECK(("validateStgBytes rejects forbidden artifact leaf '" + leafName + "'").c_str(),
                  wrote && !val.ok());
        };
        checkRejectedLeaf("USER01.PCG", "dummy");
        checkRejectedLeaf("RAM.KMP", "dummy");
        checkRejectedLeaf("USERDK01.PCG", "dummy");
        checkRejectedLeaf("Sample.pcm", "dummy");
        checkRejectedLeaf("OpaqueBlob.bin", std::string("OC31\x00\x00\x00\x04test", 12));
    }
}

void testRound1AuditRegressions() {
    std::printf("\n[Suite 5] Round-1 Cross-Model Audit Regressions (P1-1..P1-4, P2-1)\n");

    auto makeBassOnlyKorgStyle = [](uint8_t num = 4, uint8_t den = 4, uint32_t len = 1536, uint16_t ppqn = 384) {
        KorgStyle s;
        s.ppqn = ppqn;
        s.mpqn = 500000;
        Element v1;
        v1.marker = "v1cv1";
        v1.num = num;
        v1.den = den;
        v1.length = len;
        v1.events.push_back({0, static_cast<uint8_t>(0xB0u | kBassCh), 0, 121});
        v1.events.push_back({0, static_cast<uint8_t>(0xB0u | kBassCh), 32, 0});
        v1.events.push_back({0, static_cast<uint8_t>(0xC0u | kBassCh), 33, 0});
        v1.events.push_back({0, static_cast<uint8_t>(0x90u | kBassCh), 36, 100});
        v1.events.push_back({static_cast<uint32_t>(ppqn), static_cast<uint8_t>(0x80u | kBassCh), 36, 0});
        s.elements.push_back(std::move(v1));
        return s;
    };

    // P1-1: Exporting a bass-only style over a template with Bass+Drum retains unrelated drum notes -> MUST fail closed.
    {
        const auto bassDrumTmpl = exportKorgStyleToNativeStg(makeMinimalValidKorgStyle(), MapReport{});
        CHECK("P1-1: baseline Bass+Drum template built", bassDrumTmpl.ok());

        NativeStgBridgeOptions opts;
        opts.templateBytes = bassDrumTmpl.stgBytes;
        const auto res = exportKorgStyleToNativeStg(makeBassOnlyKorgStyle(), MapReport{}, opts);
        CHECK("P1-1: bass-only source over Bass+Drum template rejected fail-closed with empty stgBytes",
              !res.ok() && res.error == BridgeError::TemplateCoverageMismatch && res.stgBytes.empty());
    }
    // P1-1b: Exporting a Var1-only style over a template that also contains non-empty Var2 -> MUST fail closed.
    {
        KorgStyle twoVar = makeMinimalValidKorgStyle();
        Element v2 = twoVar.elements[0];
        v2.marker = "v2cv1";
        twoVar.elements.push_back(std::move(v2));
        const auto twoVarTmpl = exportKorgStyleToNativeStg(twoVar, MapReport{});
        CHECK("P1-1b: baseline Var1+Var2 template built", twoVarTmpl.ok());

        NativeStgBridgeOptions opts;
        opts.templateBytes = twoVarTmpl.stgBytes;
        const auto res = exportKorgStyleToNativeStg(makeMinimalValidKorgStyle(), MapReport{}, opts);
        CHECK("P1-1b: Var1-only source over Var1+Var2 template rejected fail-closed with empty stgBytes",
              !res.ok() && res.error == BridgeError::TemplateCoverageMismatch && res.stgBytes.empty());
    }

    // P1-2: Missing target element/track in template MUST always fail closed (no non-strict silent omission).
    {
        const auto bassOnlyTmpl = exportKorgStyleToNativeStg(makeBassOnlyKorgStyle(), MapReport{});
        CHECK("P1-2: baseline Bass-only template built", bassOnlyTmpl.ok());

        NativeStgBridgeOptions opts;
        opts.templateBytes = bassOnlyTmpl.stgBytes;
        const auto res = exportKorgStyleToNativeStg(makeMinimalValidKorgStyle(), MapReport{}, opts);
        CHECK("P1-2: Bass+Drum source over Bass-only template rejected fail-closed with empty stgBytes",
              !res.ok() && res.error == BridgeError::TemplateCoverageMismatch && res.stgBytes.empty());
    }
    {
        const auto var1OnlyTmpl = exportKorgStyleToNativeStg(makeMinimalValidKorgStyle(), MapReport{});
        KorgStyle var1And2 = makeMinimalValidKorgStyle();
        Element v2 = var1And2.elements[0];
        v2.marker = "v2cv1";
        var1And2.elements.push_back(std::move(v2));

        NativeStgBridgeOptions opts;
        opts.templateBytes = var1OnlyTmpl.stgBytes;
        const auto res = exportKorgStyleToNativeStg(var1And2, MapReport{}, opts);
        CHECK("P1-2b: Var1+Var2 source over Var1-only template rejected fail-closed with empty stgBytes",
              !res.ok() && res.error == BridgeError::TemplateCoverageMismatch && res.stgBytes.empty());
    }

    // P1-3: 3/4 source patched onto 4/4 template MUST fail closed in BOTH exportKorgStyleToNativeStg and patchStgTemplate.
    {
        const auto tmpl44 = exportKorgStyleToNativeStg(makeBassOnlyKorgStyle(4, 4, 1536), MapReport{});
        CHECK("P1-3: baseline 4/4 template built", tmpl44.ok());

        const KorgStyle src34 = makeBassOnlyKorgStyle(3, 4, 1152);
        NativeStgBridgeOptions opts;
        opts.templateBytes = tmpl44.stgBytes;
        const auto bridgeRes = exportKorgStyleToNativeStg(src34, MapReport{}, opts);
        CHECK("P1-3: 3/4 source over 4/4 template rejected by exportKorgStyleToNativeStg with empty stgBytes",
              !bridgeRes.ok() && bridgeRes.error == BridgeError::TemplateMeterMismatch && bridgeRes.stgBytes.empty());

        const auto canon34 = buildCanonicalStyleFromKorgStyle(src34, MapReport{});
        CHECK("P1-3: 3/4 CanonicalStyle builds cleanly", canon34.ok());
        const auto rawPatchRes = patchStgTemplate(tmpl44.stgBytes, canon34.canonicalStyle, true);
        CHECK("P1-3: 3/4 source over 4/4 template rejected directly by patchStgTemplate with empty bytes",
              !rawPatchRes.ok() && rawPatchRes.error == StgBuildError::InvalidTemplate && rawPatchRes.bytes.empty());
    }

    // P1-4: Structurally valid template with USERDK or OC31 opaque leaf MUST be rejected unconditionally.
    {
        const auto base = exportKorgStyleToNativeStg(makeBassOnlyKorgStyle(), MapReport{});
        CHECK("P1-4: baseline Bass-only .stg built", base.ok());

        auto checkTemplateOpaqueArtifactRejected = [&](const std::string& leafName, const std::string& payload) {
            auto t = roottree::parse(reinterpret_cast<const uint8_t*>(base.stgBytes.data()), base.stgBytes.size());
            auto* session = findStyleSession(t.root);
            auto* var1Bass = findChild(*findChild(*session, "Var1.scn"), "Bass.pdc");
            var1Bass->children.push_back(build::detail::leaf(leafName, payload));
            std::string tmplBytes, err;
            const bool wrote = roottree::write(t.root, tmplBytes, err);

            NativeStgBridgeOptions opts;
            opts.templateBytes = tmplBytes;
            const auto res = exportKorgStyleToNativeStg(makeBassOnlyKorgStyle(), MapReport{}, opts);
            CHECK(("P1-4: template with opaque leaf '" + leafName + "' rejected unconditionally with empty stgBytes").c_str(),
                  wrote && !res.ok() && res.error == BridgeError::ForbiddenSoundArtifactDetected && res.stgBytes.empty());
        };

        checkTemplateOpaqueArtifactRejected("USERDK_opaque.xml", "<PARAMS tag=\"1\"/>");
        checkTemplateOpaqueArtifactRejected("OC31_opaque.xml", "<PARAMS tag=\"1\"/>");
        checkTemplateOpaqueArtifactRejected("OpaqueRef.xml", "<PARAMS file=\"SOUND/USERDK01.PCG\"/>");
        checkTemplateOpaqueArtifactRejected("OpaqueBin.dat", std::string("OC31\x00\x00\x00\x04body", 12));

        // Round-2 Audit P1-2 regressions: PCM/, PCM\, .KSF, .KMP, .PCM references in opaque XML/text leaves.
        checkTemplateOpaqueArtifactRejected("SampleRefKsf.xml", "<PARAMS file=\"PCM/SAMPLE.KSF\"/>");
        checkTemplateOpaqueArtifactRejected("SampleRefBackslash.xml", "<PARAMS file=\"PCM\\SAMPLE.PCM\"/>");
        checkTemplateOpaqueArtifactRejected("SampleRefKmp.xml", "<PARAMS file=\"BANK/CUSTOM.KMP\"/>");
        checkTemplateOpaqueArtifactRejected("SampleRefRamKmp.xml", "<PARAMS file=\"RAM.KMP\"/>");
        checkTemplateOpaqueArtifactRejected("SampleRefPcm.xml", "<PARAMS file=\"AUDIO/HIT.PCM\"/>");
        checkTemplateOpaqueArtifactRejected("SampleDirRef.xml", "<PARAMS dir=\"PCM/\"/>");
        checkTemplateOpaqueArtifactRejected("OpaqueText.txt", "sample=PCM/SAMPLE.KSF");

        // Round-4 Audit P1 regressions: XML character reference obfuscation & comment-split tokens.
        checkTemplateOpaqueArtifactRejected("EntityDecKsf.xml", "<PARAMS file=\"P&#67;M/SAMPLE&#46;KSF\"/>");
        checkTemplateOpaqueArtifactRejected("EntityHexKsf.xml", "<PARAMS file=\"P&#x43;M/SAMPLE&#x2E;KSF\"/>");
        checkTemplateOpaqueArtifactRejected("EntityHexUserdk.xml", "<PARAMS file=\"&#x55;SERDK\"/>");
        checkTemplateOpaqueArtifactRejected("EntityDecOc31.xml", "<PARAMS file=\"O&#67;31\"/>");
        checkTemplateOpaqueArtifactRejected("CommentSplit.xml", "<PARAMS><ref>PCM<!--x-->/SAMPLE.KSF</ref></PARAMS>");
        checkTemplateOpaqueArtifactRejected("CommentAndEntitySplit.xml", "<PARAMS><ref>P&#67;M<!--x-->/SAMPLE&#46;KSF</ref></PARAMS>");
        checkTemplateOpaqueArtifactRejected("LeadingZeroEntity.txt", "file=P&#000000000000000067;M/SAMPLE&#000000000000000046;KSF");

        // Round-3 Audit P2 regression: benign mid-word text (e.g. ADPCM/, LPCM/, .pcmx, doc310,
        // including entity-encoded AD&#80;CM/decoder) MUST NOT trigger HOLD false positives in validateStgBytes(),
        // while NF-12A Family 10 cleanly rejects the unknown extra leaf as TemplateCompatibilityBlocked (NOT ForbiddenSoundArtifactDetected).
        auto checkTemplateBenignOpaqueLeafNoHoldFalsePositive = [&](const std::string& leafName, const std::string& payload) {
            auto t = roottree::parse(reinterpret_cast<const uint8_t*>(base.stgBytes.data()), base.stgBytes.size());
            auto* session = findStyleSession(t.root);
            auto* var1Bass = findChild(*findChild(*session, "Var1.scn"), "Bass.pdc");
            var1Bass->children.push_back(build::detail::leaf(leafName, payload));
            std::string tmplBytes, err;
            const bool wrote = roottree::write(t.root, tmplBytes, err);

            CHECK(("R3-P2: validateStgBytes has zero HOLD false positive on benign token leaf '" + leafName + "'").c_str(),
                  wrote && validateStgBytes(tmplBytes).ok());

            NativeStgBridgeOptions opts;
            opts.templateBytes = tmplBytes;
            const auto res = exportKorgStyleToNativeStg(makeBassOnlyKorgStyle(), MapReport{}, opts);
            CHECK(("NF-12A F10: unknown extra leaf '" + leafName + "' rejected as TemplateCompatibilityBlocked (not HOLD)").c_str(),
                  !res.ok() && res.error == BridgeError::TemplateCompatibilityBlocked && res.stgBytes.empty());
        };

        checkTemplateBenignOpaqueLeafNoHoldFalsePositive("BenignAdpcm.xml", "<PARAMS comment=\"ADPCM/decoder documentation\"/>");
        checkTemplateBenignOpaqueLeafNoHoldFalsePositive("BenignEntityAdpcm.xml", "<PARAMS comment=\"AD&#80;CM/decoder\"/>");
        checkTemplateBenignOpaqueLeafNoHoldFalsePositive("BenignTokens.xml", "<PARAMS note=\"LPCM\\codec ext=.pcmx ref=doc310 myuserdkinfo\"/>");

        // Round-5 Audit P2 regression: strictly O(N) performance on 400 KB adversarial opaque binary
        // leaves filled with '&', unclosed '<!--', or unclosed '<?' (must finish well under 2000 ms).
        auto checkLinearTimeLargeOpaqueLeaf = [&](const std::string& leafName, const std::string& payload) {
            auto t = roottree::parse(reinterpret_cast<const uint8_t*>(base.stgBytes.data()), base.stgBytes.size());
            auto* session = findStyleSession(t.root);
            auto* var1Bass = findChild(*findChild(*session, "Var1.scn"), "Bass.pdc");
            var1Bass->children.push_back(build::detail::leaf(leafName, payload));
            std::string tmplBytes, err;
            const bool wrote = roottree::write(t.root, tmplBytes, err);

            const auto t0 = std::chrono::steady_clock::now();
            const auto val = validateStgBytes(tmplBytes);
            NativeStgBridgeOptions opts;
            opts.templateBytes = tmplBytes;
            const auto res = exportKorgStyleToNativeStg(makeBassOnlyKorgStyle(), MapReport{}, opts);
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - t0)
                                .count();
            CHECK(("R5-P2: 400 KB opaque leaf '" + leafName + "' completes in linear time (<2000ms), passes HOLD scan, blocked as Unknown").c_str(),
                  wrote && val.ok() && !res.ok() &&
                      res.error == BridgeError::TemplateCompatibilityBlocked && ms < 2000);
        };

        checkLinearTimeLargeOpaqueLeaf("Amp400k.bin", std::string(400u * 1024u, '&'));
        {
            std::string unclosedComments;
            unclosedComments.reserve(400u * 1024u);
            for (size_t i = 0; i < 100u * 1024u; ++i) unclosedComments += "<!--";
            checkLinearTimeLargeOpaqueLeaf("Comment400k.bin", unclosedComments);
        }
        {
            std::string unclosedPis;
            unclosedPis.reserve(400u * 1024u);
            for (size_t i = 0; i < 200u * 1024u; ++i) unclosedPis += "<?";
            checkLinearTimeLargeOpaqueLeaf("Pi400k.bin", unclosedPis);
        }
    }

    // Round-2 Audit P1-1 regression: Unmatched template Drum track containing ONLY tick-0 bank/PC +
    // tick-100 Korg SysEx (or tick-100 channel event, zero notes) MUST fail closed with empty stgBytes.
    {
        const auto bassDrumTmpl = exportKorgStyleToNativeStg(makeMinimalValidKorgStyle(), MapReport{});
        CHECK("R2-P1-1: baseline Bass+Drum template built", bassDrumTmpl.ok());

        // Case A: unmatched Drum track has ONLY tick-0 bank/PC + tick-100 Korg SysEx (zero notes).
        {
            auto t = roottree::parse(
                reinterpret_cast<const uint8_t*>(bassDrumTmpl.stgBytes.data()), bassDrumTmpl.stgBytes.size());
            auto* session = findStyleSession(t.root);
            auto* drumMid = findChild(*findChild(*findChild(*session, "Var1.scn"), "Drum.pdc"), "Main.mid");
            auto head = build::detail::head(true, 120);
            build::detail::select(head, {120, 0, 0});
            head.push_back({100, 6, std::string("\xf0\x04\x42\x7f\x01\xf7", 6)});
            drumMid->payload = build::detail::smf(1, {build::detail::track(head, 1536),
                                                      build::detail::notesTrack({}, 1536)});
            std::string tmplBytes, err;
            const bool wrote = roottree::write(t.root, tmplBytes, err);
            CHECK("R2-P1-1: SysEx-only unmatched Drum template is structurally valid before export",
                  wrote && validateStgBytes(tmplBytes).ok());

            NativeStgBridgeOptions opts;
            opts.templateBytes = tmplBytes;
            const auto res = exportKorgStyleToNativeStg(makeBassOnlyKorgStyle(), MapReport{}, opts);
            CHECK("R2-P1-1: bass-only source over template with SysEx-only unmatched Drum track rejected with empty stgBytes",
                  !res.ok() && res.error == BridgeError::TemplateCoverageMismatch && res.stgBytes.empty());
        }

        // Case B: unmatched Drum track has ONLY tick-0 bank/PC + tick-100 Program Change (zero notes).
        {
            auto t = roottree::parse(
                reinterpret_cast<const uint8_t*>(bassDrumTmpl.stgBytes.data()), bassDrumTmpl.stgBytes.size());
            auto* session = findStyleSession(t.root);
            auto* drumMid = findChild(*findChild(*findChild(*session, "Var1.scn"), "Drum.pdc"), "Main.mid");
            auto head = build::detail::head(true, 120);
            build::detail::select(head, {120, 0, 0});
            head.push_back({100, 5, {char(0xC0), char(1)}});
            drumMid->payload = build::detail::smf(1, {build::detail::track(head, 1536),
                                                      build::detail::notesTrack({}, 1536)});
            std::string tmplBytes, err;
            const bool wrote = roottree::write(t.root, tmplBytes, err);
            CHECK("R2-P1-1b: tick-100 PC unmatched Drum template is structurally valid before export",
                  wrote && validateStgBytes(tmplBytes).ok());

            NativeStgBridgeOptions opts;
            opts.templateBytes = tmplBytes;
            const auto res = exportKorgStyleToNativeStg(makeBassOnlyKorgStyle(), MapReport{}, opts);
            CHECK("R2-P1-1b: bass-only source over template with tick-100 PC unmatched Drum track rejected with empty stgBytes",
                  !res.ok() && res.error == BridgeError::TemplateCoverageMismatch && res.stgBytes.empty());
        }
    }

    // P2-1: Non-384 PPQN exact integer scaling enforcement (reject fractional ticks/lengths; accept lossless integer scaling).
    {
        // 480 PPQN with note starting at tick 1 -> (1 * 384) % 480 != 0 -> MUST fail closed.
        KorgStyle fracTick = makeBassOnlyKorgStyle(4, 4, 1920, 480);
        for (auto& ev : fracTick.elements[0].events) {
            if ((ev.status & 0xF0u) == 0x90u) ev.tick = 1;
        }
        std::stable_sort(fracTick.elements[0].events.begin(), fracTick.elements[0].events.end(),
                         [](const Event& a, const Event& b) { return a.tick < b.tick; });
        NativeStgBridgeOptions opts;
        opts.canonical.require384Ppqn = false;
        const auto resFrac = exportKorgStyleToNativeStg(fracTick, MapReport{}, opts);
        CHECK("P2-1: 480 PPQN tick-1 event rejected fail-closed with NonIntegralPpqnScaling and empty stgBytes",
              !resFrac.ok() && resFrac.error == BridgeError::NonIntegralPpqnScaling && resFrac.stgBytes.empty());

        // 480 PPQN with exact lossless tick 5..485 -> 4..388 at 384 PPQN (duration 384, bar 1920 -> 1536) -> MUST pass!
        KorgStyle exact480 = makeBassOnlyKorgStyle(4, 4, 1920, 480);
        for (auto& ev : exact480.elements[0].events) {
            if ((ev.status & 0xF0u) == 0x90u) ev.tick = 5;
            else if ((ev.status & 0xF0u) == 0x80u) ev.tick = 485;
        }
        std::stable_sort(exact480.elements[0].events.begin(), exact480.elements[0].events.end(),
                         [](const Event& a, const Event& b) { return a.tick < b.tick; });
        const auto resExact = exportKorgStyleToNativeStg(exact480, MapReport{}, opts);
        CHECK("P2-1: 480 PPQN exact lossless tick 5..485 scales cleanly to 384 PPQN (4..388)",
              resExact.ok() && validateStgBytes(resExact.stgBytes).ok());
        if (resExact.ok()) {
            verifyStgLeavesMatchRawKorgStyle("P2-1-Exact480", resExact.stgBytes, exact480, false);
            auto tree = roottree::parse(
                reinterpret_cast<const uint8_t*>(resExact.stgBytes.data()), resExact.stgBytes.size());
            auto* session = findStyleSession(tree.root);
            auto* mid = findChild(*findChild(*findChild(*session, "Var1.scn"), "Bass.pdc"), "Main.mid");
            const auto parsed = parseLeafSmf(mid->payload);
            CHECK("P2-1: re-parsed .pdc/Main.mid has exact scaled tick=4, duration=384, endTick=1536",
                  parsed.ok && parsed.notes.size() == 1 &&
                      parsed.notes[0].tick == 4 && parsed.notes[0].duration == 384 && parsed.endTick == 1536);
        }
    }
}

// ── Suite 6: Independent End-to-End Native Note & NF-06 Resource Parity Regression Lock ──
// Verifies across all 12 tracked synthetic fixtures + a synthetic 3/4 multi-section style
// (covering 4/4, 3/4, 6/8, mixed-meter rubato, MegaVoice, chord-mute split, non-C source chord)
// that every emitted .pdc/Main.mid matches the diagnostic/CCR marker SMF 1-to-1 on note timing,
// pitch, attack velocity, note-off timing, and MIDI time signature; every Track 0 tick-0
// (CC0, CC32, PC) matches the NF-06 resolved factory triple; structural .stg generation is
// byte-identical across repeated runs; and every output passes validateNativeStg + byte-exact
// RootTree round-trip.

struct ParityNoteEvent {
    uint32_t onTick = 0;
    uint32_t offTick = 0;
    uint8_t pitch = 0;
    uint8_t velocity = 0;

    bool operator==(const ParityNoteEvent& o) const {
        return std::tie(onTick, offTick, pitch, velocity) ==
               std::tie(o.onTick, o.offTick, o.pitch, o.velocity);
    }
    bool operator<(const ParityNoteEvent& o) const {
        return std::tie(onTick, pitch, offTick, velocity) <
               std::tie(o.onTick, o.pitch, o.offTick, o.velocity);
    }
};

struct ParityLeafSmf {
    bool ok = false;
    uint16_t format = 0;
    uint16_t trackCount = 0;
    uint16_t ppqn = 0;
    uint8_t timeSigNum = 0;
    uint8_t timeSigDen = 0;
    uint32_t endTick = 0;
    // Track 0 tick-0 sound selection (strictly checked on trackIdx == 0, tick == 0).
    int trk0BankMsb = -1;
    int trk0BankLsb = -1;
    int trk0Program = -1;
    std::vector<ParityNoteEvent> notes;
};

ParityLeafSmf parseLeafSmfTrack0Strict(const std::string& bytes) {
    ParityLeafSmf out;
    const auto* p = reinterpret_cast<const uint8_t*>(bytes.data());
    const size_t n = bytes.size();
    if (n < 14 || std::memcmp(p, "MThd", 4) != 0) return out;
    auto be16 = [&](size_t i) -> uint16_t {
        return static_cast<uint16_t>((uint16_t(p[i]) << 8) | p[i + 1]);
    };
    auto be32 = [&](size_t i) -> uint32_t {
        return (uint32_t(p[i]) << 24) | (uint32_t(p[i + 1]) << 16) | (uint32_t(p[i + 2]) << 8) | uint32_t(p[i + 3]);
    };
    auto vlq = [&](size_t& o, size_t end, uint32_t& v) -> bool {
        v = 0;
        for (int i = 0; i < 4 && o < end; ++i) {
            const uint8_t c = p[o++];
            v = (v << 7) | (c & 0x7Fu);
            if (!(c & 0x80u)) return true;
        }
        return false;
    };
    const uint32_t hl = be32(4);
    if (hl < 6 || 8 + hl > n) return out;
    out.format = be16(8);
    out.trackCount = be16(10);
    out.ppqn = be16(12);

    size_t o = 8 + hl;
    size_t trackIdx = 0;
    std::map<uint8_t, std::deque<std::pair<uint32_t, uint8_t>>> active;
    while (o + 8 <= n) {
        if (std::memcmp(p + o, "MTrk", 4) != 0) return out;
        const uint32_t len = be32(o + 4);
        o += 8;
        if (len > n - o) return out;
        const size_t end = o + len;
        uint32_t tick = 0;
        uint8_t status = 0;
        while (o < end) {
            uint32_t delta = 0;
            if (!vlq(o, end, delta) || o >= end) return out;
            tick += delta;
            const uint8_t b0 = p[o];
            if (b0 == 0xFF) {
                if (end - o < 2) return out;
                const uint8_t metaType = p[o + 1];
                o += 2;
                uint32_t mlen = 0;
                if (!vlq(o, end, mlen) || mlen > end - o) return out;
                if (metaType == 0x58 && mlen == 4 && trackIdx == 0) {
                    out.timeSigNum = p[o];
                    out.timeSigDen = static_cast<uint8_t>(1u << p[o + 1]);
                } else if (metaType == 0x2F && mlen == 0) {
                    out.endTick = std::max(out.endTick, tick);
                }
                o += mlen;
                status = 0;
            } else if (b0 == 0xF0 || b0 == 0xF7) {
                ++o;
                uint32_t slen = 0;
                if (!vlq(o, end, slen) || slen > end - o) return out;
                o += slen;
                status = 0;
            } else {
                if (b0 & 0x80u) {
                    status = b0;
                    ++o;
                }
                const uint8_t hi = status & 0xF0u;
                const size_t count = (hi == 0xC0u || hi == 0xD0u) ? 1u : 2u;
                if (count > end - o) return out;
                if (hi == 0xB0u) {
                    if (trackIdx == 0 && tick == 0) {
                        if (p[o] == 0) out.trk0BankMsb = p[o + 1];
                        else if (p[o] == 32) out.trk0BankLsb = p[o + 1];
                    }
                } else if (hi == 0xC0u) {
                    if (trackIdx == 0 && tick == 0) out.trk0Program = p[o];
                } else if (hi == 0x90u && p[o + 1] > 0) {
                    active[p[o]].emplace_back(tick, p[o + 1]);
                } else if (hi == 0x80u || (hi == 0x90u && p[o + 1] == 0)) {
                    auto it = active.find(p[o]);
                    if (it == active.end() || it->second.empty()) return out;
                    const auto [onTk, vel] = it->second.front();
                    it->second.pop_front();
                    if (it->second.empty()) active.erase(it);
                    out.notes.push_back({onTk, tick, p[o], vel});
                }
                o += count;
            }
        }
        ++trackIdx;
    }
    if (!active.empty() || o != n || trackIdx != out.trackCount) return out;
    std::sort(out.notes.begin(), out.notes.end());
    out.ok = true;
    return out;
}

std::vector<uint8_t> buildSyntheticWaltz34MultiSectionSty() {
    constexpr uint16_t kSrcPpqn = 480;
    constexpr uint32_t kBar34 = kSrcPpqn * 3; // 3/4 bar = 1440 ticks at 480 PPQN (1152 at 384 PPQN)
    std::vector<RawMidiEv> evs;

    addMeta(evs, 0, 0x03, "SYNTH_WALTZ_34_PARITY");
    addTimeSig(evs, 0, 3, 4);
    addTempo(evs, 0, 108.0);
    addMeta(evs, 0, 0x06, "SFF1");
    addMeta(evs, 0, 0x06, "SInt");

    addVoice(evs, 0, 9, 127, 0, 0);   // Drum
    addVoice(evs, 0, 10, 0, 0, 32);   // Acoustic Bass
    addVoice(evs, 0, 11, 0, 0, 0);    // Piano (Chord1)
    addVoice(evs, 0, 13, 0, 0, 48);   // Strings (Pad)
    for (uint8_t ch : {uint8_t{9}, uint8_t{10}, uint8_t{11}, uint8_t{13}}) {
        addCc(evs, 0, ch, 7, 102);
        addCc(evs, 0, ch, 10, 64);
    }

    uint32_t cursor = kBar34;
    auto addWaltzBar = [&](uint32_t base, uint8_t bassPitch, uint8_t chordRoot, uint8_t velShift) {
        addNote(evs, base + 0, base + 240, 9, 36, static_cast<uint8_t>(100 + velShift));
        addNote(evs, base + 480, base + 720, 9, 42, static_cast<uint8_t>(82 + velShift));
        addNote(evs, base + 960, base + 1200, 9, 42, static_cast<uint8_t>(78 + velShift));
        addNote(evs, base + 0, base + 1200, 10, bassPitch, static_cast<uint8_t>(96 + velShift));
        addNote(evs, base + 480, base + 840, 11, chordRoot, static_cast<uint8_t>(86 + velShift));
        addNote(evs, base + 480, base + 840, 11, static_cast<uint8_t>(chordRoot + 4), static_cast<uint8_t>(84 + velShift));
        addNote(evs, base + 960, base + 1320, 11, static_cast<uint8_t>(chordRoot + 7), static_cast<uint8_t>(80 + velShift));
        addNote(evs, base + 0, base + 1380, 13, static_cast<uint8_t>(chordRoot + 12), static_cast<uint8_t>(76 + velShift));
    };

    // Intro A (2 bars of 3/4)
    addMeta(evs, cursor, 0x06, "Intro A");
    addWaltzBar(cursor, 36, 60, 0);
    addWaltzBar(cursor + kBar34, 43, 60, 2);
    cursor += 2 * kBar34;

    // Main A (2 bars of 3/4)
    addMeta(evs, cursor, 0x06, "Main A");
    addWaltzBar(cursor, 36, 60, 4);
    addWaltzBar(cursor + kBar34, 40, 60, 4);
    cursor += 2 * kBar34;

    // Main B (2 bars of 3/4, higher rhythmic activity)
    addMeta(evs, cursor, 0x06, "Main B");
    addWaltzBar(cursor, 36, 60, 8);
    addNote(evs, cursor + 240, cursor + 420, 11, 67, 82);
    addWaltzBar(cursor + kBar34, 43, 60, 8);
    addNote(evs, cursor + kBar34 + 720, cursor + kBar34 + 900, 11, 72, 86);
    cursor += 2 * kBar34;

    // Fill In AA (1 bar of 3/4)
    addMeta(evs, cursor, 0x06, "Fill In AA");
    addNote(evs, cursor + 0, cursor + 240, 9, 36, 108);
    addNote(evs, cursor + 480, cursor + 720, 9, 45, 104);
    addNote(evs, cursor + 960, cursor + 1200, 9, 41, 106);
    addNote(evs, cursor + 0, cursor + 960, 10, 43, 98);
    cursor += kBar34;

    // Ending A (2 bars of 3/4)
    addMeta(evs, cursor, 0x06, "Ending A");
    addWaltzBar(cursor, 43, 60, 0);
    addNote(evs, cursor + kBar34, cursor + kBar34 + 1200, 9, 49, 102);
    addNote(evs, cursor + kBar34, cursor + kBar34 + 1320, 10, 36, 92);
    addNote(evs, cursor + kBar34, cursor + kBar34 + 1320, 11, 60, 88);
    addNote(evs, cursor + kBar34, cursor + kBar34 + 1320, 13, 72, 82);
    cursor += 2 * kBar34;

    std::stable_sort(evs.begin(), evs.end(), [](const RawMidiEv& a, const RawMidiEv& b) { return a.tick < b.tick; });
    std::vector<uint8_t> mtrk;
    uint32_t cur = 0;
    for (const auto& e : evs) {
        const uint32_t dt = (e.tick >= cur) ? (e.tick - cur) : 0u;
        appendVlq(mtrk, dt);
        mtrk.insert(mtrk.end(), e.bytes.begin(), e.bytes.end());
        if (e.tick > cur) cur = e.tick;
    }
    appendVlq(mtrk, (cursor >= cur) ? (cursor - cur) : 0u);
    mtrk.insert(mtrk.end(), {0xFF, 0x2F, 0x00});

    std::vector<uint8_t> out = {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1,
                                static_cast<uint8_t>((kSrcPpqn >> 8) & 0xFF),
                                static_cast<uint8_t>(kSrcPpqn & 0xFF)};
    out.insert(out.end(), {'M', 'T', 'r', 'k'});
    appendBe32(out, static_cast<uint32_t>(mtrk.size()));
    out.insert(out.end(), mtrk.begin(), mtrk.end());

    const std::vector<Ctb2Spec> specs = {
        {9,  "Rhythm2 ", 9,  0, 0, 1, 0},
        {10, "Bass    ", 10, 0, 0, 0, 1},
        {11, "Piano   ", 11, 0, 0, 0, 2},
        {13, "Strings ", 13, 0, 0, 0, 2},
    };
    const auto cseg = buildCseg("Intro A,Main A,Main B,Fill In AA,Ending A", specs);
    out.insert(out.end(), {'C', 'A', 'S', 'M'});
    appendBe32(out, static_cast<uint32_t>(cseg.size()));
    out.insert(out.end(), cseg.begin(), cseg.end());
    return out;
}

void testEndToEndNativeNoteAndResourceParity() {
    std::printf("\n[Suite 6] E2E Native Note & NF-06 Resource Parity Regression Lock (4/4, 3/4, 6/8, Mixed-Meter, MegaVoice, Chord-Mute, Non-C)\n");

    auto markerToSceneIdx = [](const std::string& marker) -> int {
        if (marker == "br") return 11;
        if (marker.size() != 5 || marker.substr(2) != "cv1") return -1;
        const int num = marker[1] - '1';
        switch (marker[0]) {
            case 'i': return (num >= 0 && num < 3) ? num : -1;
            case 'v': return (num >= 0 && num < 4) ? (3 + num) : -1;
            case 'f': return (num >= 0 && num < 4) ? (7 + num) : -1;
            case 'e': return (num >= 0 && num < 3) ? (12 + num) : -1;
            default: return -1;
        }
    };

    size_t totalStylesVerified = 0;
    size_t totalTracksVerified = 0;
    size_t totalNotesVerified = 0;
    bool sawMeter44 = false;
    bool sawMeter34 = false;
    bool sawMeter68 = false;
    bool sawMixedMeterStyle = false;

    auto verifyStyleParity = [&](const std::string& styleLabel, const std::vector<uint8_t>& styBytes) {
        importers::sff1::Sff1Reader reader;
        const auto parsed = reader.parseBuffer(styBytes, styleLabel + ".sty");
        CHECK((styleLabel + " [parity]: SFF1 parses cleanly").c_str(), parsed.success);
        if (!parsed.success) return;

        importers::sff1::Sff1ToUasfMapper mapper;
        const auto uasfRes = mapper.map(parsed);
        CHECK((styleLabel + " [parity]: SFF1 -> UASF succeeds").c_str(), uasfRes.success);
        if (!uasfRes.success) return;

        MapOptions mapOpt = MapOptions::referenceTranslatorV1();
        mapOpt.route = routeFromCasm(parsed);
        mapOpt.section_tempos = sectionTemposFromSff1(parsed);
        const auto mapped = mapToKorg(uasfRes.style, mapOpt);
        CHECK((styleLabel + " [parity]: mapToKorg(referenceTranslatorV1()) succeeds at 384 PPQN").c_str(),
              mapped.ok && mapped.style.ppqn == 384 && !mapped.style.elements.empty());
        if (!mapped.ok) return;

        // Independent standalone CCR marker SMF serialization.
        const auto standaloneSmf = exporters::korg::write(mapped.style);
        CHECK((styleLabel + " [parity]: standalone CCR marker SMF writes cleanly").c_str(),
              standaloneSmf.ok && !standaloneSmf.bytes.empty());

        NativeStgBridgeOptions optsDiag;
        optsDiag.canonical.identity = styleLabel;
        optsDiag.canonical.provenance = "REFERENCE_TRANSLATOR_V1";
        optsDiag.canonical.source = SourceKind::YamahaSff;
        optsDiag.emitDiagnosticSmf = true;

        NativeStgBridgeOptions optsNoDiag = optsDiag;
        optsNoDiag.emitDiagnosticSmf = false;

        const auto run1 = exportKorgStyleToNativeStg(mapped.style, mapped.report, optsDiag);
        const auto run2 = exportKorgStyleToNativeStg(mapped.style, mapped.report, optsNoDiag);
        const auto run3 = exportKorgStyleToNativeStg(mapped.style, mapped.report, optsDiag);

        CHECK((styleLabel + " [parity]: structural .stg export succeeds & is 100% deterministic across repeated runs").c_str(),
              run1.ok() && run2.ok() && run3.ok() &&
                  run1.stgBytes == run2.stgBytes &&
                  run1.stgBytes == run3.stgBytes &&
                  run1.resourceManifestJson == run2.resourceManifestJson &&
                  run1.diagnosticSmfBytes == run3.diagnosticSmfBytes &&
                  run1.diagnosticSmfBytes == standaloneSmf.bytes);
        if (!run1.ok()) return;

        // Independent validateNativeStg + validateStgBytes + byte-exact RootTree round-trip.
        const auto nativeVal = validateNativeStg(run1.stgBytes, true);
        const auto bridgeVal = validateStgBytes(run1.stgBytes);
        auto tree = roottree::parse(
            reinterpret_cast<const uint8_t*>(run1.stgBytes.data()), run1.stgBytes.size());
        std::string reserialized;
        std::string rtErr;
        const bool rtWrote = tree.ok && roottree::write(tree.root, reserialized, rtErr);
        CHECK((styleLabel + " [parity]: passes independent validateNativeStg, validateStgBytes & byte-exact RootTree round-trip").c_str(),
              nativeVal.ok() && bridgeVal.ok() && tree.ok && rtWrote && reserialized == run1.stgBytes);
        if (!tree.ok) return;

        // Independently re-parse diagnostic/CCR marker SMF bytes into per-(sceneIdx, role) expected notes & meter.
        const auto diagParsed = exporters::korg::parse(run1.diagnosticSmfBytes);
        CHECK((styleLabel + " [parity]: diagnostic/CCR marker SMF re-parses cleanly at 384 PPQN").c_str(),
              diagParsed.ok && diagParsed.style.ppqn == 384 && !diagParsed.style.elements.empty());
        if (!diagParsed.ok) return;

        struct DiagTrackExpectation {
            std::vector<ParityNoteEvent> notes;
            bool hasMusical = false;
        };
        std::map<int, std::tuple<uint8_t, uint8_t, uint32_t>> diagSceneMeta;
        std::map<int, std::map<int, DiagTrackExpectation>> diagBySceneRole;
        std::set<std::pair<uint8_t, uint8_t>> styleMeters;

        bool diagNotesBalanced = true;
        for (const auto& el : diagParsed.style.elements) {
            const int sceneIdx = markerToSceneIdx(el.marker);
            if (sceneIdx < 0 || sceneIdx >= 15) {
                diagNotesBalanced = false;
                continue;
            }
            diagSceneMeta[sceneIdx] = {el.num, el.den, el.length};
            styleMeters.insert({el.num, el.den});
            if (el.num == 4 && el.den == 4) sawMeter44 = true;
            if (el.num == 3 && el.den == 4) sawMeter34 = true;
            if (el.num == 6 && el.den == 8) sawMeter68 = true;

            std::map<int, DiagTrackExpectation> tracks;
            std::map<std::pair<int, uint8_t>, std::deque<std::pair<uint32_t, uint8_t>>> active;
            for (const auto& ev : el.events) {
                const uint8_t hi = ev.status & 0xF0u;
                const uint8_t ch0 = ev.status & 0x0Fu;
                if (ch0 < 8 || ch0 > 15) continue;
                const int role = static_cast<int>(ch0) - 7; // ch0 8..15 -> role 1..8
                auto& tr = tracks[role];
                if (hi == 0x90u && ev.d2 > 0) {
                    active[{role, ev.d1}].emplace_back(ev.tick, ev.d2);
                } else if (hi == 0x80u || (hi == 0x90u && ev.d2 == 0)) {
                    auto it = active.find({role, ev.d1});
                    if (it == active.end() || it->second.empty()) {
                        diagNotesBalanced = false;
                    } else {
                        const auto [onTk, vel] = it->second.front();
                        it->second.pop_front();
                        if (it->second.empty()) active.erase(it);
                        tr.notes.push_back({onTk, ev.tick, ev.d1, vel});
                        tr.hasMusical = true;
                    }
                } else if (hi == 0xB0u && !(ev.tick == 0 && (ev.d1 == 0 || ev.d1 == 32))) {
                    tr.hasMusical = true;
                } else if (hi == 0xE0u) {
                    tr.hasMusical = true;
                }
            }
            if (!active.empty()) diagNotesBalanced = false;
            bool anyMusical = false;
            for (const auto& [r, tr] : tracks) {
                (void)r;
                if (tr.hasMusical) anyMusical = true;
            }
            for (auto& [r, tr] : tracks) {
                std::sort(tr.notes.begin(), tr.notes.end());
                if (tr.hasMusical || !anyMusical) {
                    diagBySceneRole[sceneIdx].emplace(r, std::move(tr));
                }
            }
        }
        if (styleMeters.size() >= 2) sawMixedMeterStyle = true;
        CHECK((styleLabel + " [parity]: diagnostic SMF note-on/note-off pairs balanced across all elements").c_str(),
              diagNotesBalanced && !diagBySceneRole.empty());

        // Index NF-06 resolved factory triples by (elementName, roleName).
        CHECK((styleLabel + " [parity]: NF-06 manifest valid with zero HOLD/invalid entries").c_str(),
              run1.resourceManifest.canEmitNativeStg &&
                  run1.resourceManifest.blockedUserBankCount == 0 &&
                  run1.resourceManifest.invalidCount == 0 &&
                  run1.resourceManifest.totalActiveTracks == run1.resourceManifest.entries.size() &&
                  !run1.resourceManifest.entries.empty());

        std::map<std::pair<std::string, std::string>, ResourceResolution> nf06ByElemRole;
        bool nf06EntriesClean = true;
        for (const auto& entry : run1.resourceManifest.entries) {
            if (entry.cv != 1 || entry.hardwareVerified ||
                (entry.status != ResourceStatus::FactoryCatalogMatch &&
                 entry.status != ResourceStatus::FactoryGm2Fallback)) {
                nf06EntriesClean = false;
            }
            const auto key = std::make_pair(entry.element, entry.role);
            if (!nf06ByElemRole.emplace(key, entry).second) nf06EntriesClean = false;
        }
        CHECK((styleLabel + " [parity]: every NF-06 entry is unique CV1 factory-resolved with hardwareVerified=false").c_str(),
              nf06EntriesClean);

        // Compare EVERY emitted .pdc/Main.mid against diagnostic SMF + NF-06 resolved factory triples.
        auto* session = findStyleSession(tree.root);
        CHECK((styleLabel + " [parity]: RootTree style Main.ssn session exists").c_str(), session != nullptr);
        if (!session) return;

        bool allLeavesNoteAndMeterExact = true;
        bool allLeavesNf06Exact = true;
        bool zeroGhostTracks = true;
        size_t styleTracksVerified = 0;
        size_t styleNotesVerified = 0;

        for (size_t i = 0; i < kElementMappings.size(); ++i) {
            const std::string elName = kElementMappings[i].name;
            auto* scene = findChild(*session, elName + ".scn");
            if (!scene) {
                allLeavesNoteAndMeterExact = false;
                continue;
            }
            std::set<std::string> emittedPdcs;
            for (auto& ch : scene->children) {
                if (ch.kind == roottree::Node::Branch && ch.name.size() > 4 &&
                    ch.name.compare(ch.name.size() - 4, 4, ".pdc") == 0) {
                    emittedPdcs.insert(ch.name);
                }
            }

            const auto diagIt = diagBySceneRole.find(static_cast<int>(i));
            if (diagIt == diagBySceneRole.end()) {
                for (const auto& pdcName : emittedPdcs) {
                    auto* pdc = findChild(*scene, pdcName);
                    auto* mid = pdc ? findChild(*pdc, "Main.mid") : nullptr;
                    const auto leaf = mid ? parseLeafSmfTrack0Strict(mid->payload) : ParityLeafSmf{};
                    if (!leaf.ok || !leaf.notes.empty()) zeroGhostTracks = false;
                }
                continue;
            }

            const auto [expNum, expDen, expLen] = diagSceneMeta.at(static_cast<int>(i));
            std::set<std::string> expectedPdcs;
            for (const auto& [role, expTrack] : diagIt->second) {
                const std::string rName = roleTrackName(role);
                const std::string pdcName = rName + ".pdc";
                expectedPdcs.insert(pdcName);
                auto* pdc = findChild(*scene, pdcName);
                auto* mid = pdc ? findChild(*pdc, "Main.mid") : nullptr;
                if (!mid) {
                    allLeavesNoteAndMeterExact = false;
                    allLeavesNf06Exact = false;
                    continue;
                }
                const auto leaf = parseLeafSmfTrack0Strict(mid->payload);
                if (!leaf.ok || leaf.format != 1 || leaf.trackCount < 2 || leaf.ppqn != 384 ||
                    leaf.timeSigNum != expNum || leaf.timeSigDen != expDen ||
                    leaf.endTick != expLen || leaf.notes != expTrack.notes) {
                    allLeavesNoteAndMeterExact = false;
                }
                const auto nfIt = nf06ByElemRole.find({elName, rName});
                if (nfIt == nf06ByElemRole.end() ||
                    leaf.trk0BankMsb != nfIt->second.resolvedTriple.msb ||
                    leaf.trk0BankLsb != nfIt->second.resolvedTriple.lsb ||
                    leaf.trk0Program != nfIt->second.resolvedTriple.program) {
                    allLeavesNf06Exact = false;
                }
                ++styleTracksVerified;
                styleNotesVerified += leaf.notes.size();
            }

            for (const auto& pdcName : emittedPdcs) {
                if (expectedPdcs.count(pdcName)) continue;
                auto* pdc = findChild(*scene, pdcName);
                auto* mid = pdc ? findChild(*pdc, "Main.mid") : nullptr;
                const auto leaf = mid ? parseLeafSmfTrack0Strict(mid->payload) : ParityLeafSmf{};
                if (!leaf.ok || !leaf.notes.empty()) zeroGhostTracks = false;
            }
        }

        CHECK((styleLabel + " [parity]: 1-to-1 note timing/pitch/vel/note-off & MIDI time signature parity vs diagnostic SMF").c_str(),
              allLeavesNoteAndMeterExact && zeroGhostTracks && styleTracksVerified > 0 && styleNotesVerified > 0);
        CHECK((styleLabel + " [parity]: every emitted Track 0 tick-0 (CC0,CC32,PC) matches NF-06 resolved factory triple 1-to-1").c_str(),
              allLeavesNf06Exact && styleTracksVerified == run1.resourceManifest.entries.size());

        ++totalStylesVerified;
        totalTracksVerified += styleTracksVerified;
        totalNotesVerified += styleNotesVerified;
    };

    // 1. All 12 tracked synthetic fixtures (4/4, 6/8, mixed-meter rubato, MegaVoice, chord-mute split, non-C source chord, etc.)
    static constexpr const char* kSyntheticFixtures[12] = {
        "SYNTH_BREAK_TAIL.sty",
        "SYNTH_CHORD_MUTE_SPLIT.sty",
        "SYNTH_FULL_SFF2.sty",
        "SYNTH_MEGAVOICE_GUITAR_BASS.sty",
        "SYNTH_MIXED_METER_RUBATO.sty",
        "SYNTH_MIX_SYSEX_CC_HYGIENE.sty",
        "SYNTH_MULTI_ZONE_SART_OTS.sty",
        "SYNTH_POP_SFF2.sty",
        "SYNTH_REVO_XG_DRUMS.sty",
        "SYNTH_SFF1_CTAB_CNTT.sty",
        "SYNTH_SRC_CHORD_NON_C.sty",
        "SYNTH_WALTZ_68.sty"
    };
    for (const char* fxName : kSyntheticFixtures) {
        const fs::path fxPath = fs::path(REPO_DIR) / "fixtures" / "synthetic" / fxName;
        std::ifstream in(fxPath, std::ios::binary);
        CHECK((std::string(fxName) + " [parity]: fixture file readable").c_str(), static_cast<bool>(in));
        if (!in) continue;
        const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), {});
        verifyStyleParity(fs::path(fxName).stem().string(), bytes);
    }

    // 2. Self-contained synthetic 3/4 multi-section waltz style
    verifyStyleParity("SYNTH_WALTZ_34_PARITY", buildSyntheticWaltz34MultiSectionSty());

    CHECK("Suite 6 parity matrix verified all 13 synthetic styles covering 4/4, 3/4, 6/8, mixed-meter, MegaVoice, chord-mute & non-C",
          totalStylesVerified == 13 &&
              sawMeter44 && sawMeter34 && sawMeter68 && sawMixedMeterStyle &&
              totalTracksVerified >= 330 && totalNotesVerified >= 3000);
    std::printf("  [Suite 6 Totals] styles=%zu, tracks=%zu, notes=%zu\n",
                totalStylesVerified, totalTracksVerified, totalNotesVerified);
}

} // namespace

int main() {
    testEndToEndSyntheticSff1ToNativeStg();
    testAll15MarkersAndAll8TrackRoles();
    testRepoSyntheticFixtureEndToEnd();
    testAdversarialFailClosedGates();
    testRound1AuditRegressions();
    testEndToEndNativeNoteAndResourceParity();

    std::printf("\n=== CCR-06 Canonical STG Bridge Test Summary ===\n");
    std::printf("Passed: %d, Failed: %d\n", g_passes, g_failures);
    return g_failures == 0 ? 0 : 1;
}
