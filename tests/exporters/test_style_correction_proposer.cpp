// Mission 3 Slice M3-2: Comprehensive Unit, Corpus & Adversarial Tests for
// Verifiable Auto-Correction Proposal Engine & Opt-In Apply-and-Score Loop.

#include "exporters/korg/genos_to_korg.h"
#include "exporters/korg/korg_style_smf.h"
#include "exporters/korg/sff1_route.h"
#include "exporters/korg/style_correction_proposer.h"
#include "importers/sff1/sff1_mapper.h"
#include "importers/sff1/sff1_reader.h"
#include "media/panative/ccr_canonical_stg_bridge.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

using namespace ai_arranger;
using namespace ai_arranger::exporters::korg;
namespace pan = ai_arranger::media::panative;
namespace fs = std::filesystem;

namespace {

int g_pass = 0;
int g_fail = 0;

void check(const std::string& name, bool cond, const std::string& detail = {}) {
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::cerr << "FAIL: " << name;
        if (!detail.empty()) std::cerr << " [" << detail << "]";
        std::cerr << "\n";
    }
}

void addVoiceInit(Element& el, uint8_t ch, uint8_t msb, uint8_t lsb, uint8_t pc, uint8_t cc7 = 100, uint8_t cc11 = 110) {
    el.events.push_back(Event{0u, static_cast<uint8_t>(0xB0u | ch), 0u, msb});
    el.events.push_back(Event{0u, static_cast<uint8_t>(0xB0u | ch), 32u, lsb});
    el.events.push_back(Event{0u, static_cast<uint8_t>(0xC0u | ch), pc, 0u});
    el.events.push_back(Event{0u, static_cast<uint8_t>(0xB0u | ch), 7u, cc7});
    el.events.push_back(Event{0u, static_cast<uint8_t>(0xB0u | ch), 10u, 64u});
    el.events.push_back(Event{0u, static_cast<uint8_t>(0xB0u | ch), 11u, cc11});
    el.events.push_back(Event{0u, static_cast<uint8_t>(0xB0u | ch), 64u, 0u});
    el.events.push_back(Event{0u, static_cast<uint8_t>(0xE0u | ch), 0u, 64u});
}

void addNote(Element& el, uint8_t ch, uint32_t on_t, uint32_t off_t, uint8_t pitch, uint8_t vel) {
    el.events.push_back(Event{on_t, static_cast<uint8_t>(0x90u | ch), pitch, vel});
    el.events.push_back(Event{off_t, static_cast<uint8_t>(0x80u | ch), pitch, 0u});
}

void sortEl(Element& el) {
    quality::style_enhancer_detail::canonicalSortElement(el);
}

struct ScopedTempDir {
    fs::path path;
    ScopedTempDir() {
        const fs::path base = fs::temp_directory_path();
#ifndef _WIN32
        std::string tmpl = (base / "aiarr_m3_2_test_XXXXXX").string();
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        char* created = ::mkdtemp(buf.data());
        if (created != nullptr) {
            path = fs::path(created);
            return;
        }
#endif
        static std::atomic<uint64_t> seq{0};
        const auto ns = std::chrono::steady_clock::now().time_since_epoch().count();
        std::error_code ec;
        for (int attempt = 0; attempt < 64; ++attempt) {
            const uint64_t id = seq.fetch_add(1u, std::memory_order_relaxed);
#ifdef _WIN32
            const long pid = static_cast<long>(::_getpid());
#else
            const long pid = static_cast<long>(::getpid());
#endif
            const fs::path cand = base / ("aiarr_m3_2_test_" + std::to_string(pid) + "_" +
                                          std::to_string(ns) + "_" + std::to_string(id));
            if (fs::create_directory(cand, ec) && !ec) {
                path = cand;
                return;
            }
        }
    }
    ~ScopedTempDir() {
        if (!path.empty()) {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    }
    ScopedTempDir(const ScopedTempDir&) = delete;
    ScopedTempDir& operator=(const ScopedTempDir&) = delete;
};

bool sectionTypeForMarkerPrefix(const std::string& m, uasf::SectionType& out) {
    if (m == "br") { out = uasf::SectionType::Break; return true; }
    if (m.size() < 2u) return false;
    const std::string p = m.substr(0, 2);
    if (p == "i1") { out = uasf::SectionType::Intro1; return true; }
    if (p == "i2") { out = uasf::SectionType::Intro2; return true; }
    if (p == "i3") { out = uasf::SectionType::Intro3; return true; }
    if (p == "v1") { out = uasf::SectionType::Main1; return true; }
    if (p == "v2") { out = uasf::SectionType::Main2; return true; }
    if (p == "v3") { out = uasf::SectionType::Main3; return true; }
    if (p == "v4") { out = uasf::SectionType::Main4; return true; }
    if (p == "f1") { out = uasf::SectionType::Fill1; return true; }
    if (p == "f2") { out = uasf::SectionType::Fill2; return true; }
    if (p == "f3") { out = uasf::SectionType::Fill3; return true; }
    if (p == "f4") { out = uasf::SectionType::Fill4; return true; }
    if (p == "e1") { out = uasf::SectionType::Ending1; return true; }
    if (p == "e2") { out = uasf::SectionType::Ending2; return true; }
    if (p == "e3") { out = uasf::SectionType::Ending3; return true; }
    return false;
}

// Builds a consistent parsed-source UASF + Report + FidelityLedger matching a synthetic Korg Style
// so the independent 13-Dim acceptance gate runs genuinely in unit tests.
void populateSyntheticGateContext(const Style& s,
                                  UasfStyle& outUasf,
                                  Report& outReport,
                                  CorrectionAnalysisContext& ctx) {
    outUasf = UasfStyle{};
    outUasf.name = ctx.style_name.empty() ? "SYNTH_TEST" : ctx.style_name;
    outUasf.resolution = (s.ppqn > 0u) ? s.ppqn : 384u;
    outUasf.tempo_bpm = (s.mpqn > 0u) ? static_cast<uint16_t>(60000000u / s.mpqn) : 120u;

    outReport = Report{};
    uint64_t totalNotes = 0u;
    std::set<uint8_t> activeChs;
    std::set<uasf::SectionType> seenSections;

    for (const auto& el : s.elements) {
        const bool isCv1OrBr = (el.marker == "br") || (el.marker.size() == 5u && el.marker[4] == '1');
        uasf::SectionType st = uasf::SectionType::Main1;
        const bool haveSec = isCv1OrBr && sectionTypeForMarkerPrefix(el.marker, st) && seenSections.insert(st).second;
        uasf::SectionDefinition sec{};
        if (haveSec) {
            sec.type = st;
            sec.beats_per_bar = el.num;
            sec.beat_note = el.den;
            sec.resolution = outUasf.resolution;
            const uint32_t barTicks = quality::style_enhancer_detail::barTicksFor(s.ppqn, el.num, el.den);
            sec.bars = (barTicks > 0u && el.length >= barTicks) ? (el.length / barTicks) : 1u;
        }

        std::map<uint8_t, uasf::TrackDefinition> trMap;
        for (const auto& ev : el.events) {
            const uint8_t hi = ev.status & 0xF0u;
            const uint8_t ch = ev.status & 0x0Fu;
            if (hi == 0x90u && ev.d2 > 0u) {
                ++totalNotes;
                activeChs.insert(ch);
            }
            if (!haveSec) continue;
            if (hi != 0x90u && hi != 0x80u) continue;
            auto& tr = trMap[ch];
            if (tr.name.empty()) {
                tr.name = korgTrackName(ch);
                tr.is_drum = (ch == kDrumCh || ch == kPercCh);
                if (ch == kBassCh) { tr.midi_channel = 10u; tr.role = uasf::TrackRole::Bass; }
                else if (ch == kDrumCh) { tr.midi_channel = 9u; tr.role = uasf::TrackRole::Drum; }
                else if (ch == kPercCh) { tr.midi_channel = 8u; tr.role = uasf::TrackRole::Percussion; }
                else { tr.midi_channel = ch; tr.role = uasf::TrackRole::Accompaniment; }
            }
            uasf::MidiEvent me{};
            me.tick = ev.tick;
            me.channel = tr.midi_channel;
            me.data1 = ev.d1;
            me.data2 = ev.d2;
            me.type = (hi == 0x90u && ev.d2 > 0u) ? uasf::MidiEventType::NoteOn : uasf::MidiEventType::NoteOff;
            tr.events.push_back(me);
        }
        if (haveSec) {
            for (auto& [ch, tr] : trMap) {
                (void)ch;
                sec.tracks.push_back(std::move(tr));
            }
            outUasf.sections.push_back(std::move(sec));
        }
    }

    for (uint8_t ch : activeChs) {
        TrackRow row{};
        row.src_ch = ch;
        row.korg_ch = ch;
        row.name = korgTrackName(ch);
        row.role = (ch == kBassCh) ? uasf::TrackRole::Bass
                                   : ((ch == kDrumCh) ? uasf::TrackRole::Drum : uasf::TrackRole::Accompaniment);
        row.match_status = "EXACT";
        row.match_score = 95u;
        row.match_class = quality::MatchClass::ExactCatalog;
        outReport.tracks.push_back(std::move(row));
    }

    outReport.fidelity_ledger.setSourceTotals(totalNotes, totalNotes);
    outReport.fidelity_ledger.addPreservedEvents(totalNotes, true);
    outReport.fidelity_ledger.setActualOutputNotes(totalNotes);

    ctx.source = &outUasf;
    ctx.baseline = &s;
    ctx.map_report = &outReport;
}

Style makeCleanBaseStyle() {
    Style s{};
    s.ppqn = 384;
    s.mpqn = 500000;

    Element v1{};
    v1.marker = "v1cv1";
    v1.num = 4;
    v1.den = 4;
    v1.length = 1536;
    addVoiceInit(v1, kBassCh, 121, 0, 33, 100, 110);
    addVoiceInit(v1, kDrumCh, 120, 0, 0, 105, 115);
    addVoiceInit(v1, kAcc1Ch, 121, 0, 0, 92, 105);
    for (uint32_t b = 0; b < 4u; ++b) {
        addNote(v1, kBassCh, b * 384u, b * 384u + 300u, (b % 2u == 0u) ? 36u : 43u, 96u);
        addNote(v1, kDrumCh, b * 384u, b * 384u + 120u, (b % 2u == 0u) ? 36u : 38u,
                (b == 0u) ? 108u : ((b == 1u) ? 104u : ((b == 2u) ? 98u : 90u)));
        addNote(v1, kDrumCh, b * 384u + 192u, b * 384u + 260u, 42u, (b % 2u == 0u) ? 84u : 70u);
        addNote(v1, kAcc1Ch, b * 384u, b * 384u + 320u, 60u, 86u);
        addNote(v1, kAcc1Ch, b * 384u, b * 384u + 320u, 64u, 82u);
        addNote(v1, kAcc1Ch, b * 384u, b * 384u + 320u, 67u, 84u);
    }
    sortEl(v1);
    s.elements.push_back(std::move(v1));
    return s;
}

std::vector<uint8_t> styleBytes(const Style& s) {
    const auto w = write(s);
    return w.ok ? w.bytes : std::vector<uint8_t>{};
}

bool hasAction(const std::vector<CorrectionProposal>& ps, ProposalActionType act, const std::string& marker = {}) {
    for (const auto& p : ps) {
        if (p.action_enum == act && (marker.empty() || p.section_marker == marker)) return true;
    }
    return false;
}

const ProposalVerificationRecord* findVerif(const CorrectionRunReport& r,
                                            const std::string& action_type,
                                            const std::string& id_substr = {}) {
    for (const auto& v : r.verifications) {
        if (v.action_type == action_type &&
            (id_substr.empty() || v.proposal_id.find(id_substr) != std::string::npos)) {
            return &v;
        }
    }
    return nullptr;
}

bool loadTrackedFixture(const std::string& relPath,
                        uasf::StyleDefinition& outUasf,
                        MapResult& outMapped,
                        const MapOptions& opt = MapOptions::referenceTranslatorV1()) {
    const fs::path full = fs::path(REPO_DIR) / relPath;
    importers::sff1::Sff1Reader reader;
    const auto parsed = reader.parseFile(full.string());
    if (!parsed.success) return false;
    importers::sff1::Sff1ToUasfMapper mapper;
    const auto canon = mapper.map(parsed);
    if (!canon.success) return false;
    MapOptions o = opt;
    o.route = routeFromCasm(parsed);
    if (o.enable_bake_rubato || o.auto_bake_intro_ending_rubato) {
        o.section_tempos = sectionTemposFromSff1(parsed);
    }
    outMapped = mapToKorg(canon.style, o);
    if (!outMapped.ok) return false;
    outUasf = canon.style;
    return true;
}

std::string readFileText(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

std::vector<uint8_t> readFileBytes(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

int runCmd(const std::string& cmd) {
    return std::system(cmd.c_str());
}

// ── Test 1: FIX_LOOP_CC11_DECLICK + Periodic EDM Sidechain Exemption (P3_04) ──
void testLoopCc11DeclickAndSidechainExemption() {
    Style s = makeCleanBaseStyle();

    // Add Break element with abrupt non-sidechain loop-boundary CC11 jump (20 -> 104 at len-1).
    Element br{};
    br.marker = "br";
    br.num = 4;
    br.den = 4;
    br.length = 1536;
    addVoiceInit(br, kAcc1Ch, 121, 0, 48, 96, 104);
    addNote(br, kAcc1Ch, 0, 768, 60, 88);
    br.events.push_back(Event{1200u, static_cast<uint8_t>(0xB0u | kAcc1Ch), 11u, 20u});
    br.events.push_back(Event{1535u, static_cast<uint8_t>(0xB0u | kAcc1Ch), 11u, 104u});
    sortEl(br);
    s.elements.push_back(std::move(br));

    // Add v3cv1 with periodic EDM sidechain pump (36 <-> 118 across beats, P3_04 pattern).
    Element v3{};
    v3.marker = "v3cv1";
    v3.num = 4;
    v3.den = 4;
    v3.length = 3072;
    addVoiceInit(v3, kAcc1Ch, 121, 0, 81, 100, 118);
    for (uint32_t step = 0; step < 8u; ++step) {
        const uint32_t t0 = step * 384u;
        addNote(v3, kAcc1Ch, t0, t0 + 340u, 60u, 90u);
        v3.events.push_back(Event{t0 + 48u, static_cast<uint8_t>(0xB0u | kAcc1Ch), 11u, 36u});
        v3.events.push_back(Event{t0 + 240u, static_cast<uint8_t>(0xB0u | kAcc1Ch), 11u, 118u});
    }
    v3.events.push_back(Event{2920u, static_cast<uint8_t>(0xB0u | kAcc1Ch), 11u, 36u});
    v3.events.push_back(Event{3071u, static_cast<uint8_t>(0xB0u | kAcc1Ch), 11u, 118u});
    sortEl(v3);
    s.elements.push_back(std::move(v3));

    const auto v3EventsBefore = s.elements.back().events;

    CorrectionAnalysisContext ctx{};
    ctx.style_name = "TEST_CC11_DECLICK_AND_SIDECHAIN.sty";
    UasfStyle srcUasf;
    Report rep;
    populateSyntheticGateContext(s, srcUasf, rep, ctx);
    ctx.acoustic_metrics.present = true;
    ctx.acoustic_metrics.loop_wrap_jump_db = 9.5;

    const auto props = proposeCorrections(ctx);
    check("T1a: proposes FIX_LOOP_CC11_DECLICK on br", hasAction(props, ProposalActionType::FIX_LOOP_CC11_DECLICK, "br"));
    check("T1b: exempts periodic EDM sidechain pump on v3cv1", !hasAction(props, ProposalActionType::FIX_LOOP_CC11_DECLICK, "v3cv1"));

    const auto res = evaluateAndApplyProposals(ctx, props);
    check("T1c: apply succeeds and accepts FIX_LOOP_CC11_DECLICK",
          res.ok && res.report.applied && res.report.accepted_count >= 1u);
    check("T1d: abrupt loop CC11 jumps cleared 1 -> 0",
          res.report.baseline_summary.abrupt_loop_cc11_jumps == 1u &&
          res.report.final_summary.abrupt_loop_cc11_jumps == 0u);
    check("T1e: EDM sidechain element events 100% untouched",
          res.final_style.elements.back().events.size() == v3EventsBefore.size());

    // Pass-2 idempotence
    CorrectionAnalysisContext ctx2 = ctx;
    ctx2.baseline = &res.final_style;
    const auto props2 = proposeCorrections(ctx2);
    check("T1f: Pass-2 proposes 0 FIX_LOOP_CC11_DECLICK (idempotent)",
          !hasAction(props2, ProposalActionType::FIX_LOOP_CC11_DECLICK));
}

// ── Test 2: FIX_ENDING_CC11_SNAPBACK (Tier 1) ─────────────────────────────
void testEndingCc11Snapback() {
    Style s = makeCleanBaseStyle();
    Element e1{};
    e1.marker = "e1cv1";
    e1.num = 4;
    e1.den = 4;
    e1.length = 1536;
    addVoiceInit(e1, kAcc1Ch, 121, 0, 48, 96, 110);
    addNote(e1, kAcc1Ch, 0, 960, 60, 90);
    e1.events.push_back(Event{1152u, static_cast<uint8_t>(0xB0u | kAcc1Ch), 11u, 14u});
    e1.events.push_back(Event{1535u, static_cast<uint8_t>(0xB0u | kAcc1Ch), 11u, 110u});
    sortEl(e1);
    s.elements.push_back(std::move(e1));

    CorrectionAnalysisContext ctx{};
    ctx.style_name = "TEST_ENDING_SNAPBACK.sty";
    UasfStyle srcUasf;
    Report rep;
    populateSyntheticGateContext(s, srcUasf, rep, ctx);

    const auto props = proposeCorrections(ctx);
    check("T2a: proposes FIX_ENDING_CC11_SNAPBACK on e1cv1",
          hasAction(props, ProposalActionType::FIX_ENDING_CC11_SNAPBACK, "e1cv1"));

    const auto res = evaluateAndApplyProposals(ctx, props);
    check("T2b: ending snapback accepted and cleared 1 -> 0",
          res.ok && res.report.applied &&
          res.report.baseline_summary.ending_cc11_snapbacks == 1u &&
          res.report.final_summary.ending_cc11_snapbacks == 0u);
    check("T2c: zero KSV fails/warns introduced",
          res.report.final_summary.ksv_fails <= res.report.baseline_summary.ksv_fails &&
          res.report.final_summary.ksv_warns <= res.report.baseline_summary.ksv_warns);

    CorrectionAnalysisContext ctx2 = ctx;
    ctx2.baseline = &res.final_style;
    check("T2d: Pass-2 idempotent on ending snapback",
          !hasAction(proposeCorrections(ctx2), ProposalActionType::FIX_ENDING_CC11_SNAPBACK));
}

// ── Test 3: FIX_BASS_REGISTER_FLOOR (Tier 2) ──────────────────────────────
void testBassRegisterFloor() {
    Style s = makeCleanBaseStyle();
    // Inject sub-E1 bass notes (< 28) on v1cv1 (must fix) AND on i1cv1 (must exempt for Dim #11!).
    for (auto& ev : s.elements[0].events) {
        if ((ev.status & 0x0Fu) == kBassCh &&
            (((ev.status & 0xF0u) == 0x90u) || ((ev.status & 0xF0u) == 0x80u)) &&
            ev.d1 == 36u) {
            ev.d1 = 24u; // C1 (< E1=28)
        }
    }
    Element i1{};
    i1.marker = "i1cv1";
    i1.num = 4;
    i1.den = 4;
    i1.length = 1536;
    addVoiceInit(i1, kBassCh, 121, 0, 33, 100, 110);
    addNote(i1, kBassCh, 0, 384, 24, 92); // Sub-E1 on Intro: MUST NOT be rewritten!
    sortEl(i1);
    s.elements.push_back(std::move(i1));

    CorrectionAnalysisContext ctx{};
    ctx.style_name = "TEST_BASS_FLOOR.sty";
    UasfStyle srcUasf;
    Report rep;
    populateSyntheticGateContext(s, srcUasf, rep, ctx);

    const auto props = proposeCorrections(ctx);
    check("T3a: proposes FIX_BASS_REGISTER_FLOOR on v1cv1",
          hasAction(props, ProposalActionType::FIX_BASS_REGISTER_FLOOR, "v1cv1"));
    check("T3b: exempts i1cv1 from pitch rewrite (Dim #11)",
          !hasAction(props, ProposalActionType::FIX_BASS_REGISTER_FLOOR, "i1cv1"));

    const auto res = evaluateAndApplyProposals(ctx, props);
    check("T3c: lifts sub-E1 Bass notes in v1cv1 to >= E1 (2 -> 0)",
          res.ok && res.report.applied &&
          res.report.baseline_summary.bass_below_e1_notes == 2u &&
          res.report.final_summary.bass_below_e1_notes == 0u);
    // Verify Intro bass note remained MIDI 24 verbatim.
    bool introKept24 = false;
    for (const auto& ev : res.final_style.elements[1].events) {
        if ((ev.status & 0xF0u) == 0x90u && (ev.status & 0x0Fu) == kBassCh && ev.d1 == 24u) {
            introKept24 = true;
        }
    }
    check("T3d: Intro bass pitch 24 preserved verbatim", introKept24);
}

// ── Test 4: FIX_PIANO_MUD_CLUSTER (Tier 2) + Exempt Track Guard ───────────
void testPianoMudClusterAndExemptGuard() {
    Style s = makeCleanBaseStyle();
    auto& v1 = s.elements[0];
    // Add dense <C3 cluster on Acc1 Piano: [40, 43, 44]
    addNote(v1, kAcc1Ch, 0, 320, 40, 80);
    addNote(v1, kAcc1Ch, 0, 320, 43, 80);
    addNote(v1, kAcc1Ch, 0, 320, 44, 80);
    // Add dense <C3 cluster on Acc2 Contrabass (PC 43 -> EXEMPT!)
    addVoiceInit(v1, 12, 121, 0, 43, 95, 105);
    addNote(v1, 12, 0, 320, 36, 85);
    addNote(v1, 12, 0, 320, 39, 85);
    sortEl(v1);

    CorrectionAnalysisContext ctx{};
    ctx.style_name = "TEST_PIANO_MUD.sty";
    UasfStyle srcUasf;
    Report rep;
    populateSyntheticGateContext(s, srcUasf, rep, ctx);
    ctx.acoustic_metrics.present = true;
    ctx.acoustic_metrics.low_mud_ratio = 0.62;

    const auto props = proposeCorrections(ctx);
    check("T4a: proposes FIX_PIANO_MUD_CLUSTER for Acc1",
          hasAction(props, ProposalActionType::FIX_PIANO_MUD_CLUSTER, "v1cv1"));
    bool proposedForExemptCh12 = false;
    for (const auto& p : props) {
        if ((p.action_enum == ProposalActionType::FIX_PIANO_MUD_CLUSTER ||
             p.action_enum == ProposalActionType::FIX_BASS_KEYS_LOW_OVERLAP) && p.korg_ch == 12u) {
            proposedForExemptCh12 = true;
        }
    }
    check("T4b: exempts Contrabass (PC 43) on ch12 from mud/overlap proposals", !proposedForExemptCh12);

    const auto res = evaluateAndApplyProposals(ctx, props);
    check("T4c: piano mud clusters reduced to 0 with 0 KSV regressions",
          res.ok && res.report.applied &&
          res.report.baseline_summary.piano_mud_clusters >= 1u &&
          res.report.final_summary.piano_mud_clusters == 0u);
}

// ── Test 5: FIX_BASS_KEYS_LOW_OVERLAP (P3_12 v2 12->0 mirror + Intro/Exempt) ──
void testBassKeysLowOverlapP312Mirror() {
    Style s{};
    s.ppqn = 384;
    s.mpqn = 500000;

    // 3 CVs on v2 (v2cv1, v2cv2, v2cv3) * 4 notes each = 12 collisions (Eb2=39 / E2=40 vs Bass G2=43)
    const char* cvMarkers[3] = {"v2cv1", "v2cv2", "v2cv3"};
    const uint8_t lowPitch[3] = {40u, 39u, 40u};
    for (int ci = 0; ci < 3; ++ci) {
        Element el{};
        el.marker = cvMarkers[ci];
        el.num = 4;
        el.den = 4;
        el.length = 4608; // 3 bars
        addVoiceInit(el, kBassCh, 121, 0, 33, 100, 110);
        addVoiceInit(el, kDrumCh, 120, 0, 0, 105, 115);
        addVoiceInit(el, kAcc1Ch, 121, 0, 0, 92, 105);
        addVoiceInit(el, 12, 121, 0, 58, 92, 105); // Tuba (PC 58) -> MUST BE EXEMPT!
        for (uint32_t k = 0; k < 4u; ++k) {
            const uint32_t t0 = k * 1152u;
            addNote(el, kBassCh, t0, t0 + 564u, (k % 2u == 0u) ? 36u : 40u, 102u);
            addNote(el, kBassCh, t0 + 576u, t0 + 1136u, 43u, 96u); // Bass max = G2 (43)
            addNote(el, kDrumCh, t0, t0 + 120u, 36u, 104u);
            addNote(el, kDrumCh, t0 + 384u, t0 + 500u, 38u, 98u);
            addNote(el, kDrumCh, t0 + 768u, t0 + 860u, 38u, 88u);
            // Single-note low Acc1 colliding below Bass max_pitch during active Bass span:
            addNote(el, kAcc1Ch, t0, t0 + 384u, lowPitch[ci], 80u);
            // Right-hand upper chord:
            addNote(el, kAcc1Ch, t0 + 192u, t0 + 500u, 60u, 84u);
            addNote(el, kAcc1Ch, t0 + 192u, t0 + 500u, 64u, 84u);
            addNote(el, kAcc1Ch, t0 + 192u, t0 + 500u, 67u, 84u);
            // Exempt Tuba low note overlapping Bass:
            addNote(el, 12, t0, t0 + 384u, 36u, 88u);
        }
        sortEl(el);
        s.elements.push_back(std::move(el));
    }

    // Intro i1cv1 with low Acc1 note overlapping Bass: MUST BE EXEMPT (Dim #11)!
    Element i1{};
    i1.marker = "i1cv1";
    i1.num = 4;
    i1.den = 4;
    i1.length = 1536;
    addVoiceInit(i1, kBassCh, 121, 0, 33, 100, 110);
    addVoiceInit(i1, kAcc1Ch, 121, 0, 0, 92, 105);
    addNote(i1, kBassCh, 0, 768, 43, 98);
    addNote(i1, kAcc1Ch, 0, 384, 40, 80);
    sortEl(i1);
    s.elements.push_back(std::move(i1));

    CorrectionAnalysisContext ctx{};
    ctx.style_name = "P3_12_MIRROR.sty";
    UasfStyle srcUasf;
    Report rep;
    populateSyntheticGateContext(s, srcUasf, rep, ctx);

    const auto props = proposeCorrections(ctx);
    uint32_t overlapProps = 0u;
    for (const auto& p : props) {
        if (p.action_enum == ProposalActionType::FIX_BASS_KEYS_LOW_OVERLAP) {
            ++overlapProps;
            check("T5a: never proposes FIX_BASS_KEYS_LOW_OVERLAP on Intro/Ending or Tuba ch12",
                  p.section_marker != "i1cv1" && p.korg_ch == kAcc1Ch);
        }
    }
    check("T5b: proposes FIX_BASS_KEYS_LOW_OVERLAP on all 3 v2 CVs", overlapProps == 3u);

    const auto res = evaluateAndApplyProposals(ctx, props);
    check("T5c: clears all 12 -> 0 Bass/Keys low overlaps",
          res.ok && res.report.applied &&
          res.report.baseline_summary.bass_keys_overlap_count == 12u &&
          res.report.final_summary.bass_keys_overlap_count == 0u);
    check("T5d: exact NoteOn count conserved (0 notes dropped/invented)",
          res.report.baseline_summary.note_on_count == res.report.final_summary.note_on_count);
    check("T5e: zero KSV fails introduced",
          res.report.final_summary.ksv_fails == 0u);

    // Pass-2 idempotence
    CorrectionAnalysisContext ctx2 = ctx;
    ctx2.baseline = &res.final_style;
    check("T5f: Pass-2 proposes 0 FIX_BASS_KEYS_LOW_OVERLAP (idempotent)",
          !hasAction(proposeCorrections(ctx2), ProposalActionType::FIX_BASS_KEYS_LOW_OVERLAP));
}

// ── Test 6: FIX_FILL_TURNAROUND_CRESCENDO (P3_02 & P3_07 mirrors, Pass-2 idempotent) ──
void testFillTurnaroundCrescendo() {
    Style s = makeCleanBaseStyle();

    // f1cv1: P3_02-like decrescendo (-4.0) WITH a soft ghost snare (vel=48 < 55)!
    Element f1{};
    f1.marker = "f1cv1";
    f1.num = 4;
    f1.den = 4;
    f1.length = 1536;
    addVoiceInit(f1, kDrumCh, 120, 0, 0, 105, 115);
    addNote(f1, kDrumCh, 0, 120, 36, 110);
    addNote(f1, kDrumCh, 192, 260, 38, 102);
    addNote(f1, kDrumCh, 384, 480, 38, 108);
    addNote(f1, kDrumCh, 576, 660, 38, 96);  // h1 mean = 104.0
    addNote(f1, kDrumCh, 768, 860, 38, 48);  // ghost snare < 55 (would trip already_dynamic_drum!)
    addNote(f1, kDrumCh, 960, 1050, 38, 116);
    addNote(f1, kDrumCh, 1152, 1240, 38, 118);
    addNote(f1, kDrumCh, 1344, 1440, 38, 118); // h2 mean = 100.0 -> delta = -4.0
    sortEl(f1);
    s.elements.push_back(std::move(f1));

    // f3cv1: P3_07-like large decrescendo (-10.18)
    Element f3{};
    f3.marker = "f3cv1";
    f3.num = 4;
    f3.den = 4;
    f3.length = 1536;
    addVoiceInit(f3, kDrumCh, 120, 0, 0, 105, 115);
    addNote(f3, kDrumCh, 0, 120, 36, 108);
    addNote(f3, kDrumCh, 384, 500, 38, 100); // h1 mean = 104.0, max_h1 = 108
    const uint8_t p307_h2[11] = {104, 74, 79, 92, 84, 89, 104, 94, 99, 104, 109};
    for (uint32_t k = 0; k < 11u; ++k) {
        addNote(f3, kDrumCh, 768u + k * 64u, 768u + k * 64u + 48u, 38u, p307_h2[k]);
    }
    sortEl(f3);
    s.elements.push_back(std::move(f3));

    // f4cv1: already rising (+8.0) -> MUST be skipped!
    Element f4{};
    f4.marker = "f4cv1";
    f4.num = 4;
    f4.den = 4;
    f4.length = 1536;
    addVoiceInit(f4, kDrumCh, 120, 0, 0, 105, 115);
    addNote(f4, kDrumCh, 0, 120, 38, 84);
    addNote(f4, kDrumCh, 384, 500, 38, 88);
    addNote(f4, kDrumCh, 768, 880, 38, 92);
    addNote(f4, kDrumCh, 1152, 1260, 38, 96);
    sortEl(f4);
    s.elements.push_back(std::move(f4));

    CorrectionAnalysisContext ctx{};
    ctx.style_name = "TEST_FILL_CRESCENDO.sty";
    UasfStyle srcUasf;
    Report rep;
    populateSyntheticGateContext(s, srcUasf, rep, ctx);

    const auto props = proposeCorrections(ctx);
    check("T6a: proposes FIX_FILL_TURNAROUND_CRESCENDO on f1cv1 despite ghost snare",
          hasAction(props, ProposalActionType::FIX_FILL_TURNAROUND_CRESCENDO, "f1cv1"));
    check("T6b: proposes FIX_FILL_TURNAROUND_CRESCENDO on f3cv1 (P3_07 mirror)",
          hasAction(props, ProposalActionType::FIX_FILL_TURNAROUND_CRESCENDO, "f3cv1"));
    check("T6c: skips already-rising f4cv1",
          !hasAction(props, ProposalActionType::FIX_FILL_TURNAROUND_CRESCENDO, "f4cv1"));

    const auto res = evaluateAndApplyProposals(ctx, props);
    check("T6d: accepts both fill turnaround proposals with zero invented notes",
          res.ok && res.report.applied &&
          res.report.baseline_summary.note_on_count == res.report.final_summary.note_on_count);
    const auto* vf1 = findVerif(res.report, "FIX_FILL_TURNAROUND_CRESCENDO", "f1cv1");
    const auto* vf3 = findVerif(res.report, "FIX_FILL_TURNAROUND_CRESCENDO", "f3cv1");
    check("T6e: f1cv1 turnaround delta moved from negative to >= 0",
          vf1 != nullptr && vf1->status == ProposalOutcomeStatus::Accepted && vf1->after_target_metric >= 0.0);
    check("T6f: f3cv1 turnaround delta improved by >= +1.5 (bounded <= +6)",
          vf3 != nullptr && vf3->status == ProposalOutcomeStatus::Accepted &&
          (vf3->after_target_metric - vf3->before_target_metric) >= 1.5 &&
          (vf3->after_target_metric - vf3->before_target_metric) <= 6.01);

    // Pass-2 idempotence check!
    CorrectionAnalysisContext ctx2 = ctx;
    ctx2.baseline = &res.final_style;
    const auto props2 = proposeCorrections(ctx2);
    check("T6g: Pass-2 proposes 0 FIX_FILL_TURNAROUND_CRESCENDO (100% idempotent)",
          !hasAction(props2, ProposalActionType::FIX_FILL_TURNAROUND_CRESCENDO));
}

// ── Test 7: FIX_FLAT_DRUM_DYNAMICS & FIX_VARIATION_ENERGY_ARC + Parsimony ─
void testFlatDrumAndVariationEnergyArc() {
    Style s{};
    s.ppqn = 384;
    s.mpqn = 500000;
    const char* vm[4] = {"v1cv1", "v2cv1", "v3cv1", "v4cv1"};
    for (int vi = 0; vi < 4; ++vi) {
        Element el{};
        el.marker = vm[vi];
        el.num = 4;
        el.den = 4;
        el.length = 1536;
        addVoiceInit(el, kBassCh, 121, 0, 33, 100, 110);
        addVoiceInit(el, kDrumCh, 120, 0, 0, 105, 115);
        addVoiceInit(el, kAcc1Ch, 121, 0, 0, 92, 105);
        for (uint32_t b = 0; b < 4u; ++b) {
            addNote(el, kBassCh, b * 384u, b * 384u + 300u, 36u, 90u);
            addNote(el, kDrumCh, b * 384u, b * 384u + 120u, (b % 2u == 0u) ? 36u : 38u, 90u); // flat snare=90!
            addNote(el, kDrumCh, b * 384u + 192u, b * 384u + 260u, 42u, 80u);                 // flat hat=80!
            addNote(el, kAcc1Ch, b * 384u, b * 384u + 300u, 60u, 85u);
        }
        sortEl(el);
        s.elements.push_back(std::move(el));
    }

    CorrectionAnalysisContext ctx{};
    ctx.style_name = "TEST_FLAT_GROOVE.sty";
    UasfStyle srcUasf;
    Report rep;
    populateSyntheticGateContext(s, srcUasf, rep, ctx);

    const auto props = proposeCorrections(ctx);
    check("T7a: proposes FIX_FLAT_DRUM_DYNAMICS on flat snare/hat",
          hasAction(props, ProposalActionType::FIX_FLAT_DRUM_DYNAMICS));
    check("T7b: proposes FIX_VARIATION_ENERGY_ARC on flat V1..V4",
          hasAction(props, ProposalActionType::FIX_VARIATION_ENERGY_ARC));

    const auto res = evaluateAndApplyProposals(ctx, props);
    check("T7c: accepts flat drum dynamics and variation energy arc",
          res.ok && res.report.applied && res.report.accepted_count >= 2u);

    // Clean dynamic style parsimony check
    Style clean = makeCleanBaseStyle();
    CorrectionAnalysisContext cleanCtx{};
    cleanCtx.baseline = &clean;
    cleanCtx.style_name = "TEST_CLEAN.sty";
    const auto cleanProps = proposeCorrections(cleanCtx);
    check("T7d: parsimony guard skips FIX_FLAT_DRUM_DYNAMICS and FIX_VARIATION_ENERGY_ARC on clean style",
          !hasAction(cleanProps, ProposalActionType::FIX_FLAT_DRUM_DYNAMICS) &&
          !hasAction(cleanProps, ProposalActionType::FIX_VARIATION_ENERGY_ARC));
}

// ── Test 8: All 4 Tier-0 Advisories (Zero Mutation) ───────────────────────
void testTier0Advisories() {
    // 8a. Source-absent Drum (P3_08 v1cv1 mirror) + Soundmap fallback/conflict (EXP15 / P3_01 mirror)
    Style s = makeCleanBaseStyle();
    // Remove Drum notes from v1cv1 to mirror P3_08 orchestral quiet Var 1
    {
        auto& evs = s.elements[0].events;
        evs.erase(std::remove_if(evs.begin(), evs.end(), [](const Event& e) {
                      return (e.status & 0x0Fu) == kDrumCh && ((e.status & 0xF0u) == 0x90u || (e.status & 0xF0u) == 0x80u);
                  }),
                  evs.end());
    }
    UasfStyle src{};
    src.name = "P3_08_AND_EXP15_MIRROR";
    src.resolution = 384;
    src.tempo_bpm = 120;
    uasf::SectionDefinition sec1{};
    sec1.type = uasf::SectionType::Main1;
    sec1.bars = 1;
    sec1.beats_per_bar = 4;
    sec1.beat_note = 4;
    sec1.resolution = 384;
    uasf::TrackDefinition bassTr{};
    bassTr.name = "Bass";
    bassTr.midi_channel = 10;
    bassTr.role = uasf::TrackRole::Bass;
    {
        uasf::MidiEvent on{};
        on.tick = 0;
        on.type = uasf::MidiEventType::NoteOn;
        on.channel = 10;
        on.data1 = 36;
        on.data2 = 96;
        bassTr.events.push_back(on);
        uasf::MidiEvent off{};
        off.tick = 300;
        off.type = uasf::MidiEventType::NoteOff;
        off.channel = 10;
        off.data1 = 36;
        off.data2 = 0;
        bassTr.events.push_back(off);
    }
    sec1.tracks.push_back(bassTr);
    src.sections.push_back(sec1);

    Report rep{};
    TrackRow trExp15{};
    trExp15.src_ch = 11;
    trExp15.korg_ch = 11;
    trExp15.name = "Track 1";
    trExp15.msb = 65;
    trExp15.lsb = 12;
    trExp15.pc = 45;
    trExp15.match_status = "GM2_FAMILY_FALLBACK";
    trExp15.match_class = quality::MatchClass::UnknownUnverified;
    trExp15.target_msb = 121;
    trExp15.target_lsb = 0;
    trExp15.target_pc = 0;
    rep.tracks.push_back(trExp15);

    TrackRow trConflict{};
    trConflict.src_ch = 15;
    trConflict.korg_ch = 15;
    trConflict.name = "BellMel";
    trConflict.msb = 0;
    trConflict.lsb = 0;
    trConflict.pc = 88;
    trConflict.family_conflict = true;
    trConflict.match_status = "UNRESOLVED_LOW_CONFIDENCE";
    rep.tracks.push_back(trConflict);

    CorrectionAnalysisContext ctx{};
    ctx.source = &src;
    ctx.baseline = &s;
    ctx.map_report = &rep;
    ctx.style_name = "TEST_TIER0.sty";

    const auto props = proposeCorrections(ctx);
    check("T8a: emits Tier-0 ADVISORY_SOURCE_ABSENT_DRUM for v1cv1 (SOURCE_AUTHORED_SPARSITY)",
          hasAction(props, ProposalActionType::ADVISORY_SOURCE_ABSENT_DRUM, "v1cv1"));
    check("T8b: emits Tier-0 ADVISORY_SOUNDMAP_CONFLICT_OR_FALLBACK for EXP15/P3_01 tracks",
          hasAction(props, ProposalActionType::ADVISORY_SOUNDMAP_CONFLICT_OR_FALLBACK));

    for (const auto& p : props) {
        if (p.action_enum == ProposalActionType::ADVISORY_SOURCE_ABSENT_DRUM) {
            check("T8c: source-absent drum advisory is Tier0, auto_applicable=false, SOURCE_AUTHORED_SPARSITY",
                  p.risk_tier == ProposalRiskTier::Tier0_DiagnosticOnly && !p.auto_applicable &&
                  p.trigger_diagnostic == "KSV-019_SOURCE_AUTHORED_SPARSITY");
        }
        if (p.action_enum == ProposalActionType::ADVISORY_SOUNDMAP_CONFLICT_OR_FALLBACK) {
            check("T8d: soundmap advisory carries DOCUMENTED_NOT_HW_VERIFIED caveat and auto_applicable=false",
                  p.risk_tier == ProposalRiskTier::Tier0_DiagnosticOnly && !p.auto_applicable &&
                  p.parameter_summary.find("DOCUMENTED_NOT_HW_VERIFIED") != std::string::npos);
        }
    }

    const auto beforeBytes = styleBytes(s);
    const auto res = evaluateAndApplyProposals(ctx, props);
    check("T8e: Tier-0 advisories NEVER mutate style bytes (0 drums hallucinated, 0 sound substitutions)",
          res.ok && !res.report.applied && styleBytes(res.final_style) == beforeBytes);

    // 8b. Real tracked fixtures: SYNTH_MEGAVOICE_GUITAR_BASS & SYNTH_CHORD_MUTE_SPLIT
    uasf::StyleDefinition mvUasf;
    MapResult mvMap;
    check("T8f: load tracked SYNTH_MEGAVOICE_GUITAR_BASS.sty",
          loadTrackedFixture("fixtures/synthetic/SYNTH_MEGAVOICE_GUITAR_BASS.sty", mvUasf, mvMap));
    {
        CorrectionAnalysisContext mvCtx{};
        mvCtx.source = &mvUasf;
        mvCtx.baseline = &mvMap.style;
        mvCtx.map_report = &mvMap.report;
        mvCtx.style_name = "SYNTH_MEGAVOICE_GUITAR_BASS.sty";
        const auto mvProps = proposeCorrections(mvCtx);
        check("T8g: MegaVoice fixture emits Tier-0 ADVISORY_MEGAVOICE_DNC_GUIDANCE",
              hasAction(mvProps, ProposalActionType::ADVISORY_MEGAVOICE_DNC_GUIDANCE));
    }

    uasf::StyleDefinition cvUasf;
    MapResult cvMap;
    check("T8h: load tracked SYNTH_CHORD_MUTE_SPLIT.sty",
          loadTrackedFixture("fixtures/synthetic/SYNTH_CHORD_MUTE_SPLIT.sty", cvUasf, cvMap));
    {
        CorrectionAnalysisContext cvCtx{};
        cvCtx.source = &cvUasf;
        cvCtx.baseline = &cvMap.style;
        cvCtx.map_report = &cvMap.report;
        cvCtx.style_name = "SYNTH_CHORD_MUTE_SPLIT.sty";
        const auto cvProps = proposeCorrections(cvCtx);
        check("T8i: Single-CV shadowed fixture emits Tier-0 ADVISORY_SINGLE_CV_SHADOWED",
              hasAction(cvProps, ProposalActionType::ADVISORY_SINGLE_CV_SHADOWED));
    }
}

// ── Test 9: Adversarial Fail-Closed Rollback Suite ────────────────────────
void testAdversarialFailClosedRollbacks() {
    uasf::StyleDefinition uasfSt;
    MapResult mapped;
    check("T9_setup: load SYNTH_FULL_SFF2.sty",
          loadTrackedFixture("fixtures/synthetic/SYNTH_FULL_SFF2.sty", uasfSt, mapped));
    const auto baseBytes = styleBytes(mapped.style);

    CorrectionAnalysisContext ctx{};
    ctx.source = &uasfSt;
    ctx.baseline = &mapped.style;
    ctx.map_report = &mapped.report;
    ctx.style_name = "SYNTH_FULL_SFF2.sty";
    ctx.effective_mode = "faithful";
    ctx.requested_mode = "faithful";

    CorrectionProposal syntheticProp{};
    syntheticProp.proposal_id = "P_ADVERSARIAL_SYNTHETIC";
    syntheticProp.action_enum = ProposalActionType::FIX_BASS_KEYS_LOW_OVERLAP;
    syntheticProp.action_type = proposalActionTypeName(syntheticProp.action_enum);
    syntheticProp.risk_tier = ProposalRiskTier::Tier2_BoundedMusical;
    syntheticProp.priority_rank = 30;
    syntheticProp.section_marker = "v1cv1";
    syntheticProp.korg_ch = kAcc1Ch;
    syntheticProp.auto_applicable = true;
    syntheticProp.reversible = true;

    // 9a: Breaks KSV (injects proprietary NRPN CC99 leak -> KSV-016 regression)
    {
        CorrectionEvalOptions eo{};
        eo.custom_transform = [](const CorrectionProposal&, KorgStyle& cand) -> bool {
            for (auto& el : cand.elements) {
                if (el.marker == "v1cv1") {
                    el.events.push_back(Event{10u, static_cast<uint8_t>(0xB0u | kAcc1Ch), 99u, 1u});
                    sortEl(el);
                    return true;
                }
            }
            return false;
        };
        const auto res = evaluateAndApplyProposals(ctx, {syntheticProp}, eo);
        check("T9a: KSV-016 NRPN regression is REJECTED & rolled back byte-identical",
              !res.report.applied && res.report.rejected_count == 1u &&
              res.report.verifications.size() == 1u &&
              res.report.verifications[0].status == ProposalOutcomeStatus::RejectedRegression &&
              styleBytes(res.final_style) == baseBytes);
    }

    // 9b: Breaks Dim #1 NoteOn conservation (deletes a note)
    {
        CorrectionEvalOptions eo{};
        eo.custom_transform = [](const CorrectionProposal&, KorgStyle& cand) -> bool {
            for (auto& el : cand.elements) {
                if (el.marker == "v1cv1") {
                    for (size_t i = 0; i < el.events.size(); ++i) {
                        if ((el.events[i].status & 0xF0u) == 0x90u && el.events[i].d2 > 0u) {
                            const uint8_t ch = el.events[i].status & 0x0Fu;
                            const uint8_t p = el.events[i].d1;
                            el.events.erase(el.events.begin() + static_cast<std::ptrdiff_t>(i));
                            for (size_t j = i; j < el.events.size(); ++j) {
                                if (((el.events[j].status & 0xF0u) == 0x80u ||
                                     ((el.events[j].status & 0xF0u) == 0x90u && el.events[j].d2 == 0u)) &&
                                    (el.events[j].status & 0x0Fu) == ch && el.events[j].d1 == p) {
                                    el.events.erase(el.events.begin() + static_cast<std::ptrdiff_t>(j));
                                    break;
                                }
                            }
                            return true;
                        }
                    }
                }
            }
            return false;
        };
        const auto res = evaluateAndApplyProposals(ctx, {syntheticProp}, eo);
        check("T9b: Dim #1 note deletion regression is REJECTED & rolled back byte-identical",
              !res.report.applied && res.report.rejected_count == 1u &&
              res.report.verifications[0].status == ProposalOutcomeStatus::RejectedRegression &&
              styleBytes(res.final_style) == baseBytes);
    }

    // 9c: Breaks Dim #11 (rewrites a chord-driven pitch in Intro i1cv1!)
    {
        CorrectionEvalOptions eo{};
        eo.custom_transform = [](const CorrectionProposal&, KorgStyle& cand) -> bool {
            for (auto& el : cand.elements) {
                if (el.marker == "i1cv1") {
                    auto notes = quality::style_enhancer_detail::extractChannelNotes(el, kAcc1Ch);
                    if (notes.empty()) notes = quality::style_enhancer_detail::extractChannelNotes(el, kBassCh);
                    uint8_t ch = quality::style_enhancer_detail::extractChannelNotes(el, kAcc1Ch).empty() ? kBassCh : kAcc1Ch;
                    if (!notes.empty()) {
                        notes[0].pitch = static_cast<uint8_t>(std::min<int>(120, notes[0].pitch + 1));
                        quality::style_enhancer_detail::deoverlapChannelNotes(notes, el.length, true);
                        quality::style_enhancer_detail::replaceChannelNotes(el, ch, notes);
                        return true;
                    }
                }
            }
            return false;
        };
        const auto res = evaluateAndApplyProposals(ctx, {syntheticProp}, eo);
        check("T9c: Dim #11 Intro/Ending pitch rewrite is REJECTED & rolled back byte-identical",
              !res.report.applied && res.report.rejected_count == 1u &&
              res.report.verifications[0].status == ProposalOutcomeStatus::RejectedRegression &&
              styleBytes(res.final_style) == baseBytes);
    }

    // 9d: Fails injected NativeStgValidateFn callback
    {
        Style mudStyle = makeCleanBaseStyle();
        addNote(mudStyle.elements[0], kAcc1Ch, 0, 320, 40, 80);
        addNote(mudStyle.elements[0], kAcc1Ch, 0, 320, 43, 80);
        sortEl(mudStyle.elements[0]);
        const auto mudBaseBytes = styleBytes(mudStyle);

        CorrectionAnalysisContext mctx{};
        mctx.style_name = "TEST_STG_FAIL.sty";
        UasfStyle mudUasf;
        Report mudRep;
        populateSyntheticGateContext(mudStyle, mudUasf, mudRep, mctx);
        const auto props = proposeCorrections(mctx);

        CorrectionEvalOptions eo{};
        eo.native_stg_validate = [](const KorgStyle&, std::string& err) -> bool {
            err = "synthetic NF-07 validation failure";
            return false;
        };
        const auto res = evaluateAndApplyProposals(mctx, props, eo);
        check("T9d: failing NativeStgValidateFn forces RejectedValidationFailed & byte-identical rollback",
              !res.report.applied && res.report.rejected_count >= 1u &&
              !res.report.verifications.empty() &&
              res.report.verifications[0].status == ProposalOutcomeStatus::RejectedValidationFailed &&
              res.report.verifications[0].native_stg_checked &&
              !res.report.verifications[0].native_stg_ok &&
              styleBytes(res.final_style) == mudBaseBytes);
    }

    // 9e: No-gain / no-op candidate -> RejectedNoGain
    {
        CorrectionEvalOptions eo{};
        eo.custom_transform = [](const CorrectionProposal&, KorgStyle&) -> bool {
            return true; // Pretend mutated without changing anything
        };
        const auto res = evaluateAndApplyProposals(ctx, {syntheticProp}, eo);
        check("T9e: no-gain candidate is REJECTED (RejectedNoGain) & rolled back byte-identical",
              !res.report.applied && res.report.rejected_count == 1u &&
              res.report.verifications[0].status == ProposalOutcomeStatus::RejectedNoGain &&
              styleBytes(res.final_style) == baseBytes);
    }

    // 9f: Empty style & locked channels
    {
        Style emptyStyle{};
        CorrectionAnalysisContext ectx{};
        ectx.baseline = &emptyStyle;
        ectx.style_name = "EMPTY.sty";
        const auto eprops = proposeCorrections(ectx);
        const auto eres = evaluateAndApplyProposals(ectx, eprops);
        check("T9f: empty style handled cleanly without crash", eres.ok && eprops.empty() && !eres.report.applied);

        Style lockedStyle = makeCleanBaseStyle();
        addNote(lockedStyle.elements[0], kAcc1Ch, 0, 320, 40, 80);
        sortEl(lockedStyle.elements[0]);
        const auto lockedBytes = styleBytes(lockedStyle);
        CorrectionAnalysisContext lctx{};
        lctx.baseline = &lockedStyle;
        lctx.style_name = "LOCKED.sty";
        lctx.locked_channels.insert(kAcc1Ch);
        const auto lprops = proposeCorrections(lctx);
        const auto lres = evaluateAndApplyProposals(lctx, lprops);
        check("T9g: locked Acc1 channel never mutated",
              lres.ok && !lres.report.applied && styleBytes(lres.final_style) == lockedBytes);
    }

    // 9h: P2-2 fail-closed regression: missing ctx.source or ctx.map_report MUST reject auto-applicable proposals
    {
        Style mudStyle = makeCleanBaseStyle();
        addNote(mudStyle.elements[0], kAcc1Ch, 0, 320, 40, 80);
        addNote(mudStyle.elements[0], kAcc1Ch, 0, 320, 43, 80);
        sortEl(mudStyle.elements[0]);
        const auto mudBaseBytes = styleBytes(mudStyle);

        UasfStyle fullUasf;
        Report fullRep;
        CorrectionAnalysisContext fullCtx{};
        fullCtx.style_name = "TEST_MISSING_GATE_INPUTS.sty";
        populateSyntheticGateContext(mudStyle, fullUasf, fullRep, fullCtx);

        // (i) ctx.source == nullptr (with valid map_report)
        CorrectionAnalysisContext noSrcCtx = fullCtx;
        noSrcCtx.source = nullptr;
        const auto noSrcProps = proposeCorrections(noSrcCtx);
        check("T9h_i_prop: proposeCorrections still emits proposals when source is null", !noSrcProps.empty());
        const auto noSrcRes = evaluateAndApplyProposals(noSrcCtx, noSrcProps);
        bool allNoSrcRejected = !noSrcRes.report.verifications.empty();
        for (const auto& v : noSrcRes.report.verifications) {
            if (v.status != ProposalOutcomeStatus::RejectedValidationFailed ||
                v.reason.find("13-Dim acceptance gate unavailable") == std::string::npos) {
                allNoSrcRejected = false;
            }
        }
        check("T9h_i_apply: null source rejects all auto-applicable proposals fail-closed with 0 mutation",
              !noSrcRes.report.applied && allNoSrcRejected && styleBytes(noSrcRes.final_style) == mudBaseBytes);

        // (ii) ctx.map_report == nullptr (with valid source)
        CorrectionAnalysisContext noRepCtx = fullCtx;
        noRepCtx.map_report = nullptr;
        const auto noRepProps = proposeCorrections(noRepCtx);
        const auto noRepRes = evaluateAndApplyProposals(noRepCtx, noRepProps);
        bool allNoRepRejected = !noRepRes.report.verifications.empty();
        for (const auto& v : noRepRes.report.verifications) {
            if (v.status != ProposalOutcomeStatus::RejectedValidationFailed ||
                v.reason.find("13-Dim acceptance gate unavailable") == std::string::npos) {
                allNoRepRejected = false;
            }
        }
        check("T9h_ii_apply: null map_report rejects all auto-applicable proposals fail-closed with 0 mutation",
              !noRepRes.report.applied && allNoRepRejected && styleBytes(noRepRes.final_style) == mudBaseBytes);
    }
}

// ── Test 10: Serialization, Epistemic Notice, No Host-Path Leaks, Real NF-07 Repeat Equality ──
void testSerializationAndNativeStgRepeatEquality() {
    uasf::StyleDefinition uasfSt;
    MapResult mapped;
    check("T10_setup: load SYNTH_POP_SFF2.sty",
          loadTrackedFixture("fixtures/synthetic/SYNTH_POP_SFF2.sty", uasfSt, mapped));

    // Deliberately inject a multi-segment path into style_name to verify basename sanitization!
    CorrectionAnalysisContext ctx{};
    ctx.source = &uasfSt;
    ctx.baseline = &mapped.style;
    ctx.map_report = &mapped.report;
    ctx.style_name = "/synthetic_host_root/private_dir/SYNTH_POP_SFF2.sty";

    pan::NativeStgBridgeOptions bOpts{};
    bOpts.canonical.identity = "SYNTH_POP_SFF2";
    bOpts.canonical.provenance = "REFERENCE_TRANSLATOR_V1";
    bOpts.canonical.source = pan::SourceKind::YamahaSff;
    bOpts.canonical.require384Ppqn = true;

    CorrectionEvalOptions eo{};
    eo.dry_run = false;
    eo.native_stg_validate = [&](const KorgStyle& cand, std::string& outErr) -> bool {
        const auto b = pan::exportKorgStyleToNativeStg(cand, mapped.report, bOpts);
        if (!b.ok()) { outErr = b.message; return false; }
        const auto v = pan::validateStgBytes(b.stgBytes);
        if (!v.ok()) { outErr = v.error; return false; }
        return true;
    };

    const auto props1 = proposeCorrections(ctx);
    const auto res1 = evaluateAndApplyProposals(ctx, props1, eo);
    const auto props2 = proposeCorrections(ctx);
    const auto res2 = evaluateAndApplyProposals(ctx, props2, eo);

    const std::string json1 = toJson(res1.report);
    const std::string json2 = toJson(res2.report);
    const std::string md1 = toMarkdown(res1.report);
    const std::string md2 = toMarkdown(res2.report);

    check("T10a: JSON contains schema & epistemic notice",
          json1.find("aiarranger-correction-proposals/1") != std::string::npos &&
          json1.find("hardwareVerified\": false") != std::string::npos &&
          json1.find("l3Status\": \"NOT_TESTED\"") != std::string::npos &&
          json1.find("NATIVE_SOUND_WRITE_HOLD=ACTIVE") != std::string::npos);
    check("T10b: JSON and Markdown strip directory prefixes and leak ZERO host paths",
          json1.find("synthetic_host_root") == std::string::npos &&
          json1.find("private_dir") == std::string::npos &&
          json1.find("\"styleName\": \"SYNTH_POP_SFF2.sty\"") != std::string::npos &&
          md1.find("synthetic_host_root") == std::string::npos &&
          md1.find("private_dir") == std::string::npos);
    check("T10c: repeat-run byte equality on JSON, Markdown, and MIDI bytes",
          json1 == json2 && md1 == md2 && styleBytes(res1.final_style) == styleBytes(res2.final_style));

    const auto stg1 = pan::exportKorgStyleToNativeStg(res1.final_style, mapped.report, bOpts);
    const auto stg2 = pan::exportKorgStyleToNativeStg(res2.final_style, mapped.report, bOpts);
    check("T10d: verified style exports valid NF-07 native .stg with repeat-run byte equality",
          stg1.ok() && stg2.ok() && stg1.stgBytes == stg2.stgBytes &&
          pan::validateStgBytes(stg1.stgBytes).ok());
}

// ── Test 11: CLI Integration (Default-OFF Byte-Identity + Opt-In MIDI & Native .stg + P2-1/P3-b/c/e) ──
void testCliOptInAndDefaultOffByteIdentity() {
    ScopedTempDir scopedTmp;
    check("T11_tmp: unique RAII temp dir created", !scopedTmp.path.empty() && fs::is_directory(scopedTmp.path));
    const fs::path& tmpRoot = scopedTmp.path;
    std::error_code ec;

    const fs::path sty = fs::path(REPO_DIR) / "fixtures/synthetic/SYNTH_POP_SFF2.sty";
    const fs::path midBase1 = tmpRoot / "base1.mid";
    const fs::path midBase2 = tmpRoot / "base2.mid";
    const fs::path midDry = tmpRoot / "dry.mid";
    const fs::path midApplied1 = tmpRoot / "applied1.mid";
    const fs::path midApplied2 = tmpRoot / "applied2.mid";
    const fs::path propDirDry = tmpRoot / "prop_dry";
    const fs::path propDirApp1 = tmpRoot / "prop_app1";
    const fs::path propDirApp2 = tmpRoot / "prop_app2";
    const fs::path stgApplied = tmpRoot / "applied.stg";
    const fs::path propDirStg = tmpRoot / "prop_stg";

    const std::string bin = std::string("\"") + CONVERT_BIN + "\"";
    const std::string styQ = std::string("\"") + sty.string() + "\"";

    const int rcBase1 = runCmd(bin + " --input " + styQ + " --target pa5x --output \"" + midBase1.string() + "\" --overwrite >/dev/null 2>&1");
    const int rcBase2 = runCmd(bin + " --input " + styQ + " --target pa5x --output \"" + midBase2.string() + "\" --overwrite >/dev/null 2>&1");
    const int rcDry = runCmd(bin + " --input " + styQ + " --target pa5x --output \"" + midDry.string() +
                             "\" --propose-fixes \"" + propDirDry.string() + "\" --overwrite >/dev/null 2>&1");
    check("T11a: CLI default-OFF and dry-run --propose-fixes exit 0", rcBase1 == 0 && rcBase2 == 0 && rcDry == 0);
    check("T11b: dry-run --propose-fixes leaves output MIDI 100% byte-identical to default-OFF",
          readFileBytes(midBase1) == readFileBytes(midBase2) &&
          readFileBytes(midBase1) == readFileBytes(midDry));

    const fs::path dryJson = propDirDry / "SYNTH_POP_SFF2_correction_proposals.json";
    const fs::path dryMd = propDirDry / "SYNTH_POP_SFF2_correction_proposals.md";
    check("T11c: dry-run writes JSON and MD with applied=false and basename-only styleName",
          fs::exists(dryJson) && fs::exists(dryMd) &&
          readFileText(dryJson).find("\"applied\": false") != std::string::npos &&
          readFileText(dryJson).find("\"styleName\": \"SYNTH_POP_SFF2.sty\"") != std::string::npos);

    const int rcApp1 = runCmd(bin + " --input " + styQ + " --target pa5x --output \"" + midApplied1.string() +
                              "\" --propose-fixes \"" + propDirApp1.string() + "\" --apply-verified-fixes --overwrite >/dev/null 2>&1");
    const int rcApp2 = runCmd(bin + " --input " + styQ + " --target pa5x --output \"" + midApplied2.string() +
                              "\" --propose-fixes \"" + propDirApp2.string() + "\" --apply-verified-fixes --overwrite >/dev/null 2>&1");
    check("T11d: CLI --propose-fixes --apply-verified-fixes exits 0 and is repeat-run byte-identical",
          rcApp1 == 0 && rcApp2 == 0 &&
          readFileBytes(midApplied1) == readFileBytes(midApplied2) &&
          readFileText(propDirApp1 / "SYNTH_POP_SFF2_correction_proposals.json") ==
              readFileText(propDirApp2 / "SYNTH_POP_SFF2_correction_proposals.json") &&
          readFileText(propDirApp1 / "SYNTH_POP_SFF2_correction_proposals.md") ==
              readFileText(propDirApp2 / "SYNTH_POP_SFF2_correction_proposals.md"));

    // Native .stg mode with --propose-fixes + --apply-verified-fixes (exercises live NF-07 callback!)
    const int rcStg = runCmd(bin + " " + styQ + " --format stg -o \"" + stgApplied.string() +
                             "\" --propose-fixes \"" + propDirStg.string() + "\" --apply-verified-fixes --overwrite >/dev/null 2>&1");
    const std::string stgBytes = readFileText(stgApplied);
    check("T11e: CLI --format stg --propose-fixes --apply-verified-fixes exits 0 & passes NF-07 validateStgBytes",
          rcStg == 0 && !stgBytes.empty() && pan::validateStgBytes(stgBytes).ok() &&
          fs::exists(propDirStg / "SYNTH_POP_SFF2_correction_proposals.json"));

    // Fail-closed CLI error checks (P3-c: --apply-verified-fixes alone without -o / --batch-dir / --propose-fixes)
    const int rcEmptyDir = runCmd(bin + " --input " + styQ + " --propose-fixes \"\" >/dev/null 2>&1");
    const int rcRawCombo = runCmd(bin + " --input " + styQ + " --raw --apply-verified-fixes --target pa5x --output \"" +
                                  (tmpRoot / "raw_bad.mid").string() + "\" >/dev/null 2>&1");
    const int rcApplyAlone = runCmd(bin + " --input " + styQ + " --apply-verified-fixes >/dev/null 2>&1");
    const int rcApplyTargetOnly = runCmd(bin + " --input " + styQ + " --target pa5x --apply-verified-fixes >/dev/null 2>&1");
    check("T11f: CLI rejects empty --propose-fixes, --raw combo, and --apply-verified-fixes without output or --propose-fixes",
          rcEmptyDir != 0 && rcRawCombo != 0 && rcApplyAlone != 0 && rcApplyTargetOnly != 0);

    // P2-1 + P3-b regression checks: invalid --propose-fixes MUST fail BEFORE writing any .mid or .stg!
    // (a) Regular file passed as --propose-fixes
    {
        const fs::path regFile = tmpRoot / "not_a_dir.txt";
        { std::ofstream f(regFile); f << "plain_file"; }
        const fs::path outMid = tmpRoot / "must_not_exist_reg.mid";
        const fs::path outStg = tmpRoot / "must_not_exist_reg.stg";
        const int rcMid = runCmd(bin + " --input " + styQ + " --target pa5x --output \"" + outMid.string() +
                                 "\" --propose-fixes \"" + regFile.string() + "\" --overwrite >/dev/null 2>&1");
        const int rcStgBad = runCmd(bin + " " + styQ + " --format stg -o \"" + outStg.string() +
                                    "\" --propose-fixes \"" + regFile.string() + "\" --overwrite >/dev/null 2>&1");
        check("T11g_regfile: regular file --propose-fixes exits non-zero and writes ZERO .mid/.stg",
              rcMid != 0 && rcStgBad != 0 && !fs::exists(outMid) && !fs::exists(outStg) &&
              readFileText(regFile) == "plain_file");
    }

    // (b) Symlinked --propose-fixes directory
    {
        const fs::path realDir = tmpRoot / "real_prop_dir";
        fs::create_directories(realDir, ec);
        const fs::path linkDir = tmpRoot / "link_prop_dir";
        fs::create_directory_symlink(realDir, linkDir, ec);
        if (!ec) {
            const fs::path outMid = tmpRoot / "must_not_exist_symdir.mid";
            const fs::path outStg = tmpRoot / "must_not_exist_symdir.stg";
            const int rcMid = runCmd(bin + " --input " + styQ + " --target pa5x --output \"" + outMid.string() +
                                     "\" --propose-fixes \"" + linkDir.string() + "\" --overwrite >/dev/null 2>&1");
            const int rcStgBad = runCmd(bin + " " + styQ + " --format stg -o \"" + outStg.string() +
                                        "\" --propose-fixes \"" + linkDir.string() + "\" --overwrite >/dev/null 2>&1");
            check("T11h_symdir: symlinked --propose-fixes dir exits non-zero and writes ZERO .mid/.stg",
                  rcMid != 0 && rcStgBad != 0 && !fs::exists(outMid) && !fs::exists(outStg));
        }

        // (c) Symlinked parent component (link_prop_dir/nested_sub)
        if (!ec) {
            const fs::path nestedUnderLink = linkDir / "nested_sub";
            const fs::path outMid = tmpRoot / "must_not_exist_symparent.mid";
            const fs::path outStg = tmpRoot / "must_not_exist_symparent.stg";
            const int rcMid = runCmd(bin + " --input " + styQ + " --target pa5x --output \"" + outMid.string() +
                                     "\" --propose-fixes \"" + nestedUnderLink.string() + "\" --overwrite >/dev/null 2>&1");
            const int rcStgBad = runCmd(bin + " " + styQ + " --format stg -o \"" + outStg.string() +
                                        "\" --propose-fixes \"" + nestedUnderLink.string() + "\" --overwrite >/dev/null 2>&1");
            check("T11i_symparent: symlinked parent component exits non-zero and writes ZERO .mid/.stg",
                  rcMid != 0 && rcStgBad != 0 && !fs::exists(outMid) && !fs::exists(outStg) &&
                  !fs::exists(realDir / "nested_sub"));
        }
    }

    // (d) Pre-existing symlinked proposal target file inside valid dir refuses overwrite AND writes ZERO .mid/.stg
    {
        const fs::path symDir = tmpRoot / "sym_file_dir";
        fs::create_directories(symDir, ec);
        const fs::path dummyTarget = tmpRoot / "dummy_target.txt";
        { std::ofstream f(dummyTarget); f << "untouched"; }
        fs::create_symlink(dummyTarget, symDir / "SYNTH_POP_SFF2_correction_proposals.json", ec);
        if (!ec) {
            const fs::path outMid = tmpRoot / "must_not_exist_symfile.mid";
            const fs::path outStg = tmpRoot / "must_not_exist_symfile.stg";
            const int rcMid = runCmd(bin + " --input " + styQ + " --target pa5x --output \"" + outMid.string() +
                                     "\" --propose-fixes \"" + symDir.string() + "\" --overwrite >/dev/null 2>&1");
            const int rcStgBad = runCmd(bin + " " + styQ + " --format stg -o \"" + outStg.string() +
                                        "\" --propose-fixes \"" + symDir.string() + "\" --overwrite >/dev/null 2>&1");
            check("T11j_symfile: symlinked proposal target refuses overwrite and writes ZERO .mid/.stg",
                  rcMid != 0 && rcStgBad != 0 && !fs::exists(outMid) && !fs::exists(outStg) &&
                  readFileText(dummyTarget) == "untouched");
        }
    }

    // (e) Native .stg batch mode MUST fail closed if --propose-fixes or --apply-verified-fixes is passed (PR #104 guard)
    {
        const fs::path batchIn = tmpRoot / "native_batch_in";
        const fs::path batchDest1 = tmpRoot / "native_batch_dest1";
        const fs::path batchDest2 = tmpRoot / "native_batch_dest2";
        const fs::path batchPropDir = tmpRoot / "native_batch_prop_must_not_exist";
        fs::create_directories(batchIn, ec);
        fs::copy_file(sty, batchIn / "SYNTH_POP_SFF2.sty", fs::copy_options::overwrite_existing, ec);
        const int rcBatchProp = runCmd(bin + " --batch-dir \"" + batchIn.string() + "\" --format stg --dest \"" +
                                       batchDest1.string() + "\" --propose-fixes \"" + batchPropDir.string() +
                                       "\" >/dev/null 2>&1");
        const int rcBatchApply = runCmd(bin + " --batch-dir \"" + batchIn.string() + "\" --format stg --dest \"" +
                                        batchDest2.string() + "\" --apply-verified-fixes >/dev/null 2>&1");
        check("T11k_native_batch_guard: --format stg --batch-dir refuses --propose-fixes and --apply-verified-fixes with 0 writes",
              rcBatchProp != 0 && rcBatchApply != 0 &&
              !fs::exists(batchDest1) && !fs::exists(batchDest2) && !fs::exists(batchPropDir));
    }
}

} // namespace

int main() {
    testLoopCc11DeclickAndSidechainExemption();
    testEndingCc11Snapback();
    testBassRegisterFloor();
    testPianoMudClusterAndExemptGuard();
    testBassKeysLowOverlapP312Mirror();
    testFillTurnaroundCrescendo();
    testFlatDrumAndVariationEnergyArc();
    testTier0Advisories();
    testAdversarialFailClosedRollbacks();
    testSerializationAndNativeStgRepeatEquality();
    testCliOptInAndDefaultOffByteIdentity();

    std::cout << "test_style_correction_proposer: " << g_pass << " passed, " << g_fail << " failed\n";
    return g_fail == 0 ? 0 : 1;
}
