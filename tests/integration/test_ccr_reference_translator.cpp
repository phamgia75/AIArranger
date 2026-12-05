// Track A CCR-02 + CCR-03 + CCR-04: Failing-first acceptance tests for REFERENCE_TRANSLATOR_V1
// and all 6 Owner Musical Fidelity FAILs documented in CCR-01.
//
// Strictly clean-room: uses ONLY in-repo fixtures/synthetic/*.sty and self-contained synthetic
// SFF1/SFF2 styles. Zero private filenames, zero private song/style/bank/sound names,
// zero hardcoded user or temp paths.

#include "engine/arranger/chord_input.h"
#include "engine/arranger/style_player.h"
#include "engine/midi/panic.h"
#include "engine/midi/scheduler.h"
#include "engine/music/ntt.h"
#include "engine/realtime/clock.h"
#include "engine/uasf/deserializer.h"
#include "engine/uasf/serializer.h"
#include "exporters/korg/genos_to_korg.h"
#include "exporters/korg/independent_acceptance_gate.h"
#include "exporters/korg/korg_style_smf.h"
#include "exporters/korg/pa5x_smf_validator.h"
#include "exporters/korg/phase7_bundle.h"
#include "exporters/korg/sff1_route.h"
#include "importers/sff1/sff1_mapper.h"
#include "importers/sff1/sff1_reader.h"
#include "style_edit/style_editor.h"
#include "ui/studio/style_converter_controller.h"

#ifdef __APPLE__
#include <AudioToolbox/AudioToolbox.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

using namespace ai_arranger;
using namespace ai_arranger::exporters::korg;
namespace fs = std::filesystem;

namespace {

int g_passes = 0;
int g_failures = 0;
int g_suite_failures = 0;

#define CHECK(name, expr) do { \
    if (!(expr)) { \
        std::fprintf(stderr, "  FAIL: %s (line %d)\n", (name), __LINE__); \
        ++g_failures; \
        ++g_suite_failures; \
    } else { \
        std::printf("  PASS: %s\n", (name)); \
        ++g_passes; \
    } \
} while (0)

fs::path freshTempDir(const char* tag) {
    const fs::path d = fs::temp_directory_path() / (std::string("ccr_ref_v1_") + tag + "_" + std::to_string(std::rand()));
    std::error_code ec;
    fs::remove_all(d, ec);
    fs::create_directories(d, ec);
    return d;
}

std::vector<uint8_t> readBytes(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

bool writeBytes(const fs::path& p, const std::vector<uint8_t>& b) {
    std::ofstream f(p, std::ios::binary);
    if (!b.empty()) f.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
    return static_cast<bool>(f);
}

fs::path syntheticFixture(const char* name) {
    return fs::path(REPO_DIR) / "fixtures" / "synthetic" / name;
}

// ── Minimal deterministic SFF1/SFF2 binary builder for self-contained repros ──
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
    std::vector<uint8_t> b = {0xFF, 0x51, 0x03,
                              static_cast<uint8_t>((mpqn >> 16) & 0xFF),
                              static_cast<uint8_t>((mpqn >> 8) & 0xFF),
                              static_cast<uint8_t>(mpqn & 0xFF)};
    evs.push_back({tick, std::move(b)});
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

void addPc(std::vector<RawMidiEv>& evs, uint32_t tick, uint8_t ch, uint8_t pc) {
    evs.push_back({tick, {static_cast<uint8_t>(0xC0u | (ch & 0x0Fu)), pc}});
}

void addVoice(std::vector<RawMidiEv>& evs, uint32_t tick, uint8_t ch, uint8_t msb, uint8_t lsb, uint8_t pc) {
    addCc(evs, tick, ch, 0, msb);
    addCc(evs, tick, ch, 32, lsb);
    addPc(evs, tick, ch, pc);
}

void addNote(std::vector<RawMidiEv>& evs, uint32_t on, uint32_t off, uint8_t ch, uint8_t pitch, uint8_t vel) {
    evs.push_back({on, {static_cast<uint8_t>(0x90u | (ch & 0x0Fu)), pitch, vel}});
    evs.push_back({off, {static_cast<uint8_t>(0x80u | (ch & 0x0Fu)), pitch, 0}});
}

void addXgSysEx(std::vector<RawMidiEv>& evs, uint32_t tick, const std::vector<uint8_t>& bodyWithoutF0) {
    std::vector<uint8_t> b;
    b.push_back(0xF0);
    appendVlq(b, static_cast<uint32_t>(bodyWithoutF0.size()));
    b.insert(b.end(), bodyWithoutF0.begin(), bodyWithoutF0.end());
    evs.push_back({tick, std::move(b)});
}

void addXgPartParam(std::vector<RawMidiEv>& evs, uint32_t tick, uint8_t part, uint8_t param, uint8_t val) {
    addXgSysEx(evs, tick, {0x43, 0x10, 0x4C, 0x08, part, param, val, 0xF7});
}

struct Ctb2Spec {
    uint8_t src_ch = 0;
    std::string name;
    uint8_t dest_ch = 0;
    uint8_t editable = 1;
    uint16_t note_mask = 0x0FFF;
    uint64_t chord_mask = 0x3FFFFFFFFULL;
    uint8_t src_root = 0;
    uint8_t src_type = 0x00;
    uint8_t ntr = 0;
    uint8_t ntt = 1;
    bool ntt_bass = false;
    uint8_t high_key = 11;
    uint8_t note_low = 0;
    uint8_t note_high = 127;
    uint8_t rtr = 0;
};

std::vector<uint8_t> buildCtb2Chunk(const Ctb2Spec& c) {
    std::vector<uint8_t> p(34, 0);
    p[0] = c.src_ch;
    for (size_t i = 0; i < 8; ++i) p[1 + i] = (i < c.name.size()) ? static_cast<uint8_t>(c.name[i]) : ' ';
    p[9] = c.dest_ch;
    p[10] = c.editable;
    p[11] = static_cast<uint8_t>((c.note_mask >> 8) & 0x0Fu);
    p[12] = static_cast<uint8_t>(c.note_mask & 0xFFu);
    p[13] = static_cast<uint8_t>((c.chord_mask >> 32) & 0x03u);
    p[14] = static_cast<uint8_t>((c.chord_mask >> 24) & 0xFFu);
    p[15] = static_cast<uint8_t>((c.chord_mask >> 16) & 0xFFu);
    p[16] = static_cast<uint8_t>((c.chord_mask >> 8) & 0xFFu);
    p[17] = static_cast<uint8_t>(c.chord_mask & 0xFFu);
    p[18] = c.src_root;
    p[19] = c.src_type;
    // Main zone [20..33]: zone_low=0, zone_high=127, then middle sub-table at [28..33]
    p[20] = 0; p[21] = 127;
    p[28] = c.ntr;
    p[29] = static_cast<uint8_t>((c.ntt & 0x7Fu) | (c.ntt_bass ? 0x80u : 0u));
    p[30] = c.high_key;
    p[31] = c.note_low;
    p[32] = c.note_high;
    p[33] = c.rtr;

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

std::vector<uint8_t> buildSty(uint16_t ppqn, std::vector<RawMidiEv> evs, uint32_t eotTick,
                              const std::vector<std::vector<uint8_t>>& csegs) {
    std::stable_sort(evs.begin(), evs.end(), [](const RawMidiEv& a, const RawMidiEv& b) { return a.tick < b.tick; });
    std::vector<uint8_t> mtrk;
    uint32_t cur = 0;
    for (const auto& e : evs) {
        const uint32_t dt = (e.tick >= cur) ? (e.tick - cur) : 0u;
        appendVlq(mtrk, dt);
        mtrk.insert(mtrk.end(), e.bytes.begin(), e.bytes.end());
        if (e.tick > cur) cur = e.tick;
    }
    const uint32_t eotDt = (eotTick >= cur) ? (eotTick - cur) : 0u;
    appendVlq(mtrk, eotDt);
    mtrk.insert(mtrk.end(), {0xFF, 0x2F, 0x00});

    std::vector<uint8_t> out = {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1,
                                static_cast<uint8_t>((ppqn >> 8) & 0xFF), static_cast<uint8_t>(ppqn & 0xFF)};
    out.insert(out.end(), {'M', 'T', 'r', 'k'});
    appendBe32(out, static_cast<uint32_t>(mtrk.size()));
    out.insert(out.end(), mtrk.begin(), mtrk.end());

    if (!csegs.empty()) {
        std::vector<uint8_t> casmBody;
        for (const auto& cs : csegs) casmBody.insert(casmBody.end(), cs.begin(), cs.end());
        out.insert(out.end(), {'C', 'A', 'S', 'M'});
        appendBe32(out, static_cast<uint32_t>(casmBody.size()));
        out.insert(out.end(), casmBody.begin(), casmBody.end());
    }
    return out;
}

struct StdExportRun {
    ui::studio::StyleConvertSnapshot snap;
    std::vector<uint8_t> mid_bytes;
    exporters::korg::Style korg_style;
    validator::Result smf_val;
    bool parsed_ok = false;
};

StdExportRun runStandardExportOnSty(const fs::path& styPath, const char* tag) {
    StdExportRun out{};
    const fs::path work = freshTempDir(tag);
    const fs::path dest = work / "out";
    const fs::path diag = work / "diag";
    fs::create_directories(dest);

    ui::studio::StyleConvertRequest req{};
    req.source_path = styPath;
    req.output_dir = dest;
    req.allow_overwrite = true;
    req.diagnostic_export = true;
    req.diagnostic_dir = diag;

    ui::studio::StyleConverterController ctl;
    std::string err;
    if (ctl.start(req, {}, &err)) {
        ctl.waitForCompletion();
    }
    out.snap = ctl.snapshot();
    if (out.snap.ok && fs::exists(out.snap.output_mid_path)) {
        out.mid_bytes = readBytes(out.snap.output_mid_path);
        const auto p = parse(out.mid_bytes);
        out.parsed_ok = p.ok;
        if (p.ok) out.korg_style = p.style;
        out.smf_val = validator::validateBytes(out.mid_bytes);
    }
    std::error_code ec;
    fs::remove_all(work, ec);
    return out;
}

const Element* findElement(const exporters::korg::Style& s, const std::string& marker) {
    for (const auto& el : s.elements) {
        if (el.marker == marker) return &el;
    }
    return nullptr;
}

#ifdef __APPLE__
// Minimal offline Apple DLSMusicDevice renderer (identical setup to AuGmSynth.cpp) for solo track RMS checks.
double renderSoloChannelRmsDb(const Element& el, uint16_t ppqn, uint32_t mpqn, uint8_t targetCh) {
    AudioComponentDescription d{kAudioUnitType_MusicDevice, kAudioUnitSubType_DLSSynth,
                                kAudioUnitManufacturer_Apple, 0, 0};
    AudioComponent comp = AudioComponentFindNext(nullptr, &d);
    if (!comp) return -120.0;
    AudioUnit unit = nullptr;
    if (AudioComponentInstanceNew(comp, &unit) != noErr || !unit) return -120.0;
    const double sr = 44100.0;
    const UInt32 maxBlock = 512;
    AudioStreamBasicDescription f{};
    f.mSampleRate = sr;
    f.mFormatID = kAudioFormatLinearPCM;
    f.mFormatFlags = static_cast<UInt32>(kAudioFormatFlagsNativeFloatPacked) |
                     static_cast<UInt32>(kAudioFormatFlagIsNonInterleaved);
    f.mBytesPerPacket = f.mBytesPerFrame = sizeof(float);
    f.mFramesPerPacket = 1;
    f.mChannelsPerFrame = 2;
    f.mBitsPerChannel = 32;
    if (AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0, &f, sizeof f) != noErr ||
        AudioUnitSetProperty(unit, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &maxBlock, sizeof maxBlock) != noErr ||
        AudioUnitInitialize(unit) != noErr) {
        AudioComponentInstanceDispose(unit);
        return -120.0;
    }

    const double secsPerTick = (static_cast<double>(mpqn ? mpqn : 500000u) / 1e6) / static_cast<double>(ppqn ? ppqn : 384u);
    const uint64_t totalFrames = std::min<uint64_t>(
        static_cast<uint64_t>(std::ceil(static_cast<double>(el.length) * secsPerTick * sr)),
        static_cast<uint64_t>(sr * 8.0));

    std::vector<std::pair<uint64_t, Event>> sched;
    for (const auto& ev : el.events) {
        if ((ev.status & 0x0Fu) != targetCh) continue;
        const uint64_t frame = static_cast<uint64_t>(std::llround(static_cast<double>(ev.tick) * secsPerTick * sr));
        sched.emplace_back(frame, ev);
    }
    std::stable_sort(sched.begin(), sched.end(), [](const auto& a, const auto& b) { return a.first < b.first; });

    struct Abl { UInt32 n; AudioBuffer b[2]; };
    std::vector<float> bufL(maxBlock, 0.0f), bufR(maxBlock, 0.0f);
    double sumSq = 0.0;
    uint64_t sampleCount = 0;
    size_t evIdx = 0;
    for (uint64_t pos = 0; pos < totalFrames; pos += maxBlock) {
        const UInt32 n = static_cast<UInt32>(std::min<uint64_t>(maxBlock, totalFrames - pos));
        while (evIdx < sched.size() && sched[evIdx].first < pos + n) {
            const auto& ev = sched[evIdx].second;
            const UInt32 offset = (sched[evIdx].first > pos) ? static_cast<UInt32>(sched[evIdx].first - pos) : 0u;
            MusicDeviceMIDIEvent(unit, ev.status, ev.d1, ev.d2, offset);
            ++evIdx;
        }
        Abl abl{};
        abl.n = 2;
        abl.b[0] = {1, n * static_cast<UInt32>(sizeof(float)), bufL.data()};
        abl.b[1] = {1, n * static_cast<UInt32>(sizeof(float)), bufR.data()};
        AudioUnitRenderActionFlags flags = 0;
        AudioTimeStamp ts{};
        ts.mFlags = kAudioTimeStampSampleTimeValid;
        ts.mSampleTime = static_cast<Float64>(pos);
        if (AudioUnitRender(unit, &flags, &ts, 0, n, reinterpret_cast<AudioBufferList*>(&abl)) == noErr) {
            for (UInt32 i = 0; i < n; ++i) {
                sumSq += static_cast<double>(bufL[i]) * bufL[i] + static_cast<double>(bufR[i]) * bufR[i];
            }
            sampleCount += 2ULL * n;
        }
    }
    AudioUnitUninitialize(unit);
    AudioComponentInstanceDispose(unit);
    if (sampleCount == 0 || sumSq <= 1e-18) return -120.0;
    const double rms = std::sqrt(sumSq / static_cast<double>(sampleCount));
    return 20.0 * std::log10(rms);
}
#endif

// ── Test 1: Zero KSV-010 Rejects on 1920-PPQN Rescale Flams & Drum Collisions ──
void test_zero_ksv010_rejects_on_real_ppqn_rescale_and_flams() {
    std::printf("\n[1/6] test_zero_ksv010_rejects_on_real_ppqn_rescale_and_flams\n");
    const uint16_t ppqn = 1920;
    const uint32_t bar = ppqn * 4;
    std::vector<RawMidiEv> evs;
    addTimeSig(evs, 0, 4, 4);
    addTempo(evs, 0, 100.0);
    addMeta(evs, 0, 0x06, "SFF2");
    addMeta(evs, 0, 0x06, "SInt");
    addVoice(evs, 0, 9, 127, 0, 0);
    addVoice(evs, 0, 10, 0, 0, 33);
    addVoice(evs, 0, 11, 0, 0, 0);

    // Main A (2 bars): 1-tick flams at 1920 PPQN collapse to equal ticks at 384 PPQN (÷5)!
    const uint32_t m1 = 0;
    addMeta(evs, m1, 0x06, "Main A");
    // Equal-tick / 1-tick flam on ch11 (Acc1) pitch 60 at t=0 and t=1 (both round to t=0 at 384 PPQN!)
    addNote(evs, m1 + 0, m1 + 960, 11, 60, 88);
    addNote(evs, m1 + 1, m1 + 1200, 11, 60, 92);
    // Same-pitch staggered retrigger on ch10 (Bass)
    addNote(evs, m1 + 0, m1 + 2000, 10, 36, 96);
    addNote(evs, m1 + 1920, m1 + 3840, 10, 36, 94);
    // Equal-tick drum flam on ch9 (Drum) pitch 36 at t=0 and t=2
    addNote(evs, m1 + 0, m1 + 480, 9, 36, 100);
    addNote(evs, m1 + 2, m1 + 480, 9, 36, 108);
    addNote(evs, m1 + 1920, m1 + 2400, 9, 38, 104);

    // Fill In AA (1 bar): equal-tick drum flam at beat 2
    const uint32_t f1 = bar * 2;
    addMeta(evs, f1, 0x06, "Fill In AA");
    addNote(evs, f1 + 960, f1 + 1200, 9, 38, 96);
    addNote(evs, f1 + 961, f1 + 1200, 9, 38, 105);

    std::vector<Ctb2Spec> specs = {
        {9, "Rhythm2", 9, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 1, 0, false},
        {10, "Bass", 10, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 0, 2, true},
        {11, "Piano", 11, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 0, 2, false},
    };
    const auto styBytes = buildSty(ppqn, evs, f1 + bar, {buildCseg("Main A,Fill In AA", specs)});
    const fs::path work = freshTempDir("t1_in");
    const fs::path styPath = work / "SYNTH_FLAM_1920.sty";
    writeBytes(styPath, styBytes);

    const auto run = runStandardExportOnSty(styPath, "t1_run");
    const auto* k10 = run.smf_val.find("KSV-010");
    CHECK("T1a: Standard Export succeeds (not REJECTED) on 1920-PPQN flams",
          run.snap.ok && run.snap.status != ui::studio::ExportStatus::Rejected && run.parsed_ok);
    CHECK("T1b: Output PPQN is 384 and KSV-010 == PASS (0 overlapping NoteOns / orphan NoteOffs)",
          run.parsed_ok && run.korg_style.ppqn == 384 && k10 && k10->status == "PASS");

    // Verify zero non-FX notes dropped (all 9 source notes preserved across v1cv1 + f1cv1)
    uint32_t emittedNotes = 0;
    for (const auto& el : run.korg_style.elements) {
        for (const auto& e : el.events) {
            if ((e.status & 0xF0u) == 0x90u && e.d2 > 0) ++emittedNotes;
        }
    }
    CHECK("T1c: Zero musical notes dropped by de-overlap (9 source notes -> 9 emitted)",
          emittedNotes == 9);

    // Also verify GUI Path B (exportPa5xSmf) passes KSV-010 at 384 PPQN
    importers::sff1::Sff1Reader reader;
    importers::sff1::Sff1ToUasfMapper mapper;
    const auto parsed = reader.parseFile(styPath.string());
    const auto canon = mapper.map(parsed);
    const auto expB = style_edit::exportPa5xSmf(canon.style);
    const auto valB = expB.ok ? validator::validateBytes(expB.bytes) : validator::Result{};
    const auto* k10B = valB.find("KSV-010");
    CHECK("T1d: GUI Path B exportPa5xSmf() enforces 384 PPQN and KSV-010 == PASS",
          expB.ok && expB.korg.ppqn == 384 && k10B && k10B->status == "PASS");

    // T1e: Direct MapOptions::referenceTranslatorV1() contract verification
    const auto rtv1 = MapOptions::referenceTranslatorV1();
    CHECK("T1e: MapOptions::referenceTranslatorV1() enforces unified clean-room defaults",
          rtv1.ppqn == 384u &&
          !rtv1.enable_cv_split &&
          rtv1.exempt_intro_ending_rewrite &&
          rtv1.enable_groove_normalization &&
          rtv1.enable_mix_normalization &&
          rtv1.enable_xg_sysex_mix_injection &&
          rtv1.auto_bake_intro_ending_rubato &&
          rtv1.translate_megavoice_velocities &&
          rtv1.enable_gm2_family_fallback &&
          rtv1.suppress_zero_note_sint_ghosts &&
          rtv1.reference_translator_v1);

    std::error_code ec;
    fs::remove_all(work, ec);
}

// ── Test 2: No Spurious Chord Progressions (Single-CV Default) & No Minor-3rd in CV1 ──
void test_no_spurious_chord_progression_or_minor_in_cv1() {
    std::printf("\n[2/6] test_no_spurious_chord_progression_or_minor_in_cv1\n");
    const uint16_t ppqn = 480;
    const uint32_t bar = ppqn * 4;
    const fs::path work = freshTempDir("t2_in");

    // Part A: EXP06 repro — Main A authored in A Minor (root=9, type=0x08), Main B in C Major
    {
        std::vector<RawMidiEv> evs;
        addTimeSig(evs, 0, 4, 4);
        addTempo(evs, 0, 88.0);
        addMeta(evs, 0, 0x06, "SFF2");
        addMeta(evs, 0, 0x06, "SInt");
        addVoice(evs, 0, 9, 127, 0, 40);
        addVoice(evs, 0, 10, 0, 0, 32);
        addVoice(evs, 0, 11, 0, 0, 24);

        addMeta(evs, 0, 0x06, "Main A");
        addNote(evs, 0, 240, 9, 36, 96);
        addNote(evs, 0, 960, 10, 45, 100);   // A2
        addNote(evs, 960, 1920, 10, 52, 95); // E3
        // A Minor chord: A3 (57), C4 (60), E4 (64)
        addNote(evs, 0, 960, 11, 57, 84);
        addNote(evs, 0, 960, 11, 60, 84);
        addNote(evs, 0, 960, 11, 64, 84);

        addMeta(evs, bar, 0x06, "Main B");
        addNote(evs, bar, bar + 240, 9, 36, 100);
        addNote(evs, bar + 480, bar + 720, 9, 38, 100);
        addNote(evs, bar, bar + 960, 10, 36, 100);
        // C Major chord with different rhythm/voicing
        addNote(evs, bar + 480, bar + 960, 11, 60, 88);
        addNote(evs, bar + 480, bar + 960, 11, 64, 88);
        addNote(evs, bar + 480, bar + 960, 11, 67, 88);

        std::vector<Ctb2Spec> cMainA = {
            {9, "BrushKit", 9, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 1, 0, false},
            {10, "AcBass", 10, 1, 0x0FFF, 0x3FFFFFFFFULL, 9, 0x08, 0, 2, true},
            {11, "NyGtr", 11, 1, 0x0FFF, 0x3FFFFFFFFULL, 9, 0x08, 0, 2, false},
        };
        std::vector<Ctb2Spec> cMainB = {
            {9, "BrushKit", 9, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 1, 0, false},
            {10, "AcBass", 10, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 0, 2, true},
            {11, "NyGtr", 11, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 0, 2, false},
        };
        const fs::path p06 = work / "SYNTH_EXP06_AM_MAIN.sty";
        writeBytes(p06, buildSty(ppqn, evs, bar * 2, {buildCseg("Main A", cMainA), buildCseg("Main B", cMainB)}));

        const auto run = runStandardExportOnSty(p06, "t2_exp06");
        const Element* v1 = findElement(run.korg_style, "v1cv1");
        std::set<int> pcs;
        if (v1) {
            for (const auto& e : v1->events) {
                if ((e.status & 0xF0u) == 0x90u && e.d2 > 0 && ((e.status & 0x0Fu) == 11 || (e.status & 0x0Fu) == kBassCh)) {
                    pcs.insert(e.d1 % 12);
                }
            }
        }
        CHECK("T2a: Am Main A normalized to clean C Major {C(0), E(4), G(7)} in v1cv1 (ZERO D#(3) minor-3rd bleed!)",
              run.snap.ok && v1 != nullptr && pcs.count(0) && pcs.count(4) && pcs.count(7) && !pcs.count(3));
    }

    // Part B: EXP11 repro — 6 mutually exclusive chord-mute tracks routed to Acc4 (ch14)
    {
        std::vector<RawMidiEv> evs;
        addTimeSig(evs, 0, 4, 4);
        addTempo(evs, 0, 116.0);
        addMeta(evs, 0, 0x06, "SFF2");
        addMeta(evs, 0, 0x06, "SInt");
        addVoice(evs, 0, 9, 127, 0, 0);
        addVoice(evs, 0, 10, 0, 0, 33);
        for (uint8_t ch = 0; ch < 6; ++ch) addVoice(evs, 0, ch, 0, 0, 4);

        addMeta(evs, 0, 0x06, "Main A");
        addNote(evs, 0, 240, 9, 36, 100);
        addNote(evs, 0, 960, 10, 36, 98);
        // ch0 = Major (C-E-G), ch1 = Minor (C-Eb-G), ch2 = Dom7 (C-E-G-Bb), ch3 = Dim, ch4 = Sus4, ch5 = Power
        addNote(evs, 0, 960, 0, 60, 88); addNote(evs, 0, 960, 0, 64, 88); addNote(evs, 0, 960, 0, 67, 88);
        addNote(evs, 0, 960, 1, 60, 88); addNote(evs, 0, 960, 1, 63, 88); addNote(evs, 0, 960, 1, 67, 88);
        addNote(evs, 0, 960, 2, 60, 88); addNote(evs, 0, 960, 2, 64, 88); addNote(evs, 0, 960, 2, 70, 88);
        addNote(evs, 0, 960, 3, 60, 88); addNote(evs, 0, 960, 3, 63, 88); addNote(evs, 0, 960, 3, 66, 88);
        addNote(evs, 0, 960, 4, 60, 88); addNote(evs, 0, 960, 4, 65, 88); addNote(evs, 0, 960, 4, 67, 88);
        addNote(evs, 0, 960, 5, 60, 88); addNote(evs, 0, 960, 5, 67, 88);

        std::vector<Ctb2Spec> specs = {
            {9, "Drums", 9, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 1, 0, false},
            {10, "Bass", 10, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 0, 2, true},
            {0, "MajEP", 14, 1, 0x0FFF, quality::kMaskMajor, 0, 0x00, 0, 2, false},
            {1, "MinEP", 14, 1, 0x0FFF, quality::kMaskMinor, 0, 0x08, 0, 2, false},
            {2, "DomEP", 14, 1, 0x0FFF, quality::kMaskDom7,  0, 0x13, 0, 2, false},
            {3, "DimEP", 14, 1, 0x0FFF, quality::kMaskDim,   0, 0x11, 0, 2, false},
            {4, "SusEP", 14, 1, 0x0FFF, quality::kMaskSus,   0, 0x20, 0, 2, false},
            {5, "PowEP", 14, 1, 0x0FFF, quality::kMaskOther, 0, 0x1F, 0, 2, false},
        };
        const fs::path p11 = work / "SYNTH_EXP11_CV6.sty";
        writeBytes(p11, buildSty(ppqn, evs, bar, {buildCseg("Main A", specs)}));

        const auto run = runStandardExportOnSty(p11, "t2_exp11");
        bool anyCv2Plus = false;
        for (const auto& el : run.korg_style.elements) {
            if (el.marker.find("cv2") != std::string::npos || el.marker.find("cv3") != std::string::npos ||
                el.marker.find("cv4") != std::string::npos || el.marker.find("cv5") != std::string::npos ||
                el.marker.find("cv6") != std::string::npos) {
                anyCv2Plus = true;
            }
        }
        const Element* v1 = findElement(run.korg_style, "v1cv1");
        std::set<int> acc4Pcs;
        if (v1) {
            for (const auto& e : v1->events) {
                if ((e.status & 0xF0u) == 0x90u && e.d2 > 0 && (e.status & 0x0Fu) == 14) {
                    acc4Pcs.insert(e.d1 % 12);
                }
            }
        }
        CHECK("T2b: Default single-CV mode emits ZERO cv2..cv6 sequential bloat (1 element only)",
              run.snap.ok && !anyCv2Plus && run.korg_style.elements.size() == 1);
        CHECK("T2c: Mutually exclusive chord-mute tracks deterministically pick Major-family {C,E,G} on Acc4 (zero Eb/Bb/F#/F merge)",
              acc4Pcs == std::set<int>({0, 4, 7}));
    }

    // Part C: in-repo SYNTH_CHORD_MUTE_SPLIT.sty emits ZERO cv2..cv6 by default
    {
        const auto run = runStandardExportOnSty(syntheticFixture("SYNTH_CHORD_MUTE_SPLIT.sty"), "t2_synth_cv");
        bool anyCv2Plus = false;
        for (const auto& el : run.korg_style.elements) {
            if (el.marker.size() >= 5 && el.marker.substr(2, 2) == "cv" && el.marker[4] >= '2') {
                anyCv2Plus = true;
            }
        }
        CHECK("T2d: In-repo SYNTH_CHORD_MUTE_SPLIT.sty emits cv1-only by default (zero cv2..cv6 bloat)",
              run.snap.ok && !anyCv2Plus && !run.korg_style.elements.empty());
    }

    std::error_code ec;
    fs::remove_all(work, ec);
}

// ── Test 3: Intro / Ending Authored Pitch & Tempo Ritardando Preservation ──
void test_intro_ending_pitch_and_ritardando_preservation() {
    std::printf("\n[3/6] test_intro_ending_pitch_and_ritardando_preservation\n");
    const uint16_t ppqn = 480;
    const uint32_t bar34 = ppqn * 3; // 1440 ticks per 3/4 bar
    const fs::path work = freshTempDir("t3_in");

    std::vector<RawMidiEv> evs;
    addTimeSig(evs, 0, 3, 4);
    addTempo(evs, 0, 108.0);
    addMeta(evs, 0, 0x06, "SFF1");
    addMeta(evs, 0, 0x06, "SInt");
    addVoice(evs, 0, 9, 127, 0, 40);
    addVoice(evs, 0, 10, 0, 0, 32);
    addVoice(evs, 0, 11, 0, 0, 0);

    // Intro A (2 bars): authored I - vi - IV - V - I progression with low LIL third & high melody
    // Authored in A minor CASM metadata to ensure Intro is NEVER root-shifted or quality-snapped!
    const uint32_t iStart = 0;
    addMeta(evs, iStart, 0x06, "Intro A");
    const std::vector<uint8_t> introPitches = {40, 44, 60, 69, 65, 67, 71, 84};
    for (size_t k = 0; k < introPitches.size(); ++k) {
        const uint32_t t = iStart + static_cast<uint32_t>(k * 300);
        addNote(evs, t, t + 240, 11, introPitches[k], 86);
    }

    // Main A (1 bar)
    const uint32_t mStart = bar34 * 2;
    addMeta(evs, mStart, 0x06, "Main A");
    addNote(evs, mStart, mStart + 240, 9, 36, 94);
    addNote(evs, mStart, mStart + 480, 10, 36, 96);
    addNote(evs, mStart, mStart + 480, 11, 60, 84);
    addNote(evs, mStart, mStart + 480, 11, 64, 84);
    addNote(evs, mStart, mStart + 480, 11, 67, 84);

    // Ending A (3 bars): 3-step ritardando 108 -> 92 -> 76 BPM (exact EXP04 curve!)
    const uint32_t eStart = mStart + bar34;
    addMeta(evs, eStart, 0x06, "Ending A");
    addTempo(evs, eStart, 108.0);
    addTempo(evs, eStart + bar34, 92.0);
    addTempo(evs, eStart + bar34 * 2, 76.0);
    // Steady quarter-note pulse on ch11 across all 3 bars (3 beats per bar = 9 notes)
    const std::vector<uint8_t> endPitches = {72, 71, 69, 67, 65, 64, 62, 67, 60};
    for (int b = 0; b < 3; ++b) {
        for (int beat = 0; beat < 3; ++beat) {
            const uint32_t t = eStart + static_cast<uint32_t>(b) * bar34 + static_cast<uint32_t>(beat) * ppqn;
            addNote(evs, t, t + 360, 11, endPitches[static_cast<size_t>(b * 3 + beat)], 85);
        }
    }

    std::vector<Ctb2Spec> specsIntro = {
        {11, "Piano", 11, 1, 0x0FFF, 0x3FFFFFFFFULL, 9, 0x08, 0, 2, false}, // A Min CASM must be EXEMPT on Intro!
    };
    std::vector<Ctb2Spec> specsMainEnd = {
        {9, "Brush", 9, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 1, 0, false},
        {10, "Bass", 10, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 0, 2, true},
        {11, "Piano", 11, 1, 0x0FFF, 0x3FFFFFFFFULL, 9, 0x08, 0, 2, false},
    };
    const fs::path p04 = work / "SYNTH_EXP04_RITARD.sty";
    writeBytes(p04, buildSty(ppqn, evs, eStart + bar34 * 3,
                             {buildCseg("Intro A", specsIntro), buildCseg("Main A,Ending A", specsMainEnd)}));

    // Path A: Standard Export
    const auto runA = runStandardExportOnSty(p04, "t3_pathA");
    // Path B: GUI Style Editor exportPa5xSmf()
    importers::sff1::Sff1Reader reader;
    importers::sff1::Sff1ToUasfMapper mapper;
    const auto parsed = reader.parseFile(p04.string());
    const auto canon = mapper.map(parsed);
    const auto runB = style_edit::exportPa5xSmf(canon.style);

    auto collectPitches = [](const Element* el, uint8_t ch) {
        std::multiset<uint8_t> out;
        if (!el) return out;
        for (const auto& e : el->events) {
            if ((e.status & 0xF0u) == 0x90u && e.d2 > 0 && (e.status & 0x0Fu) == ch) out.insert(e.d1);
        }
        return out;
    };
    const std::multiset<uint8_t> wantIntro(introPitches.begin(), introPitches.end());
    const std::multiset<uint8_t> wantEnd(endPitches.begin(), endPitches.end());

    CHECK("T3a: Standard Export preserves 100% of authored Intro & Ending pitches untouched",
          runA.snap.ok &&
          collectPitches(findElement(runA.korg_style, "i1cv1"), 11) == wantIntro &&
          collectPitches(findElement(runA.korg_style, "e1cv1"), 11) == wantEnd);

    CHECK("T3b: GUI Path B exportPa5xSmf() preserves 100% of authored Intro & Ending pitches untouched",
          runB.ok &&
          collectPitches(findElement(runB.korg, "i1cv1"), 11) == wantIntro &&
          collectPitches(findElement(runB.korg, "e1cv1"), 11) == wantEnd);

    // Verify Ending A ritardando preserved via microsecond-warped bake_rubato: last-bar IOI >= 1.30x first-bar IOI
    auto checkRitardIoi = [](const Element* el, uint8_t ch, double& outRatio) {
        outRatio = 0.0;
        if (!el) return false;
        std::vector<uint32_t> onsets;
        for (const auto& e : el->events) {
            if ((e.status & 0xF0u) == 0x90u && e.d2 > 0 && (e.status & 0x0Fu) == ch) onsets.push_back(e.tick);
        }
        if (onsets.size() < 9) return false;
        const double firstBarIoi = static_cast<double>(onsets[2] - onsets[0]) / 2.0;
        const double lastBarIoi = static_cast<double>(onsets[8] - onsets[6]) / 2.0;
        if (firstBarIoi <= 0.0) return false;
        outRatio = lastBarIoi / firstBarIoi;
        return outRatio >= 1.30;
    };
    double ratioA = 0.0, ratioB = 0.0;
    CHECK("T3c: Standard Export preserves Ending A 108->92->76 BPM ritardando (last-bar IOI >= 1.30x first-bar IOI)",
          checkRitardIoi(findElement(runA.korg_style, "e1cv1"), 11, ratioA));
    CHECK("T3d: GUI Path B exportPa5xSmf() preserves Ending A ritardando (last-bar IOI >= 1.30x first-bar IOI)",
          checkRitardIoi(findElement(runB.korg, "e1cv1"), 11, ratioB));

    std::error_code ec;
    fs::remove_all(work, ec);
}

// ── Test 4: Track Volume Balance (XG SysEx, KSV-016, Ghost CCs, CC11 Median, MegaVoice Velocity) ──
void test_track_volume_balance_xg_sysex_and_megavoice_velocity() {
    std::printf("\n[4/6] test_track_volume_balance_xg_sysex_and_megavoice_velocity\n");
    const uint16_t ppqn = 480;
    const uint32_t bar = ppqn * 4;
    const fs::path work = freshTempDir("t4_in");

    // Part A: EXP10 repro — XG SysEx part volumes (ch11=94, ch13=82), NRPN/CC94 leakage, SInt ghost on Intro, peer CC11=110
    {
        std::vector<RawMidiEv> evs;
        addTimeSig(evs, 0, 4, 4);
        addTempo(evs, 0, 114.0);
        addMeta(evs, 0, 0x06, "SFF2");
        addMeta(evs, 0, 0x06, "SInt");
        addXgSysEx(evs, 0, {0x43, 0x10, 0x4C, 0x00, 0x00, 0x7E, 0x00, 0xF7}); // XG System On
        addXgPartParam(evs, 0, 11, 0x0B, 94); // Acc1 XG vol = 94
        addXgPartParam(evs, 0, 13, 0x0B, 82); // Acc3 Pad XG vol = 82
        addVoice(evs, 0, 9, 127, 0, 0);
        addVoice(evs, 0, 10, 0, 0, 33);
        addVoice(evs, 0, 11, 0, 0, 0);
        addVoice(evs, 0, 13, 0, 0, 89);
        addCc(evs, 0, 9, 7, 104); addCc(evs, 0, 9, 11, 110);
        addCc(evs, 0, 10, 7, 100); addCc(evs, 0, 10, 11, 110);
        // Intentionally NO CC7 on ch11/ch13 (must come from XG SysEx 94 & 82!), NO CC11 on ch13 (must inherit peer median 110!)
        // Proprietary Yamaha NRPN + XG Variation Send CC94 (must be stripped for KSV-016 PASS!)
        addCc(evs, 0, 11, 99, 1); addCc(evs, 0, 11, 98, 32); addCc(evs, 0, 11, 6, 64);
        addCc(evs, 0, 13, 94, 40);

        // Intro A: ONLY ch9 Drum has notes! ch10/11/13 are 0-note SInt ghosts -> must NOT get dummy tick-0 CC7/CC11 in i1cv1
        addMeta(evs, 0, 0x06, "Intro A");
        addNote(evs, 0, 240, 9, 36, 100);

        // Main A: all 4 channels active
        addMeta(evs, bar, 0x06, "Main A");
        addNote(evs, bar, bar + 240, 9, 36, 100);
        addNote(evs, bar, bar + 960, 10, 36, 98);
        addNote(evs, bar, bar + 960, 11, 60, 86);
        addNote(evs, bar, bar + 1440, 13, 60, 80);
        addNote(evs, bar, bar + 1440, 13, 64, 80);
        addNote(evs, bar, bar + 1440, 13, 67, 80);

        std::vector<Ctb2Spec> specs = {
            {9, "Drums", 9, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 1, 0, false},
            {10, "Bass", 10, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 0, 2, true},
            {11, "Piano", 11, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 0, 2, false},
            {13, "WarmPad", 13, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 0, 2, false},
        };
        const fs::path p10 = work / "SYNTH_EXP10_XG_MIX.sty";
        writeBytes(p10, buildSty(ppqn, evs, bar * 2, {buildCseg("Intro A,Main A", specs)}));

        const auto run = runStandardExportOnSty(p10, "t4_exp10");
        const auto* k16 = run.smf_val.find("KSV-016");
        CHECK("T4a: KSV-016 == PASS (0 leaked Yamaha NRPN CC99/CC98 or XG CC94)",
              run.snap.ok && k16 && k16->status == "PASS");

        const Element* v1 = findElement(run.korg_style, "v1cv1");
        int ch11Cc7 = -1, ch13Cc7 = -1, ch13Cc11 = -1;
        if (v1) {
            for (const auto& e : v1->events) {
                if (e.tick == 0 && (e.status & 0xF0u) == 0xB0u) {
                    const uint8_t ch = e.status & 0x0Fu;
                    if (ch == 11 && e.d1 == 7) ch11Cc7 = e.d2;
                    if (ch == 13 && e.d1 == 7) ch13Cc7 = e.d2;
                    if (ch == 13 && e.d1 == 11) ch13Cc11 = e.d2;
                }
            }
        }
        CHECK("T4b: XG SysEx part volumes injected (ch12 CC7==94, ch14 Pad CC7==82, not hardcoded 100)",
              ch11Cc7 == 94 && ch13Cc7 == 82);
        CHECK("T4c: Missing CC11 inherits section median active CC11 (110) rather than slamming 127",
              ch13Cc11 == 110);

        const Element* i1 = findElement(run.korg_style, "i1cv1");
        int ghostIntroCcs = 0;
        if (i1) {
            for (const auto& e : i1->events) {
                if (e.tick == 0 && (e.status & 0xF0u) == 0xB0u && (e.d1 == 7 || e.d1 == 11)) {
                    const uint8_t ch = e.status & 0x0Fu;
                    if (ch != kDrumCh) ++ghostIntroCcs;
                }
            }
        }
        CHECK("T4d: 0-note SInt ghost channels do NOT inject dummy tick-0 CC7/CC11 into i1cv1",
              i1 != nullptr && ghostIntroCcs == 0);

#ifdef __APPLE__
        if (v1) {
            // Compare rendered Pad solo RMS against an identical reference element explicitly at CC7=82
            Element refEl = *v1;
            const double gotDb = renderSoloChannelRmsDb(*v1, run.korg_style.ppqn, run.korg_style.mpqn, 13);
            for (auto& e : refEl.events) {
                if (e.tick == 0 && e.status == (0xB0u | 13u) && e.d1 == 7) e.d2 = 82;
                if (e.tick == 0 && e.status == (0xB0u | 13u) && e.d1 == 11) e.d2 = 110;
            }
            const double refDb = renderSoloChannelRmsDb(refEl, run.korg_style.ppqn, run.korg_style.mpqn, 13);
            CHECK("T4e (macOS DLSMusicDevice): ch14 Pad solo RMS within +-2.5 dB of XG vol=82 reference",
                  std::isfinite(gotDb) && std::isfinite(refDb) && std::abs(gotDb - refDb) <= 2.5);
        }
#endif
    }

    // Part B: EXP14 repro — MegaVoice Bass (63/60/23) & MegaVoice Guitar (63/120/21) velocity layers
    {
        std::vector<RawMidiEv> evs;
        addTimeSig(evs, 0, 4, 4);
        addTempo(evs, 0, 102.0);
        addMeta(evs, 0, 0x06, "SFF2");
        addMeta(evs, 0, 0x06, "SInt");
        addVoice(evs, 0, 9, 127, 0, 0);
        addVoice(evs, 0, 10, 63, 60, 23);  // MegaVoice Finger Bass
        addVoice(evs, 0, 12, 63, 120, 21); // MegaVoice Steel Guitar
        addCc(evs, 0, 9, 7, 104); addCc(evs, 0, 10, 7, 102); addCc(evs, 0, 12, 7, 98);

        addMeta(evs, 0, 0x06, "Main A");
        addNote(evs, 0, 240, 9, 36, 100);
        // MegaVoice Bass: open-soft (vel 14, 18), open-med (32), dead/mute (78), slide (112)
        addNote(evs, 0, 480, 10, 36, 14);
        addNote(evs, 480, 960, 10, 43, 18);
        addNote(evs, 960, 1440, 10, 36, 32);
        addNote(evs, 1440, 1680, 10, 40, 78);
        addNote(evs, 1680, 1920, 10, 43, 112);
        // MegaVoice Guitar: open-soft (vel 12, 19), open-med (35), open-hard (55), mute (72), slide (118) + FX key (96)
        addNote(evs, 0, 480, 12, 52, 12);
        addNote(evs, 0, 480, 12, 55, 19);
        addNote(evs, 480, 960, 12, 60, 35);
        addNote(evs, 960, 1440, 12, 64, 55);
        addNote(evs, 1440, 1680, 12, 55, 72);
        addNote(evs, 1680, 1920, 12, 60, 118);
        addNote(evs, 1700, 1800, 12, 96, 100); // FX noise trigger -> stripped!

        std::vector<Ctb2Spec> specs = {
            {9, "Drums", 9, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 1, 0, false},
            {10, "MegaBass", 10, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 0, 2, true},
            {12, "MegaGtr", 12, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 0, 2, false},
        };
        const fs::path p14 = work / "SYNTH_EXP14_MEGAVOICE.sty";
        writeBytes(p14, buildSty(ppqn, evs, bar, {buildCseg("Main A", specs)}));

        const auto run = runStandardExportOnSty(p14, "t4_exp14");
        const Element* v1 = findElement(run.korg_style, "v1cv1");
        uint8_t bassMinVel = 127, gtrMinVel = 127;
        int bassLe20 = 0, gtrLe20 = 0, gtrFx96 = 0, bassNotes = 0, gtrNotes = 0;
        if (v1) {
            for (const auto& e : v1->events) {
                if ((e.status & 0xF0u) != 0x90u || e.d2 == 0) continue;
                const uint8_t ch = e.status & 0x0Fu;
                if (ch == kBassCh) {
                    ++bassNotes;
                    bassMinVel = std::min(bassMinVel, e.d2);
                    if (e.d2 <= 20) ++bassLe20;
                } else if (ch == 12) {
                    ++gtrNotes;
                    gtrMinVel = std::min(gtrMinVel, e.d2);
                    if (e.d2 <= 20) ++gtrLe20;
                    if (e.d1 >= 96) ++gtrFx96;
                }
            }
        }
        CHECK("T4f: MegaVoice Bass (ch9) & Guitar (ch13) translate open-soft layers (min_vel >= 38, vel<=20 count == 0, FX>=96 stripped)",
              run.snap.ok && bassNotes == 5 && gtrNotes == 6 &&
              bassMinVel >= 38 && gtrMinVel >= 38 && bassLe20 == 0 && gtrLe20 == 0 && gtrFx96 == 0);
    }

    std::error_code ec;
    fs::remove_all(work, ec);
}

// ── Test 5: Sound Mapping Zero Silent/Piano Fallbacks (Both Standard Export & exportPa5xSmf) ──
void test_sound_mapping_zero_silent_piano_fallbacks() {
    std::printf("\n[5/6] test_sound_mapping_zero_silent_piano_fallbacks\n");
    const uint16_t ppqn = 480;
    const uint32_t bar = ppqn * 4;
    const fs::path work = freshTempDir("t5_in");

    // EXP15 repro: 2 known voices + 5 unknown vendor-private / SFX / unbanked tracks
    std::vector<RawMidiEv> evs;
    addTimeSig(evs, 0, 4, 4);
    addTempo(evs, 0, 110.0);
    addMeta(evs, 0, 0x06, "SFF2");
    addMeta(evs, 0, 0x06, "SInt");
    addVoice(evs, 0, 8, 126, 0, 0);   // Perc
    addVoice(evs, 0, 9, 127, 0, 0);   // Drum
    addVoice(evs, 0, 10, 0, 0, 33);   // Finger Bass
    addVoice(evs, 0, 11, 65, 12, 45); // Unknown vendor-private bank
    addVoice(evs, 0, 12, 71, 33, 99); // Unknown vendor-private bank
    addVoice(evs, 0, 13, 66, 7, 122); // Unknown vendor-private Pad
    addVoice(evs, 0, 14, 0, 0, 125);  // GM SFX range
    // ch15: unbanked (no Bank/PC at all!)

    addMeta(evs, 0, 0x06, "Main A");
    addNote(evs, 0, 240, 8, 60, 90);
    addNote(evs, 0, 240, 9, 36, 105);
    addNote(evs, 0, 960, 10, 36, 98);
    addNote(evs, 0, 960, 11, 60, 84); addNote(evs, 0, 960, 11, 64, 84); addNote(evs, 0, 960, 11, 67, 84);
    addNote(evs, 0, 960, 12, 60, 80); addNote(evs, 0, 960, 12, 67, 80);
    addNote(evs, 0, 1440, 13, 48, 70); addNote(evs, 0, 1440, 13, 52, 70); addNote(evs, 0, 1440, 13, 55, 70);
    addNote(evs, 480, 960, 14, 60, 82);
    addNote(evs, 960, 1440, 15, 64, 78);

    std::vector<Ctb2Spec> specs = {
        {8, "Perc", 8, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 1, 0, false},
        {9, "Drums", 9, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 1, 0, false},
        {10, "Bass", 10, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 0, 2, true},
        {11, "Track 1", 11, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 0, 2, false},
        {12, "CustomSy", 12, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 0, 2, false},
        {13, "Part 3", 13, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 0, 2, false},
        {14, "Ring1", 14, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 0, 2, false},
        {15, "User 5", 15, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 0, 1, false},
    };
    const fs::path p15 = work / "SYNTH_EXP15_UNKNOWN.sty";
    writeBytes(p15, buildSty(ppqn, evs, bar, {buildCseg("Main A", specs)}));

    auto verifyAllActiveHaveValidBankPc = [](const exporters::korg::Style& s, int& missingCount, int& wrongFamilyCount) {
        missingCount = 0;
        wrongFamilyCount = 0;
        for (const auto& el : s.elements) {
            std::set<uint8_t> activeChs;
            std::map<uint8_t, int> msb, lsb, pc;
            for (const auto& e : el.events) {
                const uint8_t hi = e.status & 0xF0u;
                const uint8_t ch = e.status & 0x0Fu;
                if (hi == 0x90u && e.d2 > 0) activeChs.insert(ch);
                if (e.tick == 0) {
                    if (hi == 0xB0u && e.d1 == 0) msb[ch] = e.d2;
                    else if (hi == 0xB0u && e.d1 == 32) lsb[ch] = e.d2;
                    else if (hi == 0xC0u) pc[ch] = e.d1;
                }
            }
            for (uint8_t ch : activeChs) {
                if (!msb.count(ch) || !lsb.count(ch) || !pc.count(ch)) {
                    ++missingCount;
                } else {
                    const bool isDrum = (ch == kDrumCh || ch == kPercCh);
                    const int wantMsb = isDrum ? 120 : 121;
                    if (msb[ch] != wantMsb) ++wrongFamilyCount;
                }
            }
        }
    };

    const auto run15A = runStandardExportOnSty(p15, "t5_exp15_A");
    int miss15A = 99, wrong15A = 99;
    verifyAllActiveHaveValidBankPc(run15A.korg_style, miss15A, wrong15A);
    CHECK("T5a: EXP15 Standard Export emits valid tick-0 (CC0,CC32,PC) on 100% of active channels with right MSB family",
          run15A.snap.ok && miss15A == 0 && wrong15A == 0);

    // GUI Path B exportPa5xSmf() on BOTH EXP15 and SYNTH_FULL_SFF2.sty
    importers::sff1::Sff1Reader reader;
    importers::sff1::Sff1ToUasfMapper mapper;
    const auto canon15 = mapper.map(reader.parseFile(p15.string()));
    const auto exp15B = style_edit::exportPa5xSmf(canon15.style);
    int miss15B = 99, wrong15B = 99;
    if (exp15B.ok) verifyAllActiveHaveValidBankPc(exp15B.korg, miss15B, wrong15B);
    CHECK("T5b: EXP15 GUI Path B exportPa5xSmf() emits valid tick-0 (CC0,CC32,PC) on 100% of active channels",
          exp15B.ok && miss15B == 0 && wrong15B == 0);

    const auto canonFull = mapper.map(reader.parseFile(syntheticFixture("SYNTH_FULL_SFF2.sty").string()));
    const auto expFullB = style_edit::exportPa5xSmf(canonFull.style);
    int missFullB = 99, wrongFullB = 99;
    if (expFullB.ok) verifyAllActiveHaveValidBankPc(expFullB.korg, missFullB, wrongFullB);
    CHECK("T5c: SYNTH_FULL_SFF2.sty via exportPa5xSmf() emits valid tick-0 (CC0,CC32,PC) on 100% of active channels",
          expFullB.ok && missFullB == 0 && wrongFullB == 0);

    // T5d: Tightened independent_acceptance_gate catches missing tick-0 Bank/PC and minor-3rd-in-CV1 collapse
    {
        uasf::StyleDefinition srcMinor = canon15.style;
        for (auto& sec : srcMinor.sections) {
            if (sec.type == uasf::SectionType::Main1) {
                for (auto& tr : sec.tracks) {
                    if (!tr.is_drum) {
                        tr.articulation.has_casm_meta = true;
                        tr.articulation.source_chord_type = 0x08; // Minor
                    }
                }
            }
        }
        exporters::korg::Style broken = exp15B.korg;
        for (auto& el : broken.elements) {
            if (el.marker == "v1cv1") {
                el.events.erase(
                    std::remove_if(el.events.begin(), el.events.end(), [](const Event& e) {
                        const uint8_t hi = e.status & 0xF0;
                        return hi == 0xC0 || (hi == 0xB0 && (e.d1 == 0 || e.d1 == 32));
                    }),
                    el.events.end());
                // Inject minor-3rd D# (63) without major-3rd E (64) on chord-driven channels
                for (auto& e : el.events) {
                    if (isChordDriven(e.status & 0x0F) &&
                        ((e.status & 0xF0) == 0x90 || (e.status & 0xF0) == 0x80) && (e.d1 % 12) == 4) {
                        e.d1 = static_cast<uint8_t>(e.d1 - 1);
                    }
                }
                el.events.push_back({0, static_cast<uint8_t>(0x90 | 11), 63, 90});
                el.events.push_back({384, static_cast<uint8_t>(0x80 | 11), 63, 0});
            }
        }
        Report dummyRep{};
        quality::GateInputs gi{};
        gi.source = &srcMinor;
        gi.final_style = &broken;
        gi.report = &dummyRep;
        const auto gateRes = quality::evaluateIndependentAcceptance(gi);
        bool caughtMissingVoice = false;
        bool caughtMinorInCv1 = false;
        for (const auto& d : gateRes.dimensions) {
            if (d.id == "unresolved_critical_voices" && d.verdict == "FAIL") caughtMissingVoice = true;
            if (d.id == "chord_variation_fidelity" && d.verdict == "FAIL") caughtMinorInCv1 = true;
        }
        CHECK("T5d: Tightened independent_acceptance_gate catches missing tick-0 Bank/PC & minor-3rd-in-CV1 collapse",
              caughtMissingVoice && caughtMinorInCv1);
    }

    std::error_code ec;
    fs::remove_all(work, ec);
}

// ── Test 6: LiveHost importKorgSmf() -> StylePlayer Preserves Voices, Break, Intro/Ending & Chords ──
void test_livehost_import_korg_smf_preserves_voices_break_and_chords() {
    std::printf("\n[6/6] test_livehost_import_korg_smf_preserves_voices_break_and_chords\n");
    const uint16_t ppqn = 480;
    const uint32_t bar = ppqn * 4;
    const fs::path work = freshTempDir("t6_in");

    // Direct ntt.cpp contract check: Major source chord MUST NOT snap B (71) -> G (67) over C Major!
    CHECK("T6a: ntt.cpp honors Major source chord (B4=71 stays B4 over C Major Melody NTT, not snapped to G4=67)",
          music::transpose(71, arranger::chords::CMaj, music::NtrRule::RootTransposition,
                           music::NttMode::Melody, 60, {}) == 71 &&
          music::transpose(71, arranger::chords::CMaj, music::NtrRule::RootTransposition,
                           music::NttMode::Melody, 60, {}, arranger::ChordType::Major) == 71);

    // Build synthetic style with Intro A (authored progression), Main A (C Maj + B passing tone), Break, Ending A
    std::vector<RawMidiEv> evs;
    addTimeSig(evs, 0, 4, 4);
    addTempo(evs, 0, 120.0);
    addMeta(evs, 0, 0x06, "SFF2");
    addMeta(evs, 0, 0x06, "SInt");
    addVoice(evs, 0, 8, 126, 0, 40);  // Latin Perc (ch8 -> Korg kPercCh=10)
    addVoice(evs, 0, 9, 127, 0, 0);   // Drum
    addVoice(evs, 0, 10, 0, 0, 33);   // Finger Bass
    addVoice(evs, 0, 11, 0, 0, 25);   // Steel Guitar
    addVoice(evs, 0, 13, 0, 0, 89);   // Warm Pad

    // Intro A (1 bar): authored G-B-D -> C-E-G progression (D=62, F#=66, A=69, B=71!)
    addMeta(evs, 0, 0x06, "Intro A");
    addNote(evs, 0, 480, 11, 62, 85);
    addNote(evs, 0, 480, 11, 66, 85);
    addNote(evs, 0, 480, 11, 69, 85);
    addNote(evs, 480, 960, 11, 71, 85);

    // Main A (1 bar): pure C Major + leading tone B4 (71), plus Percussion on ch8
    const uint32_t m1 = bar;
    addMeta(evs, m1, 0x06, "Main A");
    addNote(evs, m1, m1 + 240, 8, 62, 90);  // Conga on ch8 (Korg ch11 Perc!)
    addNote(evs, m1, m1 + 240, 9, 36, 100);
    addNote(evs, m1, m1 + 480, 10, 36, 95);
    addNote(evs, m1, m1 + 480, 11, 60, 88);
    addNote(evs, m1, m1 + 480, 11, 64, 88);
    addNote(evs, m1, m1 + 480, 11, 67, 88);
    addNote(evs, m1 + 480, m1 + 960, 11, 71, 84); // B4 passing tone
    addNote(evs, m1, m1 + 960, 13, 60, 72);
    addNote(evs, m1, m1 + 960, 13, 64, 72);
    addNote(evs, m1, m1 + 960, 13, 67, 72);

    // Fill In BA (Break, 1 bar)
    const uint32_t br = bar * 2;
    addMeta(evs, br, 0x06, "Fill In BA");
    addNote(evs, br, br + 240, 9, 38, 105);
    addNote(evs, br, br + 480, 11, 60, 90);

    // Ending A (1 bar): authored chromatic descent E-Eb-D-C (64, 63, 62, 60)
    const uint32_t e1 = bar * 3;
    addMeta(evs, e1, 0x06, "Ending A");
    addNote(evs, e1 + 0, e1 + 240, 11, 64, 86);
    addNote(evs, e1 + 240, e1 + 480, 11, 63, 86);
    addNote(evs, e1 + 480, e1 + 720, 11, 62, 86);
    addNote(evs, e1 + 720, e1 + 960, 11, 60, 86);

    std::vector<Ctb2Spec> specs = {
        {8, "Perc", 8, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 1, 0, false},
        {9, "Drums", 9, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 1, 0, false},
        {10, "Bass", 10, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 0, 2, true},
        {11, "StGtr", 11, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 0, 1, false},
        {13, "WarmPad", 13, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 0, 2, false},
    };
    const fs::path pLive = work / "SYNTH_LIVEHOST_ROUNDTRIP.sty";
    writeBytes(pLive, buildSty(ppqn, evs, bar * 4, {buildCseg("Intro A,Main A,Fill In BA,Ending A", specs)}));

    const auto run = runStandardExportOnSty(pLive, "t6_run");
    CHECK("T6b: Standard Export produces valid .mid with Break 'br'",
          run.snap.ok && findElement(run.korg_style, "br") != nullptr);

    const auto imp = style_edit::importKorgSmf(run.mid_bytes, "LiveTest", style_edit::SoundLoss::KeepFirst);
    bool hasBreakSec = false;
    int introIdx = -1, mainIdx = -1, endIdx = -1;
    for (size_t i = 0; i < imp.style.sections.size(); ++i) {
        const auto t = imp.style.sections[i].type;
        if (t == uasf::SectionType::Break) hasBreakSec = true;
        if (t == uasf::SectionType::Intro1) introIdx = static_cast<int>(i);
        if (t == uasf::SectionType::Main1) mainIdx = static_cast<int>(i);
        if (t == uasf::SectionType::Ending1) endIdx = static_cast<int>(i);
    }
    CHECK("T6c: importKorgSmf() loads Break section cleanly (does not drop 'br')",
          imp.ok && hasBreakSec && introIdx >= 0 && mainIdx >= 0 && endIdx >= 0);

    // Run StylePlayer over Intro1, Main1, Ending1 and capture scheduled MIDI events for that section only!
    auto runSectionInPlayer = [&](int secIdx, arranger::Chord chord) {
        realtime::RealtimeClock clock;
        midi::MidiScheduler sched;
        midi::PanicHandler panic;
        std::vector<uasf::MidiEvent> captured;
        sched.setOutputCallback([&](const uasf::MidiEvent& ev) { captured.push_back(ev); });
        arranger::StylePlayer player(clock, sched, panic);
        if (secIdx < 0 || !player.loadStyle(imp.style)) return captured;
        player.start(secIdx);
        player.setChord(chord);
        const int64_t barTicks = std::max<int64_t>(clock.ticksPerBar(), 1);
        player.tick();
        sched.advanceTo(clock.getPosition());
        while (player.isPlaying()) {
            clock.advance(256);
            if (clock.getPosition() >= barTicks) break; // stop strictly before handoff to next section
            player.tick();
            sched.advanceTo(clock.getPosition());
        }
        player.stop();
        return captured;
    };

    const auto mainEvs = runSectionInPlayer(mainIdx, arranger::chords::CMaj);
    int pcSent = 0, cc0Sent = 0, cc32Sent = 0;
    int percMsb = -1;
    std::set<int> mainAcc1Pitches;
    for (const auto& e : mainEvs) {
        if (e.type == uasf::MidiEventType::ProgramChange) ++pcSent;
        else if (e.type == uasf::MidiEventType::ControlChange && e.data1 == 0) {
            ++cc0Sent;
            if (e.channel == 8) percMsb = e.data2; // Korg kPercCh=10 -> sourceCh=8
        } else if (e.type == uasf::MidiEventType::ControlChange && e.data1 == 32) {
            ++cc32Sent;
        } else if (e.type == uasf::MidiEventType::NoteOn && e.data2 > 0 && e.channel == 11) {
            mainAcc1Pitches.insert(e.data1);
        }
    }
    CHECK("T6d: StylePlayer dispatches PC, CC0, CC32 on active channels including MSB=120 on Percussion (NEVER Piano!)",
          pcSent >= 4 && cc0Sent >= 4 && cc32Sent >= 4 && percMsb == 120);
    CHECK("T6e: Main1 on CMaj keeps C-E-G-B untouched (0 unintended pitch mutations, 0 spurious A/A#)",
          mainAcc1Pitches == std::set<int>({60, 64, 67, 71}));

    // Verify Bypass (NTR=1, NTT=0) under a NON-C chord (GMaj) so transposition would visibly mutate pitches if Bypass failed!
    const auto introEvs = runSectionInPlayer(introIdx, arranger::chords::GMaj);
    std::set<int> introPitches;
    for (const auto& e : introEvs) {
        if (e.type == uasf::MidiEventType::NoteOn && e.data2 > 0 && e.channel == 11) introPitches.insert(e.data1);
    }
    const auto endEvs = runSectionInPlayer(endIdx, arranger::chords::GMaj);
    std::set<int> endPitches;
    for (const auto& e : endEvs) {
        if (e.type == uasf::MidiEventType::NoteOn && e.data2 > 0 && e.channel == 11) endPitches.insert(e.data1);
    }
    CHECK("T6f: Intro1 & Ending1 authored progressions survive StylePlayer untouched even on GMaj (Bypass NTR=1, NTT=0)",
          introPitches == std::set<int>({62, 66, 69, 71}) &&
          endPitches == std::set<int>({60, 62, 63, 64}));

    std::error_code ec;
    fs::remove_all(work, ec);
}

// ── Test 7: CCR-05 Round-1 Audit Regressions (P1-1 UASF tempos, P1-2 rubato CC warp, P2-1 drum len-1, P2-2 gate) ──
void test_ccr05_round1_audit_regressions() {
    std::printf("\n[7/7] test_ccr05_round1_audit_regressions\n");
    const fs::path work = freshTempDir("t7_in");

    // Helper: measure Ending A last-bar IOI / first-bar IOI ratio on a given channel
    auto measureIoiRatio = [](const Element* el, uint8_t kch) -> double {
        if (!el) return 0.0;
        std::vector<uint32_t> onsets;
        for (const auto& e : el->events) {
            if ((e.status & 0xF0u) == 0x90u && e.d2 > 0 && (e.status & 0x0Fu) == kch) {
                onsets.push_back(e.tick);
            }
        }
        std::sort(onsets.begin(), onsets.end());
        onsets.erase(std::unique(onsets.begin(), onsets.end()), onsets.end());
        if (onsets.size() < 8) return 0.0;
        std::vector<double> iois;
        for (size_t i = 1; i < onsets.size(); ++i) iois.push_back(static_cast<double>(onsets[i] - onsets[i - 1]));
        const double firstAvg = (iois[0] + iois[1] + iois[2]) / 3.0;
        const size_t m = iois.size();
        const double lastAvg = (iois[m - 1] + iois[m - 2] + iois[m - 3]) / 3.0;
        return firstAvg > 1.0 ? (lastAvg / firstAvg) : 0.0;
    };

    // ── T7a (P1-1): UASF serialize -> deserialize preserves section.tempos & Path B ritardando ──
    {
        const uint16_t ppqn = 480;
        const uint32_t bar = 4 * ppqn;
        std::vector<RawMidiEv> evs;
        addTimeSig(evs, 0, 4, 4);
        addTempo(evs, 0, 108.0);
        addMeta(evs, 0, 0x06, "SFF1");
        addMeta(evs, 0, 0x06, "SInt");
        addVoice(evs, 0, 9, 127, 0, 0);
        addVoice(evs, 0, 11, 0, 0, 0);

        addMeta(evs, 0, 0x06, "Main A");
        addNote(evs, 0, 240, 9, 36, 100);
        addNote(evs, 0, 480, 11, 60, 88);

        // Ending A (3 bars): 108 -> 92 -> 76 BPM with quarter-note melody
        const uint32_t eStart = bar;
        addMeta(evs, eStart, 0x06, "Ending A");
        addTempo(evs, eStart, 108.0);
        addTempo(evs, eStart + bar, 92.0);
        addTempo(evs, eStart + bar * 2, 76.0);
        for (int b = 0; b < 3; ++b) {
            for (int beat = 0; beat < 4; ++beat) {
                const uint32_t tk = eStart + static_cast<uint32_t>(b) * bar + static_cast<uint32_t>(beat) * ppqn;
                addNote(evs, tk, tk + 240, 11, static_cast<uint8_t>(60 + beat), 85);
            }
        }
        const fs::path pSty = work / "SYNTH_P1_1_UASF_TEMPO.sty";
        writeBytes(pSty, buildSty(ppqn, evs, bar * 4, {}));

        importers::sff1::Sff1Reader reader;
        importers::sff1::Sff1ToUasfMapper mapper;
        const auto canon = mapper.map(reader.parseFile(pSty.string()));
        std::vector<std::pair<uint32_t, uint32_t>> origEndTempos;
        for (const auto& s : canon.style.sections) {
            if (s.type == uasf::SectionType::Ending1) origEndTempos = s.tempos;
        }

        uasf::UasfSerializer ser;
        uasf::UasfDeserializer de;
        const auto bin = ser.serialize(canon.style);
        const auto back = de.deserialize(bin.data);
        std::vector<std::pair<uint32_t, uint32_t>> backEndTempos;
        if (back.success) {
            for (const auto& s : back.style.sections) {
                if (s.type == uasf::SectionType::Ending1) backEndTempos = s.tempos;
            }
        }
        const auto expBack = style_edit::exportPa5xSmf(back.style);
        const double ioiRatio = expBack.ok ? measureIoiRatio(findElement(expBack.korg, "e1cv1"), 11) : 0.0;
        CHECK("T7a (P1-1): UASF serialize->deserialize preserves section.tempos & Path B ritardando (IOI >= 1.30x)",
              bin.success && back.success &&
              origEndTempos.size() == 3 &&
              backEndTempos == origEndTempos &&
              expBack.ok && ioiRatio >= 1.30);
    }

    // ── T7b (P1-2): bake_rubato warps timed CC64 sustain & CC11 expression identically to notes ──
    {
        const uint16_t ppqn = 480;
        const uint32_t bar = 4 * ppqn;
        std::vector<RawMidiEv> evs;
        addTimeSig(evs, 0, 4, 4);
        addTempo(evs, 0, 108.0);
        addMeta(evs, 0, 0x06, "SFF1");
        addMeta(evs, 0, 0x06, "SInt");
        addVoice(evs, 0, 9, 127, 0, 0);
        addVoice(evs, 0, 11, 0, 0, 0);

        addMeta(evs, 0, 0x06, "Main A");
        addNote(evs, 0, 240, 9, 36, 100);
        addNote(evs, 0, 480, 11, 60, 88);

        // Ending A (3 bars): 108 -> 92 -> 76 BPM with tick-0 init CC7/CC11 plus timed CC64 & CC11 aligned to late notes
        const uint32_t eStart = bar;
        addMeta(evs, eStart, 0x06, "Ending A");
        addTempo(evs, eStart, 108.0);
        addTempo(evs, eStart + bar, 92.0);
        addTempo(evs, eStart + bar * 2, 76.0);
        addCc(evs, eStart, 11, 7, 100);
        addCc(evs, eStart, 11, 11, 115);

        // Bar 1 beat 1: note + CC64=127 at tick 0 (relative)
        addNote(evs, eStart, eStart + 480, 11, 60, 88);
        // Bar 2 beat 1 (rel tick 1920 @480 -> 1536 @384): note + CC64=127 at exact same tick
        addCc(evs, eStart + bar, 11, 64, 127);
        addNote(evs, eStart + bar, eStart + bar + 480, 11, 64, 88);
        addCc(evs, eStart + bar + 480, 11, 64, 0);
        addCc(evs, eStart + bar + 480, 11, 11, 90);
        // Bar 3 beat 1 (rel tick 3840 @480 -> 3072 @384): note + CC64=127 at exact same tick, CC11=60 at beat 2
        addCc(evs, eStart + bar * 2, 11, 64, 127);
        addNote(evs, eStart + bar * 2, eStart + bar * 2 + 480, 11, 67, 88);
        addCc(evs, eStart + bar * 2 + 480, 11, 64, 0);
        addCc(evs, eStart + bar * 2 + 480, 11, 11, 60);
        // Extra late note at bar 3 beat 2 to confirm CC11=60 aligns to its exact warped onset tick
        addNote(evs, eStart + bar * 2 + 480, eStart + bar * 2 + 960, 11, 72, 84);

        const fs::path pSty = work / "SYNTH_P1_2_RUBATO_CC.sty";
        writeBytes(pSty, buildSty(ppqn, evs, bar * 4, {}));

        const auto run = runStandardExportOnSty(pSty, "t7_rubato_cc");
        const Element* e1 = findElement(run.korg_style, "e1cv1");
        uint32_t note67Tick = UINT32_MAX, note72Tick = UINT32_MAX;
        uint32_t lastCc64OnTick = UINT32_MAX, cc11Val60Tick = UINT32_MAX;
        bool tick0InitPreserved = false;
        if (e1) {
            for (const auto& e : e1->events) {
                const uint8_t hi = e.status & 0xF0u, ch = e.status & 0x0Fu;
                if (ch != 11) continue;
                if (hi == 0x90u && e.d2 > 0) {
                    if (e.d1 == 67) note67Tick = e.tick;
                    else if (e.d1 == 72) note72Tick = e.tick;
                } else if (hi == 0xB0u) {
                    if (e.tick == 0 && e.d1 == 11 && e.d2 == 115) tick0InitPreserved = true;
                    if (e.d1 == 64 && e.d2 == 127) lastCc64OnTick = e.tick;
                    if (e.d1 == 11 && e.d2 == 60) cc11Val60Tick = e.tick;
                }
            }
        }
        const auto valErrs = validate(run.korg_style);
        // Bar 3 beat 1 unwarped is 3072 @384; warped under 108->92->76 BPM it shifts strictly past 3300!
        CHECK("T7b (P1-2): bake_rubato warps timed CC64 & CC11 identically to late notes (and tick-0 init stays 0)",
              run.snap.ok && valErrs.empty() && tick0InitPreserved &&
              note67Tick > 3200u && note67Tick != UINT32_MAX &&
              lastCc64OnTick == note67Tick &&
              note72Tick > note67Tick &&
              cc11Val60Tick == note72Tick);
    }

    // ── T7c (P2-1): Looping Main drum hit at len-1 stays at end of bar (NEVER wraps to tick 0) ──
    {
        const uint16_t ppqn = 384;
        const uint32_t bar = 4 * ppqn; // 1536 ticks
        std::vector<RawMidiEv> evs;
        addTimeSig(evs, 0, 4, 4);
        addTempo(evs, 0, 120.0);
        addMeta(evs, 0, 0x06, "SFF1");
        addMeta(evs, 0, 0x06, "SInt");
        addVoice(evs, 0, 9, 127, 0, 0);
        addVoice(evs, 0, 11, 0, 0, 0);

        addMeta(evs, 0, 0x06, "Main A");
        addNote(evs, 0, 120, 9, 36, 100);       // Kick at tick 0
        addNote(evs, 768, 888, 9, 38, 100);     // Snare at beat 3
        addNote(evs, bar - 1, bar, 9, 46, 95);  // Open hi-hat at exact len - 1 (tick 1535)!
        addNote(evs, 0, 384, 11, 60, 85);

        const fs::path pSty = work / "SYNTH_P2_1_DRUM_END.sty";
        writeBytes(pSty, buildSty(ppqn, evs, bar, {}));

        const auto run = runStandardExportOnSty(pSty, "t7_drum_end");
        const Element* v1 = findElement(run.korg_style, "v1cv1");
        int found46 = 0;
        uint32_t pitch46On = UINT32_MAX;
        if (v1) {
            for (const auto& e : v1->events) {
                if ((e.status & 0xF0u) == 0x90u && e.d2 > 0 && (e.status & 0x0Fu) == kDrumCh && e.d1 == 46) {
                    ++found46;
                    pitch46On = e.tick;
                }
            }
        }
        const auto* k10 = run.smf_val.find("KSV-010");
        CHECK("T7c (P2-1): Looping Main drum hit at len-1 stays at bar end (never wrapped to tick 0) & KSV-010 PASS",
              run.snap.ok && validate(run.korg_style).empty() &&
              k10 != nullptr && k10->status == "PASS" &&
              found46 == 1 && pitch46On >= bar - 4u && pitch46On < bar - 1u);
    }

    // ── T7d (P2-2): Tightened independent_acceptance_gate catches repeated-note rewrites & per-section unbaked rubato ──
    {
        const uint16_t ppqn = 480;
        const uint32_t bar = 4 * ppqn;
        std::vector<RawMidiEv> evs;
        addTimeSig(evs, 0, 4, 4);
        addTempo(evs, 0, 120.0);
        addMeta(evs, 0, 0x06, "SFF1");
        addMeta(evs, 0, 0x06, "SInt");
        addVoice(evs, 0, 9, 127, 0, 0);
        addVoice(evs, 0, 11, 0, 0, 0);

        // Intro A (2 bars, multi-tempo 120 -> 96 BPM) with repeated pitch C4 (60, 60, 64)
        addMeta(evs, 0, 0x06, "Intro A");
        addTempo(evs, 0, 120.0);
        addTempo(evs, bar, 96.0);
        addNote(evs, 0, 240, 11, 60, 88);
        addNote(evs, 480, 720, 11, 60, 88);
        addNote(evs, bar, bar + 480, 11, 64, 88);

        // Main A (1 bar)
        const uint32_t mStart = bar * 2;
        addMeta(evs, mStart, 0x06, "Main A");
        addTempo(evs, mStart, 120.0);
        addNote(evs, mStart, mStart + 240, 9, 36, 100);
        addNote(evs, mStart, mStart + 480, 11, 60, 88);

        // Ending A (2 bars, multi-tempo 120 -> 84 BPM)
        const uint32_t eStart = bar * 3;
        addMeta(evs, eStart, 0x06, "Ending A");
        addTempo(evs, eStart, 120.0);
        addTempo(evs, eStart + bar, 84.0);
        addNote(evs, eStart, eStart + 480, 11, 67, 86);
        addNote(evs, eStart + bar, eStart + bar + 480, 11, 60, 86);

        const fs::path pSty = work / "SYNTH_P2_2_GATE.sty";
        writeBytes(pSty, buildSty(ppqn, evs, bar * 5, {}));

        importers::sff1::Sff1Reader reader;
        importers::sff1::Sff1ToUasfMapper mapper;
        const auto parsed = reader.parseFile(pSty.string());
        const auto canon = mapper.map(parsed);
        MapOptions opt = MapOptions::referenceTranslatorV1();
        opt.section_tempos = sectionTemposFromSff1(parsed);
        const auto mapped = mapToKorg(canon.style, opt);
        const auto w = write(mapped.style);
        const auto smfVal = validator::validateBytes(w.bytes);

        auto evalDim11 = [&](const exporters::korg::Style& st, const Report& rep) -> std::string {
            quality::GateInputs gi{};
            gi.source = &canon.style;
            gi.final_style = &st;
            gi.report = &rep;
            gi.smf = &smfVal;
            gi.effective_mode = "faithful";
            const auto gr = quality::evaluateIndependentAcceptance(gi);
            for (const auto& d : gr.dimensions) {
                if (d.id == "melodic_intro_ending_preservation") return d.verdict;
            }
            return "MISSING";
        };

        // Baseline clean export must PASS Dim #11
        const std::string cleanVerdict = evalDim11(mapped.style, mapped.report);

        // (a) Rewrite ONE repeated C4 (60) -> E4 (64) in i1cv1: unique pitch set stays {60, 64}, multiset breaks!
        exporters::korg::Style mutatedPitch = mapped.style;
        for (auto& el : mutatedPitch.elements) {
            if (el.marker == "i1cv1") {
                bool mutatedOneOn = false, mutatedOneOff = false;
                for (auto& e : el.events) {
                    const uint8_t hi = e.status & 0xF0u, ch = e.status & 0x0Fu;
                    if (ch != 11) continue;
                    if (!mutatedOneOn && hi == 0x90u && e.d2 > 0 && e.d1 == 60) {
                        e.d1 = 64;
                        mutatedOneOn = true;
                    } else if (!mutatedOneOff && (hi == 0x80u || (hi == 0x90u && e.d2 == 0)) && e.d1 == 60) {
                        e.d1 = 64;
                        mutatedOneOff = true;
                    }
                }
            }
        }
        const std::string pitchFailVerdict = evalDim11(mutatedPitch, mapped.report);

        // (b) Second multi-tempo section (Ending A) unbaked while Intro A is baked (global count == 1!)
        MapOptions onlyIntroOpt = opt;
        onlyIntroOpt.section_tempos.erase(uasf::SectionType::Ending1);
        uasf::StyleDefinition srcUnbakedEnd = canon.style;
        for (auto& s : srcUnbakedEnd.sections) {
            if (s.type == uasf::SectionType::Ending1) s.tempos.clear(); // prevent Ending A from baking
        }
        const auto partialBaked = mapToKorg(srcUnbakedEnd, onlyIntroOpt);
        // Evaluate partialBaked against the TRUE source `canon.style` (where BOTH Intro A and Ending A are multi-tempo!)
        const std::string partialTempoVerdict = evalDim11(partialBaked.style, partialBaked.report);

        CHECK("T7d (P2-2a): Gate catches repeated-note pitch rewrite inside Intro/Ending (multiset check)",
              cleanVerdict == "PASS" && pitchFailVerdict == "FAIL");
        CHECK("T7e (P2-2b): Gate catches unbaked second multi-tempo section even when first section is baked",
              partialBaked.report.rubato_elements_baked == 1u && partialTempoVerdict == "FAIL");
    }

    std::error_code ec;
    fs::remove_all(work, ec);
}

// ── Test 8: CCR-05 Round-2 Audit Regressions (P2-1 minor/reallocated Intro, P2-2 MV 72..83, P2-3 shared-ch swap, STMP fuzz) ──
void test_ccr05_round2_audit_regressions() {
    std::printf("\n[8/8] test_ccr05_round2_audit_regressions\n");
    const fs::path work = freshTempDir("t8_in");

    auto evalDim11 = [](const uasf::StyleDefinition& src, const exporters::korg::Style& st,
                        const Report& rep, const validator::Result& smfVal) -> std::string {
        quality::GateInputs gi{};
        gi.source = &src;
        gi.final_style = &st;
        gi.report = &rep;
        gi.smf = &smfVal;
        gi.effective_mode = "faithful";
        const auto gr = quality::evaluateIndependentAcceptance(gi);
        for (const auto& d : gr.dimensions) {
            if (d.id == "melodic_intro_ending_preservation") return d.verdict;
        }
        return "MISSING";
    };

    // ── T8a (P2-1): Minor-only Intro track & reallocated low-channel Intro track pass intact, fail rewritten ──
    {
        const uint16_t ppqn = 480;
        const uint32_t bar = 4 * ppqn;
        std::vector<RawMidiEv> evs;
        addTimeSig(evs, 0, 4, 4);
        addTempo(evs, 0, 120.0);
        addMeta(evs, 0, 0x06, "SFF2");
        addMeta(evs, 0, 0x06, "SInt");
        addVoice(evs, 0, 0, 0, 0, 48);   // Low-channel ch 0 Strings (reallocated to free Acc slot by casm_track_allocator!)
        addVoice(evs, 0, 9, 127, 0, 0);
        addVoice(evs, 0, 11, 0, 0, 0);   // Acc1 Piano (minor-only chord_mute_mask = bit 8!)

        addMeta(evs, 0, 0x06, "Intro A");
        addNote(evs, 0, 480, 0, 65, 86);   // Low-ch Intro note F4 (65)
        addNote(evs, 0, 480, 11, 63, 88);  // Minor-only Intro note Eb4 (63)
        addNote(evs, 480, 960, 11, 67, 88);

        addMeta(evs, bar, 0x06, "Main A");
        addNote(evs, bar, bar + 240, 9, 36, 100);
        addNote(evs, bar, bar + 480, 11, 60, 88);

        std::vector<Ctb2Spec> specs = {
            // ch 0 -> routed to non-Korg low ch 0 (reallocated to free Acc slot by casm_track_allocator)
            {0, "Strings", 0, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 0, 1, false},
            {9, "Drums", 9, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 1, 0, false},
            // ch 11 -> minor-only nonconflicting track (bit 8 only, bit 0 == 0!), source Am (root=9, type=0x08)
            {11, "Piano", 11, 1, 0x0FFF, (1ULL << 8), 9, 0x08, 0, 2, false},
        };
        const fs::path pSty = work / "SYNTH_P2_1_MINOR_REALLOC.sty";
        writeBytes(pSty, buildSty(ppqn, evs, bar * 2, {buildCseg("Intro A,Main A", specs)}));

        importers::sff1::Sff1Reader reader;
        importers::sff1::Sff1ToUasfMapper mapper;
        const auto parsed = reader.parseFile(pSty.string());
        const auto canon = mapper.map(parsed);
        MapOptions opt = MapOptions::referenceTranslatorV1();
        opt.route = routeFromCasm(parsed);
        const auto intact = mapToKorg(canon.style, opt);
        const auto wIntact = write(intact.style);
        const auto vIntact = validator::validateBytes(wIntact.bytes);

        // Verify reallocated low-channel track AND minor-only track were BOTH audited and PASS when intact
        bool auditedLowCh = false, auditedMinorCh = false;
        for (const auto& aud : intact.report.intro_ending_pitch_audits) {
            if (aud.marker == "i1cv1" && aud.expected_pitches[65] == 1u) auditedLowCh = true;
            if (aud.marker == "i1cv1" && aud.expected_pitches[63] == 1u) auditedMinorCh = true;
        }
        const std::string intactVerdict = evalDim11(canon.style, intact.style, intact.report, vIntact);

        // Now force rewrite (exempt_intro_ending_rewrite = false) so Am minor-only track gets rewritten -> MUST FAIL!
        MapOptions rewriteOpt = opt;
        rewriteOpt.exempt_intro_ending_rewrite = false;
        const auto rewritten = mapToKorg(canon.style, rewriteOpt);
        const auto wRew = write(rewritten.style);
        const auto vRew = validator::validateBytes(wRew.bytes);
        const std::string rewrittenVerdict = evalDim11(canon.style, rewritten.style, rewritten.report, vRew);

        // Also mutate ONLY the reallocated low-channel note (65 -> 66) in output -> MUST FAIL!
        exporters::korg::Style mutLow = intact.style;
        for (auto& el : mutLow.elements) {
            if (el.marker == "i1cv1") {
                for (auto& e : el.events) {
                    if (((e.status & 0xF0u) == 0x90u || (e.status & 0xF0u) == 0x80u) && e.d1 == 65) e.d1 = 66;
                }
            }
        }
        const std::string mutLowVerdict = evalDim11(canon.style, mutLow, intact.report, vIntact);

        CHECK("T8a (P2-1): Minor-only & reallocated low-ch Intro tracks audited: PASS intact, FAIL rewritten/mutated",
              intact.ok && auditedLowCh && auditedMinorCh &&
              intactVerdict == "PASS" && rewrittenVerdict == "FAIL" && mutLowVerdict == "FAIL");
    }

    // ── T8b (P2-2): MegaVoice guitar Intro with pitches 72..83 passes intact, fails when 72..83 note rewritten ──
    {
        const uint16_t ppqn = 480;
        const uint32_t bar = 4 * ppqn;
        std::vector<RawMidiEv> evs;
        addTimeSig(evs, 0, 4, 4);
        addTempo(evs, 0, 120.0);
        addMeta(evs, 0, 0x06, "SFF2");
        addMeta(evs, 0, 0x06, "SInt");
        addVoice(evs, 0, 9, 127, 0, 0);
        addVoice(evs, 0, 12, 8, 0, 25); // MegaVoice Steel Guitar on Acc2 (ch12)

        addMeta(evs, 0, 0x06, "Intro A");
        addNote(evs, 0, 480, 12, 60, 18);     // lower note C4 (open-soft MV layer)
        addNote(evs, 0, 480, 12, 76, 20);     // upper guitar note E5 (76, in 72..83!)
        addNote(evs, 480, 960, 12, 81, 25);   // upper guitar note A5 (81, in 72..83!)
        addNote(evs, 960, 1100, 12, 102, 40); // MegaVoice FX fret-noise key (stripped by megavoice_translator)

        addMeta(evs, bar, 0x06, "Main A");
        addNote(evs, bar, bar + 240, 9, 36, 100);
        addNote(evs, bar, bar + 480, 12, 60, 22);

        std::vector<Ctb2Spec> specs = {
            {9, "Drums", 9, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 1, 0, false},
            {12, "MegaGtr", 12, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 0, 1, false},
        };
        const fs::path pSty = work / "SYNTH_P2_2_MV_72_83.sty";
        writeBytes(pSty, buildSty(ppqn, evs, bar * 2, {buildCseg("Intro A,Main A", specs)}));

        importers::sff1::Sff1Reader reader;
        importers::sff1::Sff1ToUasfMapper mapper;
        const auto parsed = reader.parseFile(pSty.string());
        auto canon = mapper.map(parsed);
        // Explicitly tag MegaLike profile on Intro A guitar track as well
        for (auto& s : canon.style.sections) {
            for (auto& tr : s.tracks) {
                if (tr.midi_channel == 12) tr.articulation.profile = uasf::ArticulationProfile::MegaLike;
            }
        }
        MapOptions opt = MapOptions::referenceTranslatorV1();
        opt.route = routeFromCasm(parsed);
        const auto mapped = mapToKorg(canon.style, opt);
        const auto w = write(mapped.style);
        const auto v = validator::validateBytes(w.bytes);

        bool has76And81Audited = false;
        for (const auto& aud : mapped.report.intro_ending_pitch_audits) {
            if (aud.marker == "i1cv1" && aud.expected_pitches[76] == 1u &&
                aud.expected_pitches[81] == 1u && aud.expected_pitches[102] == 0u) {
                has76And81Audited = true;
            }
        }
        const std::string intactVerdict = evalDim11(canon.style, mapped.style, mapped.report, v);

        // Mutate pitch 76 -> 75 inside i1cv1 -> MUST FAIL!
        exporters::korg::Style mut76 = mapped.style;
        for (auto& el : mut76.elements) {
            if (el.marker == "i1cv1") {
                for (auto& e : el.events) {
                    if (((e.status & 0xF0u) == 0x90u || (e.status & 0xF0u) == 0x80u) && e.d1 == 76) e.d1 = 75;
                }
            }
        }
        const std::string mut76Verdict = evalDim11(canon.style, mut76, mapped.report, v);

        CHECK("T8b (P2-2): MegaVoice guitar Intro 72..83 pitches audited (FX 102 excluded): PASS intact, FAIL if 76 rewritten",
              mapped.ok && has76And81Audited && intactVerdict == "PASS" && mut76Verdict == "FAIL");
    }

    // ── T8c (R2/R3 P2-3): Two source tracks sharing one target channel exchanging pitches at DIFFERENT ticks in real output SMF ──
    {
        uasf::StyleDefinition src;
        src.name = "SYNTH_SHARED_CH";
        src.format_version = "1.0";
        src.tempo_bpm = 120;
        src.resolution = 480;

        uasf::SectionDefinition intro;
        intro.type = uasf::SectionType::Intro1;
        intro.name = "Intro A";
        intro.bars = 1;
        intro.resolution = 480;
        intro.beats_per_bar = 4;
        intro.beat_note = 4;

        // Track 0 (srcCh=4 routed via CASM to dest_channel=11 Acc1): plays C4 (60) at tick 0
        uasf::TrackDefinition trA;
        trA.name = "PadA";
        trA.midi_channel = 4;
        trA.role = uasf::TrackRole::Accompaniment;
        trA.articulation.has_casm_meta = true;
        trA.articulation.dest_channel = 11;
        trA.articulation.chord_mute_mask = 0x3FFFFFFFFULL;
        trA.events = {
            {uasf::MidiEventType::NoteOn, 4, 60, 85, 0},
            {uasf::MidiEventType::NoteOff, 4, 60, 0, 480},
        };
        // Track 1 (srcCh=11 -> Acc1): plays E4 (64) at tick 480 (different tick -> 384 @ 384 PPQN!)
        uasf::TrackDefinition trB;
        trB.name = "PadB";
        trB.midi_channel = 11;
        trB.role = uasf::TrackRole::Accompaniment;
        trB.articulation.has_casm_meta = true;
        trB.articulation.dest_channel = 11;
        trB.articulation.chord_mute_mask = 0x3FFFFFFFFULL;
        trB.events = {
            {uasf::MidiEventType::NoteOn, 11, 64, 85, 480},
            {uasf::MidiEventType::NoteOff, 11, 64, 0, 960},
        };
        intro.tracks.push_back(trA);
        intro.tracks.push_back(trB);
        src.sections.push_back(intro);

        uasf::SectionDefinition main1 = intro;
        main1.type = uasf::SectionType::Main1;
        main1.name = "Main A";
        src.sections.push_back(main1);

        MapOptions opt = MapOptions::referenceTranslatorV1();
        opt.enable_casm_track_allocator = false; // keep both source tracks merged onto Acc1 (kch=11)
        opt.route[4] = 11;
        const auto mapped = mapToKorg(src, opt);
        const auto w = write(mapped.style);
        const auto back = parse(w.bytes);
        const auto v = validator::validateBytes(w.bytes);

        const std::string intactVerdict = evalDim11(src, back.style, mapped.report, v);

        // Mutate the ACTUAL output SMF (swapping (tick 0, 60) <-> (tick 384, 64) on ch 11 in i1cv1),
        // leaving mapped.report 100% UNTOUCHED and channel-11 pitch histogram {60:1, 64:1} IDENTICAL!
        exporters::korg::Style swappedOut = back.style;
        for (auto& el : swappedOut.elements) {
            if (el.marker == "i1cv1") {
                for (auto& e : el.events) {
                    const uint8_t hi = e.status & 0xF0u, ch = e.status & 0x0Fu;
                    if (ch != 11 || (hi != 0x90u && hi != 0x80u)) continue;
                    if (e.d1 == 60) e.d1 = 64;
                    else if (e.d1 == 64) e.d1 = 60;
                }
            }
        }
        const auto wSwap = write(swappedOut);
        const auto backSwap = parse(wSwap.bytes);
        const auto vSwap = validator::validateBytes(wSwap.bytes);
        const std::string outputSwapVerdict = evalDim11(src, backSwap.style, mapped.report, vSwap);

        CHECK("T8c (R3 P2-3): Swapping pitches at different ticks on shared Acc1 in real written SMF caught (FAIL)",
              mapped.ok && back.ok && backSwap.ok &&
              intactVerdict == "PASS" && outputSwapVerdict == "FAIL");
    }

    // ── T8e (R3 P2-1): Intro containing ONLY suppressed MegaVoice FX keyswitches passes Dim #11 cleanly ──
    {
        const uint16_t ppqn = 480;
        const uint32_t bar = 4 * ppqn;
        std::vector<RawMidiEv> evs;
        addTimeSig(evs, 0, 4, 4);
        addTempo(evs, 0, 120.0);
        addMeta(evs, 0, 0x06, "SFF2");
        addMeta(evs, 0, 0x06, "SInt");
        addVoice(evs, 0, 9, 127, 0, 0);
        addVoice(evs, 0, 12, 8, 0, 25); // MegaVoice Guitar on Acc2

        // Intro A contains ONLY MegaVoice FX keyswitch notes (>= 96) on ch12 -> all legitimately suppressed!
        addMeta(evs, 0, 0x06, "Intro A");
        addNote(evs, 0, 120, 12, 102, 40);
        addNote(evs, 480, 600, 12, 108, 45);

        addMeta(evs, bar, 0x06, "Main A");
        addNote(evs, bar, bar + 240, 9, 36, 100);
        addNote(evs, bar, bar + 480, 12, 60, 25);

        std::vector<Ctb2Spec> specs = {
            {9, "Drums", 9, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 1, 0, false},
            {12, "MegaGtr", 12, 1, 0x0FFF, 0x3FFFFFFFFULL, 0, 0x00, 0, 1, false},
        };
        const fs::path pSty = work / "SYNTH_R3_P2_1_FX_ONLY_INTRO.sty";
        writeBytes(pSty, buildSty(ppqn, evs, bar * 2, {buildCseg("Intro A,Main A", specs)}));

        importers::sff1::Sff1Reader reader;
        importers::sff1::Sff1ToUasfMapper mapper;
        const auto parsed = reader.parseFile(pSty.string());
        auto canon = mapper.map(parsed);
        for (auto& s : canon.style.sections) {
            for (auto& tr : s.tracks) {
                if (tr.midi_channel == 12) tr.articulation.profile = uasf::ArticulationProfile::MegaLike;
            }
        }
        MapOptions opt = MapOptions::referenceTranslatorV1();
        opt.route = routeFromCasm(parsed);
        const auto mapped = mapToKorg(canon.style, opt);
        const auto w = write(mapped.style);
        const auto back = parse(w.bytes);
        const auto v = validator::validateBytes(w.bytes);
        const std::string fxOnlyVerdict = evalDim11(canon.style, back.style, mapped.report, v);

        CHECK("T8e (R3 P2-1): Intro with ONLY suppressed MegaVoice FX keys sets audit_populated=true & PASSES Dim #11",
              mapped.ok && back.ok && mapped.report.intro_ending_audit_populated &&
              mapped.report.intro_ending_pitch_audits.empty() && fxOnlyVerdict == "PASS");
    }

    // ── T8f (R3 P2-2): Valid SMF byte stream with single mutated Intro pitch byte caught via parsed back.style ──
    {
        const uint16_t ppqn = 480;
        const uint32_t bar = 4 * ppqn;
        std::vector<RawMidiEv> evs;
        addTimeSig(evs, 0, 4, 4);
        addTempo(evs, 0, 120.0);
        addMeta(evs, 0, 0x06, "SFF1");
        addMeta(evs, 0, 0x06, "SInt");
        addVoice(evs, 0, 9, 127, 0, 0);
        addVoice(evs, 0, 11, 0, 0, 0);

        addMeta(evs, 0, 0x06, "Intro A");
        addNote(evs, 0, 480, 11, 62, 88);   // D4 (62)
        addNote(evs, 480, 960, 11, 66, 88); // F#4 (66)

        addMeta(evs, bar, 0x06, "Main A");
        addNote(evs, bar, bar + 240, 9, 36, 100);
        addNote(evs, bar, bar + 480, 11, 60, 88);

        const fs::path pSty = work / "SYNTH_R3_P2_2_SMF_BYTE_MUT.sty";
        writeBytes(pSty, buildSty(ppqn, evs, bar * 2, {}));

        importers::sff1::Sff1Reader reader;
        importers::sff1::Sff1ToUasfMapper mapper;
        const auto canon = mapper.map(reader.parseFile(pSty.string()));
        const auto mapped = mapToKorg(canon.style, MapOptions::referenceTranslatorV1());
        const auto w = write(mapped.style);
        // Flip the Intro A NoteOn + NoteOff pitch byte 62 -> 61 directly inside the serialized SMF bytes!
        std::vector<uint8_t> mutBytes = w.bytes;
        int flippedOn = 0, flippedOff = 0;
        for (size_t i = 0; i + 2 < mutBytes.size(); ++i) {
            if (mutBytes[i] == static_cast<uint8_t>(0x90 | 11) && mutBytes[i + 1] == 62 && mutBytes[i + 2] > 0 && flippedOn == 0) {
                mutBytes[i + 1] = 61;
                ++flippedOn;
            } else if (mutBytes[i] == static_cast<uint8_t>(0x80 | 11) && mutBytes[i + 1] == 62 && flippedOff == 0) {
                mutBytes[i + 1] = 61;
                ++flippedOff;
            }
        }
        const auto backMut = parse(mutBytes);
        const auto vMut = validator::validateBytes(mutBytes);
        const std::string preSerVerdict = evalDim11(canon.style, mapped.style, mapped.report, vMut);
        const std::string parsedMutVerdict = evalDim11(canon.style, backMut.style, mapped.report, vMut);

        CHECK("T8f (R3 P2-2): Single pitch byte mutated in serialized SMF bytes caught via parsed back.style (FAIL)",
              mapped.ok && flippedOn == 1 && flippedOff == 1 && backMut.ok &&
              validate(backMut.style).empty() && preSerVerdict == "PASS" && parsedMutVerdict == "FAIL");
    }

    // ── T8d (STMP hardening): Malformed UASF STMP blocks rejected cleanly (0 UB/ASan errors) ──
    {
        uasf::StyleDefinition st;
        st.name = "STMP_FUZZ";
        st.format_version = "1.0";
        st.tempo_bpm = 120;
        st.resolution = 480;
        uasf::SectionDefinition sec;
        sec.type = uasf::SectionType::Ending1;
        sec.name = "Ending A";
        sec.bars = 2;
        sec.resolution = 480;
        sec.beats_per_bar = 4;
        sec.beat_note = 4;
        sec.tempos = {{0u, 500000u}, {1920u, 650000u}};
        uasf::TrackDefinition tr;
        tr.name = "Acc1";
        tr.midi_channel = 11;
        tr.role = uasf::TrackRole::Accompaniment;
        tr.events = {
            {uasf::MidiEventType::NoteOn, 11, 60, 85, 0},
            {uasf::MidiEventType::NoteOff, 11, 60, 0, 480},
        };
        sec.tracks.push_back(tr);
        st.sections.push_back(sec);

        uasf::UasfSerializer ser;
        uasf::UasfDeserializer de;
        const auto good = ser.serialize(st);
        const char tag[4] = {'S', 'T', 'M', 'P'};
        const auto posIt = std::search(good.data.begin(), good.data.end(), tag, tag + 4);
        const bool foundTag = (posIt != good.data.end());
        const size_t stmpOff = foundTag ? static_cast<size_t>(posIt - good.data.begin()) : 0u;

        // 1. Truncated STMP payload (length = 0)
        std::vector<uint8_t> badTrunc(good.data.begin(), good.data.begin() + static_cast<std::ptrdiff_t>(stmpOff + 4));
        badTrunc.insert(badTrunc.end(), {0, 0, 0, 0}); // length = 0

        // 2. Bad version (ver = 2)
        std::vector<uint8_t> badVer = good.data;
        if (foundTag && stmpOff + 8 < badVer.size()) badVer[stmpOff + 8] = 2;

        // 3. Huge count (count = 5000 > kMaxSectionTempos)
        std::vector<uint8_t> badCount = good.data;
        if (foundTag && stmpOff + 11 < badCount.size()) {
            badCount[stmpOff + 10] = static_cast<uint8_t>(5000 & 0xFF);
            badCount[stmpOff + 11] = static_cast<uint8_t>((5000 >> 8) & 0xFF);
        }

        // 4. Zero mpqn (mpqn = 0 on first tempo entry: header(8) + ver(1) + si(1) + cnt(2) + tk(4) = +16..19)
        std::vector<uint8_t> badZeroMpqn = good.data;
        if (foundTag && stmpOff + 19 < badZeroMpqn.size()) {
            badZeroMpqn[stmpOff + 16] = 0;
            badZeroMpqn[stmpOff + 17] = 0;
            badZeroMpqn[stmpOff + 18] = 0;
            badZeroMpqn[stmpOff + 19] = 0;
        }

        CHECK("T8d (STMP hardening): Malformed STMP blocks (truncated, bad ver, huge count, zero mpqn) rejected cleanly",
              good.success && foundTag && de.deserialize(good.data).success &&
              !de.deserialize(badTrunc).success &&
              !de.deserialize(badVer).success &&
              !de.deserialize(badCount).success &&
              !de.deserialize(badZeroMpqn).success);
    }

    // ── T8g (R4 P2): Single inherited non-base tempo (120 -> 90 BPM right before Ending A) ──
    {
        const uint16_t ppqn = 480;
        const uint32_t bar = 4 * ppqn; // 1920 source ticks (1536 ticks at 384 PPQN)
        std::vector<RawMidiEv> evs;
        addTimeSig(evs, 0, 4, 4);
        addTempo(evs, 0, 120.0); // 500000 us/q style base
        addMeta(evs, 0, 0x06, "SFF1");
        addMeta(evs, 0, 0x06, "SInt");
        addVoice(evs, 0, 9, 127, 0, 0);
        addVoice(evs, 0, 11, 0, 0, 0);

        // Main A: bar 0..1 at 120 BPM, with tempo switching to 90 BPM (666667 us/q) right BEFORE Ending A.
        addMeta(evs, 0, 0x06, "Main A");
        addNote(evs, 0, 240, 9, 36, 100);
        addNote(evs, 0, 480, 11, 60, 90);
        addTempo(evs, bar - 1, 90.0); // switches right before Ending A -> Ending A inherits single 90 BPM!

        // Ending A: bar 1..2 (NO second tempo change inside Ending A; single inherited 90 BPM)
        addMeta(evs, bar, 0x06, "Ending A");
        addNote(evs, bar, bar + 480, 11, 64, 90);        // rel [0, 480] -> 384ppqn [0, 384] -> warped [0, 512]
        addCc(evs, bar + 960, 11, 64, 127);              // rel 960 -> 384ppqn 768 -> warped 1024 (~1.333x)
        addCc(evs, bar + 960, 11, 11, 96);               // rel 960 -> 384ppqn 768 -> warped 1024 (~1.333x)
        addNote(evs, bar + 960, bar + 1440, 11, 67, 88); // rel [960, 1440] -> 384ppqn [768, 1152] -> warped [1024, 1536]
        addCc(evs, bar + 1440, 11, 64, 0);               // rel 1440 -> 384ppqn 1152 -> warped 1536 (~1.333x)

        const fs::path pSty = work / "SYNTH_R4_P2_INHERITED_ENDING_TEMPO.sty";
        writeBytes(pSty, buildSty(ppqn, evs, bar * 2, {}));

        importers::sff1::Sff1Reader reader;
        importers::sff1::Sff1ToUasfMapper mapper;
        const auto parsed = reader.parseFile(pSty.string());
        const auto canon = mapper.map(parsed);
        const auto sffTempos = sectionTemposFromSff1(parsed);

        bool mapperKeptEndingTempo = false;
        for (const auto& s : canon.style.sections) {
            if (s.type == uasf::SectionType::Ending1 && s.tempos.size() == 1 &&
                s.tempos[0].first == 0u && s.tempos[0].second == 666667u) {
                mapperKeptEndingTempo = true;
            }
        }
        const auto sit = sffTempos.find(uasf::SectionType::Ending1);
        const bool routeKeptEndingTempo =
            (sit != sffTempos.end() && sit->second.size() == 1 &&
             sit->second[0].first == 0u && sit->second[0].second == 666667u);

        auto verifyWarpedEnding = [](const exporters::korg::Style& st,
                                     const validator::Result& vr) -> bool {
            if (!validate(st).empty()) return false;
            const auto* k10 = vr.find("KSV-010");
            if (!k10 || k10->status != "PASS") return false;
            const Element* e1 = nullptr;
            for (const auto& el : st.elements) {
                if (el.marker == "e1cv1") { e1 = &el; break; }
            }
            if (!e1 || e1->length != 3072u || (e1->length % 1536u) != 0u) return false;
            uint32_t note67Tick = 0, cc64OnTick = 0, cc11Tick = 0, cc64OffTick = 0;
            bool sawNote67 = false, sawCc64On = false, sawCc11 = false, sawCc64Off = false;
            for (const auto& e : e1->events) {
                const uint8_t hi = e.status & 0xF0u, ch = e.status & 0x0Fu;
                if (ch != 11) continue;
                if (hi == 0x90u && e.d1 == 67 && e.d2 > 0) { sawNote67 = true; note67Tick = e.tick; }
                if (hi == 0xB0u && e.d1 == 64 && e.d2 >= 64) { sawCc64On = true; cc64OnTick = e.tick; }
                if (hi == 0xB0u && e.d1 == 11 && e.d2 == 96) { sawCc11 = true; cc11Tick = e.tick; }
                if (hi == 0xB0u && e.d1 == 64 && e.d2 == 0 && e.tick > 0) { sawCc64Off = true; cc64OffTick = e.tick; }
            }
            // Exact 120/90 = 1.3333x warp: 768 -> 1024, 1152 -> 1536
            return sawNote67 && sawCc64On && sawCc11 && sawCc64Off &&
                   note67Tick == 1024u && cc64OnTick == 1024u && cc11Tick == 1024u && cc64OffTick == 1536u;
        };

        // Path 1: Direct export (sectionTemposFromSff1 + mapToKorg)
        MapOptions directOpt = MapOptions::referenceTranslatorV1();
        directOpt.section_tempos = sffTempos;
        const auto directMapped = mapToKorg(canon.style, directOpt);
        const auto directW = write(directMapped.style);
        const auto directBack = parse(directW.bytes);
        const auto directV = validator::validateBytes(directW.bytes);
        const bool directOk = directMapped.ok && directBack.ok &&
                              directMapped.report.rubato_baked_markers.count("e1cv1") == 1 &&
                              verifyWarpedEnding(directBack.style, directV) &&
                              evalDim11(canon.style, directBack.style, directMapped.report, directV) == "PASS";

        // Path 2: .uasf STMP save -> reopen -> exportPa5xSmf() AND mapToKorg() (using only reopened STMP)
        uasf::UasfSerializer ser;
        uasf::UasfDeserializer de;
        const auto serRes = ser.serialize(canon.style);
        const auto deRes = de.deserialize(serRes.data);
        bool uasfKeptEndingTempo = false;
        if (deRes.success) {
            for (const auto& s : deRes.style.sections) {
                if (s.type == uasf::SectionType::Ending1 && s.tempos.size() == 1 &&
                    s.tempos[0].first == 0u && s.tempos[0].second == 666667u) {
                    uasfKeptEndingTempo = true;
                }
            }
        }
        const auto expB = style_edit::exportPa5xSmf(deRes.style);
        const auto backB = parse(expB.bytes);
        const auto vB = validator::validateBytes(expB.bytes);
        const auto uasfMapped = mapToKorg(deRes.style, MapOptions::referenceTranslatorV1());
        const auto uasfW = write(uasfMapped.style);
        const auto uasfBack = parse(uasfW.bytes);
        const auto uasfV = validator::validateBytes(uasfW.bytes);
        const bool uasfExportOk = serRes.success && deRes.success && uasfKeptEndingTempo &&
                                  expB.ok && backB.ok && verifyWarpedEnding(backB.style, vB) &&
                                  uasfMapped.ok && uasfBack.ok &&
                                  uasfMapped.report.rubato_baked_markers.count("e1cv1") == 1 &&
                                  verifyWarpedEnding(uasfBack.style, uasfV) &&
                                  evalDim11(deRes.style, uasfBack.style, uasfMapped.report, uasfV) == "PASS";

        // Negative gate check: unbaked single-tempo Ending differing from base MUST FAIL Dim #11
        MapOptions unbakedOpt = MapOptions::referenceTranslatorV1();
        unbakedOpt.auto_bake_intro_ending_rubato = false;
        unbakedOpt.enable_bake_rubato = false;
        const auto unbakedMapped = mapToKorg(canon.style, unbakedOpt);
        const auto unbakedW = write(unbakedMapped.style);
        const auto unbakedBack = parse(unbakedW.bytes);
        const auto unbakedV = validator::validateBytes(unbakedW.bytes);
        const bool gateCatchesUnbaked =
            unbakedMapped.ok && unbakedBack.ok &&
            evalDim11(canon.style, unbakedBack.style, unbakedMapped.report, unbakedV) == "FAIL";

        CHECK("T8g (R4 P2): Single inherited 90 BPM Ending in 120 BPM style warps notes+CCs 1.333x on BOTH direct & .uasf STMP paths",
              parsed.success && canon.success && mapperKeptEndingTempo && routeKeptEndingTempo &&
              directOk && uasfExportOk && gateCatchesUnbaked);
    }

    // ── T8h (R5 P2-1): Superseded same-tick tempo (90 then 120 BPM at same tick in 120 BPM Ending) ──
    {
        const uint16_t ppqn = 480;
        const uint32_t bar = 4 * ppqn;
        std::vector<RawMidiEv> evs;
        addTimeSig(evs, 0, 4, 4);
        addTempo(evs, 0, 120.0);
        addMeta(evs, 0, 0x06, "SFF1");
        addMeta(evs, 0, 0x06, "SInt");
        addVoice(evs, 0, 9, 127, 0, 0);
        addVoice(evs, 0, 11, 0, 0, 0);

        addMeta(evs, 0, 0x06, "Main A");
        addNote(evs, 0, 240, 9, 36, 100);
        addNote(evs, 0, 480, 11, 60, 90);

        // Ending A: 90 BPM immediately superseded by 120 BPM at the exact same tick (bar + 480).
        addMeta(evs, bar, 0x06, "Ending A");
        addNote(evs, bar, bar + 480, 11, 64, 90);
        addTempo(evs, bar + 480, 90.0);
        addTempo(evs, bar + 480, 120.0);
        addNote(evs, bar + 960, bar + 1440, 11, 67, 88); // 384ppqn tick 768 (must stay unwarped!)

        const fs::path pSty = work / "SYNTH_R5_P2_1_SAME_TICK_TEMPO.sty";
        writeBytes(pSty, buildSty(ppqn, evs, bar * 2, {}));

        importers::sff1::Sff1Reader reader;
        importers::sff1::Sff1ToUasfMapper mapper;
        const auto parsed = reader.parseFile(pSty.string());
        const auto canon = mapper.map(parsed);
        MapOptions opt = MapOptions::referenceTranslatorV1();
        opt.section_tempos = sectionTemposFromSff1(parsed);
        const auto mapped = mapToKorg(canon.style, opt);
        const auto w = write(mapped.style);
        const auto back = parse(w.bytes);
        const auto vr = validator::validateBytes(w.bytes);
        const std::string smfVerdict = evalDim11(canon.style, back.style, mapped.report, vr);

        bool note67Unwarped = false;
        uint32_t e1Len = 0;
        for (const auto& el : back.style.elements) {
            if (el.marker != "e1cv1") continue;
            e1Len = el.length;
            for (const auto& e : el.events) {
                if ((e.status & 0xF0u) == 0x90u && (e.status & 0x0Fu) == 11 && e.d1 == 67 && e.d2 > 0) {
                    note67Unwarped = (e.tick == 768u);
                }
            }
        }

        // Also test direct UASF tick-0 superseded tempo {{0, 666667}, {0, 500000}}
        uasf::StyleDefinition uasfTick0 = canon.style;
        for (auto& s : uasfTick0.sections) {
            if (s.type == uasf::SectionType::Ending1) {
                s.tempos = {{0u, 666667u}, {0u, 500000u}};
            }
        }
        const auto mTick0 = mapToKorg(uasfTick0, MapOptions::referenceTranslatorV1());
        const auto wTick0 = write(mTick0.style);
        const auto bTick0 = parse(wTick0.bytes);
        const auto vTick0 = validator::validateBytes(wTick0.bytes);
        const std::string tick0Verdict = evalDim11(uasfTick0, bTick0.style, mTick0.report, vTick0);

        CHECK("T8h (R5 P2-1): Superseded same-tick tempo (90->120 BPM) stays unwarped & PASSES Dim #11 with no false FAIL",
              parsed.success && canon.success && mapped.ok && back.ok &&
              mapped.report.rubato_baked_markers.count("e1cv1") == 0 &&
              e1Len == 1536u && note67Unwarped && validate(back.style).empty() &&
              smfVerdict == "PASS" &&
              mTick0.ok && bTick0.ok && mTick0.report.rubato_baked_markers.count("e1cv1") == 0 &&
              tick0Verdict == "PASS");
    }

    // ── T8i (R5 P2-2): Single fractional tempo event (120.4 BPM vs rounded 120 BPM UASF base) ──
    {
        const uint16_t ppqn = 480;
        const uint32_t bar = 4 * ppqn; // 1920 source ticks (1536 ticks at 384 PPQN)
        const uint32_t mpqn1204 = static_cast<uint32_t>(std::llround(60'000'000.0 / 120.4)); // 498339
        std::vector<RawMidiEv> evs;
        addTimeSig(evs, 0, 4, 4);
        addTempo(evs, 0, 120.4); // ONLY ONE Set Tempo event in the entire style!
        addMeta(evs, 0, 0x06, "SFF1");
        addMeta(evs, 0, 0x06, "SInt");
        addVoice(evs, 0, 9, 127, 0, 0);
        addVoice(evs, 0, 11, 0, 0, 0);

        addMeta(evs, 0, 0x06, "Main A");
        addNote(evs, 0, 240, 9, 36, 100);
        addNote(evs, 0, 480, 11, 60, 90);

        // Ending A: 2 bars (source rel 0..3840 -> 384ppqn 0..3072)
        // Event at source rel 2400 -> 384ppqn 1920 -> warped round(1920 * 498339 / 500000) = 1914
        addMeta(evs, bar, 0x06, "Ending A");
        addNote(evs, bar, bar + 480, 11, 64, 90);
        addCc(evs, bar + 2400, 11, 64, 127);
        addNote(evs, bar + 2400, bar + 2880, 11, 67, 88);
        addCc(evs, bar + 2880, 11, 64, 0);

        const fs::path pSty = work / "SYNTH_R5_P2_2_SINGLE_120_4_BPM.sty";
        writeBytes(pSty, buildSty(ppqn, evs, bar * 3, {}));

        importers::sff1::Sff1Reader reader;
        importers::sff1::Sff1ToUasfMapper mapper;
        const auto parsed = reader.parseFile(pSty.string());
        const auto canon = mapper.map(parsed);
        const auto sffTempos = sectionTemposFromSff1(parsed);

        bool mapperKept1204 = false;
        for (const auto& s : canon.style.sections) {
            if (s.type == uasf::SectionType::Ending1 && s.tempos.size() == 1 &&
                s.tempos[0].first == 0u && s.tempos[0].second == mpqn1204) {
                mapperKept1204 = true;
            }
        }
        const auto sit = sffTempos.find(uasf::SectionType::Ending1);
        const bool routeKept1204 =
            (sit != sffTempos.end() && sit->second.size() == 1 &&
             sit->second[0].first == 0u && sit->second[0].second == mpqn1204);

        auto verifyWarped1204 = [](const exporters::korg::Style& st, const validator::Result& vr) -> bool {
            if (!validate(st).empty()) return false;
            const auto* k10 = vr.find("KSV-010");
            if (!k10 || k10->status != "PASS") return false;
            const Element* e1 = nullptr;
            for (const auto& el : st.elements) {
                if (el.marker == "e1cv1") { e1 = &el; break; }
            }
            if (!e1 || e1->length != 3072u || (e1->length % 1536u) != 0u) return false;
            uint32_t note67Tick = 0, cc64OnTick = 0;
            bool sawNote67 = false, sawCc64On = false;
            for (const auto& e : e1->events) {
                const uint8_t hi = e.status & 0xF0u, ch = e.status & 0x0Fu;
                if (ch != 11) continue;
                if (hi == 0x90u && e.d1 == 67 && e.d2 > 0) { sawNote67 = true; note67Tick = e.tick; }
                if (hi == 0xB0u && e.d1 == 64 && e.d2 >= 64) { sawCc64On = true; cc64OnTick = e.tick; }
            }
            // round(1920 * 498339 / 500000) = 1914 (vs unwarped 1920)
            return sawNote67 && sawCc64On && note67Tick == 1914u && cc64OnTick == 1914u;
        };

        // Path 1: Direct export
        MapOptions directOpt = MapOptions::referenceTranslatorV1();
        directOpt.section_tempos = sffTempos;
        const auto directMapped = mapToKorg(canon.style, directOpt);
        const auto directW = write(directMapped.style);
        const auto directBack = parse(directW.bytes);
        const auto directV = validator::validateBytes(directW.bytes);
        const bool directOk = directMapped.ok && directBack.ok &&
                              directMapped.report.rubato_baked_markers.count("e1cv1") == 1 &&
                              verifyWarped1204(directBack.style, directV) &&
                              evalDim11(canon.style, directBack.style, directMapped.report, directV) == "PASS";

        // Path 2: .uasf STMP save -> reopen -> exportPa5xSmf() + mapToKorg()
        uasf::UasfSerializer ser;
        uasf::UasfDeserializer de;
        const auto serRes = ser.serialize(canon.style);
        const auto deRes = de.deserialize(serRes.data);
        bool uasfKept1204 = false;
        if (deRes.success) {
            for (const auto& s : deRes.style.sections) {
                if (s.type == uasf::SectionType::Ending1 && s.tempos.size() == 1 &&
                    s.tempos[0].first == 0u && s.tempos[0].second == mpqn1204) {
                    uasfKept1204 = true;
                }
            }
        }
        const auto expB = style_edit::exportPa5xSmf(deRes.style);
        const auto backB = parse(expB.bytes);
        const auto vB = validator::validateBytes(expB.bytes);
        const auto uasfMapped = mapToKorg(deRes.style, MapOptions::referenceTranslatorV1());
        const auto uasfW = write(uasfMapped.style);
        const auto uasfBack = parse(uasfW.bytes);
        const auto uasfV = validator::validateBytes(uasfW.bytes);
        const bool uasfExportOk = serRes.success && deRes.success && uasfKept1204 &&
                                  expB.ok && backB.ok && verifyWarped1204(backB.style, vB) &&
                                  uasfMapped.ok && uasfBack.ok &&
                                  uasfMapped.report.rubato_baked_markers.count("e1cv1") == 1 &&
                                  verifyWarped1204(uasfBack.style, uasfV) &&
                                  evalDim11(deRes.style, uasfBack.style, uasfMapped.report, uasfV) == "PASS";

        CHECK("T8i (R5 P2-2): Single 120.4 BPM tempo event retained & 1-segment-corrected on BOTH direct & .uasf STMP paths",
              parsed.success && parsed.tempos.size() == 1 && canon.success && canon.style.tempo_bpm == 120u &&
              mapperKept1204 && routeKept1204 && directOk && uasfExportOk);
    }

    // ── T8j (R6 P2): Ending at tick 0 with first Set Tempo (90 BPM) strictly inside at tick 480 ──
    {
        const uint16_t ppqn = 480;
        const uint32_t bar = 4 * ppqn; // 1920 source ticks (1536 ticks at 384 PPQN)
        std::vector<RawMidiEv> evs;
        addTimeSig(evs, 0, 4, 4);
        // Intentionally NO Set Tempo at tick 0: SMF standard default is 120 BPM (500000 us/q)
        // until the first Set Tempo (90 BPM = 666667 us/q) arrives at tick 480 inside Ending A.
        addMeta(evs, 0, 0x06, "SFF1");
        addMeta(evs, 0, 0x06, "SInt");
        addVoice(evs, 0, 9, 127, 0, 0);
        addVoice(evs, 0, 11, 0, 0, 0);

        addMeta(evs, 0, 0x06, "Ending A");
        addNote(evs, 0, 480, 11, 64, 90);         // beat 1 @ 120 BPM -> 384ppqn [0, 384] -> warped [0, 288] (0.500s at 90 BPM base)
        addTempo(evs, 480, 90.0);                 // first Set Tempo in file, strictly inside Ending A
        addCc(evs, 480, 11, 64, 127);             // 384ppqn 384 -> warped 288
        addNote(evs, 480, 960, 11, 67, 88);       // beat 2 @ 90 BPM -> 384ppqn [384, 768] -> warped [288, 672] (0.667s at 90 BPM base)
        addCc(evs, 960, 11, 64, 0);               // 384ppqn 768 -> warped 672

        addMeta(evs, bar, 0x06, "Main A");
        addNote(evs, bar, bar + 240, 9, 36, 100);
        addNote(evs, bar, bar + 480, 11, 60, 90);

        const fs::path pSty = work / "SYNTH_R6_P2_FUTURE_FIRST_TEMPO.sty";
        writeBytes(pSty, buildSty(ppqn, evs, bar * 2, {}));

        importers::sff1::Sff1Reader reader;
        importers::sff1::Sff1ToUasfMapper mapper;
        const auto parsed = reader.parseFile(pSty.string());
        const auto canon = mapper.map(parsed);
        const auto sffTempos = sectionTemposFromSff1(parsed);

        bool mapperHasDefaultThen90 = false;
        for (const auto& s : canon.style.sections) {
            if (s.type == uasf::SectionType::Ending1 && s.tempos.size() == 2 &&
                s.tempos[0].first == 0u && s.tempos[0].second == 500000u &&
                s.tempos[1].first == 480u && s.tempos[1].second == 666667u) {
                mapperHasDefaultThen90 = true;
            }
        }
        const auto sit = sffTempos.find(uasf::SectionType::Ending1);
        const bool routeHasDefaultThen90 =
            (sit != sffTempos.end() && sit->second.size() == 2 &&
             sit->second[0].first == 0u && sit->second[0].second == 500000u &&
             sit->second[1].first == 480u && sit->second[1].second == 666667u);

        auto verifyBeat1DefaultBeat2Slow = [](const exporters::korg::Style& st,
                                              const validator::Result& vr) -> bool {
            if (!validate(st).empty()) return false;
            const auto* k10 = vr.find("KSV-010");
            if (!k10 || k10->status != "PASS") return false;
            const Element* e1 = nullptr;
            for (const auto& el : st.elements) {
                if (el.marker == "e1cv1") { e1 = &el; break; }
            }
            if (!e1 || e1->length != 1536u || (e1->length % 1536u) != 0u) return false;
            uint32_t n64On = 9999, n64Off = 9999, n67On = 9999, n67Off = 9999, cc64On = 9999, cc64Off = 9999;
            for (const auto& e : e1->events) {
                const uint8_t hi = e.status & 0xF0u, ch = e.status & 0x0Fu;
                if (ch != 11) continue;
                if (hi == 0x90u && e.d1 == 64 && e.d2 > 0) n64On = e.tick;
                if (hi == 0x80u && e.d1 == 64) n64Off = e.tick;
                if (hi == 0x90u && e.d1 == 67 && e.d2 > 0) n67On = e.tick;
                if (hi == 0x80u && e.d1 == 67) n67Off = e.tick;
                if (hi == 0xB0u && e.d1 == 64 && e.d2 >= 64) cc64On = e.tick;
                if (hi == 0xB0u && e.d1 == 64 && e.d2 == 0 && e.tick > 0) cc64Off = e.tick;
            }
            // Beat 1 [0, 288] = 120 BPM (0.500s at 90 BPM base); Beat 2 [288, 672] = 90 BPM (0.667s)
            return n64On == 0u && n64Off == 288u && n67On == 288u && n67Off == 672u &&
                   cc64On == 288u && cc64Off == 672u;
        };

        // Path 1: Direct export
        MapOptions directOpt = MapOptions::referenceTranslatorV1();
        directOpt.section_tempos = sffTempos;
        const auto directMapped = mapToKorg(canon.style, directOpt);
        const auto directW = write(directMapped.style);
        const auto directBack = parse(directW.bytes);
        const auto directV = validator::validateBytes(directW.bytes);
        const bool directOk = directMapped.ok && directBack.ok &&
                              directMapped.report.rubato_baked_markers.count("e1cv1") == 1 &&
                              verifyBeat1DefaultBeat2Slow(directBack.style, directV) &&
                              evalDim11(canon.style, directBack.style, directMapped.report, directV) == "PASS";

        // Path 2: .uasf STMP save -> reopen -> exportPa5xSmf() + mapToKorg()
        uasf::UasfSerializer ser;
        uasf::UasfDeserializer de;
        const auto serRes = ser.serialize(canon.style);
        const auto deRes = de.deserialize(serRes.data);
        bool uasfHasDefaultThen90 = false;
        if (deRes.success) {
            for (const auto& s : deRes.style.sections) {
                if (s.type == uasf::SectionType::Ending1 && s.tempos.size() == 2 &&
                    s.tempos[0].first == 0u && s.tempos[0].second == 500000u &&
                    s.tempos[1].first == 480u && s.tempos[1].second == 666667u) {
                    uasfHasDefaultThen90 = true;
                }
            }
        }
        const auto expB = style_edit::exportPa5xSmf(deRes.style);
        const auto backB = parse(expB.bytes);
        const auto vB = validator::validateBytes(expB.bytes);
        const auto uasfMapped = mapToKorg(deRes.style, MapOptions::referenceTranslatorV1());
        const auto uasfW = write(uasfMapped.style);
        const auto uasfBack = parse(uasfW.bytes);
        const auto uasfV = validator::validateBytes(uasfW.bytes);
        const bool uasfExportOk = serRes.success && deRes.success && uasfHasDefaultThen90 &&
                                  expB.ok && backB.ok && verifyBeat1DefaultBeat2Slow(backB.style, vB) &&
                                  uasfMapped.ok && uasfBack.ok &&
                                  uasfMapped.report.rubato_baked_markers.count("e1cv1") == 1 &&
                                  verifyBeat1DefaultBeat2Slow(uasfBack.style, uasfV) &&
                                  evalDim11(deRes.style, uasfBack.style, uasfMapped.report, uasfV) == "PASS";

        // Negative gate check: unbaked Ending MUST FAIL Dim #11 (never silently flatten beat 1)
        MapOptions unbakedOpt = MapOptions::referenceTranslatorV1();
        unbakedOpt.auto_bake_intro_ending_rubato = false;
        unbakedOpt.enable_bake_rubato = false;
        const auto unbakedMapped = mapToKorg(canon.style, unbakedOpt);
        const auto unbakedW = write(unbakedMapped.style);
        const auto unbakedBack = parse(unbakedW.bytes);
        const auto unbakedV = validator::validateBytes(unbakedW.bytes);
        const bool gateCatchesUnbaked =
            unbakedMapped.ok && unbakedBack.ok &&
            evalDim11(canon.style, unbakedBack.style, unbakedMapped.report, unbakedV) == "FAIL";

        CHECK("T8j (R6 P2): Ending at tick 0 with first tempo (90 BPM) at tick 480 uses 120 BPM for [0,480) & 90 BPM for 480+ on BOTH direct & .uasf paths",
              parsed.success && parsed.tempos.size() == 1 && canon.success &&
              mapperHasDefaultThen90 && routeHasDefaultThen90 &&
              directOk && uasfExportOk && gateCatchesUnbaked);
    }

    std::error_code ec;
    fs::remove_all(work, ec);
}

} // namespace

int main() {
    std::printf("Test: CCR-02 + CCR-03 + CCR-04 + CCR-05 REFERENCE_TRANSLATOR_V1 Acceptance Suite\n");
    int suiteResults[8] = {};

    auto runSuite = [&](int idx, void (*fn)()) {
        g_suite_failures = 0;
        fn();
        suiteResults[idx] = g_suite_failures;
    };

    runSuite(0, test_zero_ksv010_rejects_on_real_ppqn_rescale_and_flams);
    runSuite(1, test_no_spurious_chord_progression_or_minor_in_cv1);
    runSuite(2, test_intro_ending_pitch_and_ritardando_preservation);
    runSuite(3, test_track_volume_balance_xg_sysex_and_megavoice_velocity);
    runSuite(4, test_sound_mapping_zero_silent_piano_fallbacks);
    runSuite(5, test_livehost_import_korg_smf_preserves_voices_break_and_chords);
    runSuite(6, test_ccr05_round1_audit_regressions);
    runSuite(7, test_ccr05_round2_audit_regressions);

    int suitesFailed = 0;
    for (int i = 0; i < 8; ++i) {
        if (suiteResults[i] > 0) ++suitesFailed;
    }
    std::printf("\nSummary: %d/%d assertions passed (%d failed), %d/8 suites failing\n",
                g_passes, g_passes + g_failures, g_failures, suitesFailed);
    return g_failures ? 1 : 0;
}
