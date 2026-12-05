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
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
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

    // ── Mode 2: Template Patcher preserving opaque XML and Korg SysEx leaves ──
    auto tmplTree = roottree::parse(
        reinterpret_cast<const uint8_t*>(structRes.stgBytes.data()), structRes.stgBytes.size());
    CHECK("Template base RootTree parses", tmplTree.ok);
    std::string stcName;
    auto* tmplSession = findStyleSession(tmplTree.root, &stcName);
    CHECK("Template style session located", tmplSession != nullptr && !stcName.empty());

    const std::string kOpaqueXmlPayload = "<PARAMS opaque_vendor_field=\"preserve_me_ccr06\" flag=\"42\"/>";
    const std::string kKorgSysexBytes("\xf0\x04\x42\x7f\x01\xf7", 6);

    // Inject opaque XML leaf + Korg SysEx in Var1/Bass.pdc and Intro1/Drum.pdc.
    auto* var1Scn = findChild(*tmplSession, "Var1.scn");
    auto* var1Bass = var1Scn ? findChild(*var1Scn, "Bass.pdc") : nullptr;
    auto* intro1Scn = findChild(*tmplSession, "Intro1.scn");
    auto* intro1Drum = intro1Scn ? findChild(*intro1Scn, "Drum.pdc") : nullptr;
    CHECK("Template target scenes/tracks exist",
          var1Bass != nullptr && intro1Drum != nullptr);

    var1Bass->children.push_back(build::detail::leaf("OpaqueMeta.xml", kOpaqueXmlPayload));
    intro1Drum->children.push_back(build::detail::leaf("OpaqueMeta.xml", kOpaqueXmlPayload));
    auto* var1BassMid = findChild(*var1Bass, "Main.mid");
    CHECK("Template Var1/Bass/Main.mid located after opaque leaf push", var1BassMid != nullptr);
    {
        auto head = build::detail::head(true, 120);
        build::detail::select(head, {121, 0, 33});
        head.push_back({0, 6, kKorgSysexBytes});
        var1BassMid->payload = build::detail::smf(1, {build::detail::track(head, 3072),
                                                      build::detail::notesTrack({}, 3072)});
    }

    std::string templateBytes;
    std::string writeErr;
    CHECK("Template RootTree serializes cleanly", roottree::write(tmplTree.root, templateBytes, writeErr));
    CHECK("Template passes validateStgBytes before patching", validateStgBytes(templateBytes).ok());

    NativeStgBridgeOptions patchOpts = structOpts;
    patchOpts.templateBytes = templateBytes;
    patchOpts.strictTemplatePatch = true;

    const auto patchRes = exportKorgStyleToNativeStg(mapped.style, mapped.report, patchOpts);
    CHECK("Template Patcher exportKorgStyleToNativeStg succeeds", patchRes.ok());
    CHECK("Template Patcher emitMode == TemplatePatcher",
          patchRes.summary.emitMode == NativeStgEmitMode::TemplatePatcher);
    CHECK("Template Patcher validateStgBytes passes", validateStgBytes(patchRes.stgBytes).ok());

    verifyStgLeavesMatchCanonical("TemplatePatcher", patchRes.stgBytes, patchRes.canonicalStyle);

    // Verify opaque XML leaves and Korg SysEx event survived byte-for-byte!
    auto patchedTree = roottree::parse(
        reinterpret_cast<const uint8_t*>(patchRes.stgBytes.data()), patchRes.stgBytes.size());
    CHECK("Patched RootTree parses", patchedTree.ok);
    auto* pSession = findStyleSession(patchedTree.root);
    auto* pVar1Bass = findChild(*findChild(*pSession, "Var1.scn"), "Bass.pdc");
    auto* pIntro1Drum = findChild(*findChild(*pSession, "Intro1.scn"), "Drum.pdc");
    auto* pVar1Opaque = findChild(*pVar1Bass, "OpaqueMeta.xml");
    auto* pIntro1Opaque = findChild(*pIntro1Drum, "OpaqueMeta.xml");
    auto* pVar1BassMid = findChild(*pVar1Bass, "Main.mid");

    CHECK("Template Patcher preserves Var1/Bass/OpaqueMeta.xml byte-for-byte",
          pVar1Opaque != nullptr && pVar1Opaque->payload == kOpaqueXmlPayload);
    CHECK("Template Patcher preserves Intro1/Drum/OpaqueMeta.xml byte-for-byte",
          pIntro1Opaque != nullptr && pIntro1Opaque->payload == kOpaqueXmlPayload);

    const auto pVar1Parsed = parseLeafSmf(pVar1BassMid->payload);
    bool sysexPreserved = false;
    for (const auto& [trIdx, tick, raw] : pVar1Parsed.sysexes) {
        if (trIdx == 0 && tick == 0 && raw == kKorgSysexBytes) sysexPreserved = true;
    }
    CHECK("Template Patcher preserves Korg SysEx F0 42 7F 01 F7 at exact track/tick", sysexPreserved);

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
            const uint8_t pc = static_cast<uint8_t>((ch0 - 8u) * 4u);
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

} // namespace

int main() {
    testEndToEndSyntheticSff1ToNativeStg();
    testAll15MarkersAndAll8TrackRoles();
    testRepoSyntheticFixtureEndToEnd();
    testAdversarialFailClosedGates();

    std::printf("\n=== CCR-06 Canonical STG Bridge Test Summary ===\n");
    std::printf("Passed: %d, Failed: %d\n", g_passes, g_failures);
    return g_failures == 0 ? 0 : 1;
}
