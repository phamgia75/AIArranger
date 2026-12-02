// Phase 7.1 (M1..M5) regression tests: matched-condition section fingerprints, Mode 0 chord-mask CV split and
// same-pitch lifecycle closure, generic->explicit name upgrade and guarded same-tuple propagation, per-source-owner
// controller recovery, and NTT-aware allocator compatibility with blocking-reason diagnostics.
// 100% synthetic CC0 fixtures. No private data, no local paths.

#include "exporters/korg/casm_track_allocator.h"
#include "exporters/korg/fidelity_ledger.h"
#include "exporters/korg/genos_to_korg.h"
#include "exporters/korg/independent_acceptance_gate.h"
#include "exporters/korg/korg_style_smf.h"
#include "exporters/korg/mix_normalizer.h"
#include "exporters/korg/pa5x_smf_validator.h"
#include "exporters/korg/phase7_bundle.h"
#include "exporters/korg/pa5x_sound_matcher.h"
#include "exporters/korg/same_pitch_lifecycle.h"
#include "exporters/korg/section_fingerprint.h"
#include "exporters/korg/timbre_profiler.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <tuple>
#include <vector>

using namespace ai_arranger;
using namespace ai_arranger::exporters::korg;
using namespace ai_arranger::exporters::korg::quality;
using ai_arranger::uasf::MidiEvent;
using ai_arranger::uasf::MidiEventType;
using ai_arranger::uasf::SectionDefinition;
using ai_arranger::uasf::SectionType;
using ai_arranger::uasf::StyleDefinition;
using ai_arranger::uasf::TrackDefinition;
using ai_arranger::uasf::TrackRole;

namespace {

int failures = 0;
int passes = 0;

#define TEST(name, expr) do { \
    if (!(expr)) { std::fprintf(stderr, "  FAIL: %s (line %d)\n", name, __LINE__); ++failures; } \
    else { std::printf("  PASS: %s\n", name); ++passes; } } while (0)

using Note = std::tuple<uint32_t, uint32_t, uint8_t, uint8_t>;   // on, off, pitch, vel

struct CasmOpts {
    uint8_t dest = 0xFF;
    uint8_t ntr = 0, ntt = 2;
    bool bass = false;
    uint64_t chord = 0x3FFFFFFFFULL;
    uint8_t note_low = 0;
    uint8_t rtr = 0;
};

TrackDefinition mk(uint8_t ch, const char* name, TrackRole role, int msb, int lsb, int pc, const CasmOpts& c,
                   const std::vector<Note>& notes, const std::vector<std::tuple<uint32_t, uint8_t, uint8_t>>& ccs = {}) {
    TrackDefinition tr{};
    tr.midi_channel = ch;
    tr.name = name;
    tr.role = role;
    tr.is_drum = role == TrackRole::Drum || role == TrackRole::Percussion;
    tr.articulation.has_casm_meta = true;
    tr.articulation.dest_channel = c.dest == 0xFF ? ch : c.dest;
    tr.articulation.ntr = c.ntr;
    tr.articulation.ntt = c.ntt;
    tr.articulation.ntt_bass = c.bass;
    tr.articulation.note_low = c.note_low;
    tr.articulation.rtr = c.rtr;
    tr.articulation.chord_mute_mask = c.chord;
    tr.articulation.note_mute_mask = 0x0FFF;
    if (msb >= 0) tr.events.push_back({MidiEventType::ControlChange, ch, 0, static_cast<uint8_t>(msb), 0});
    if (lsb >= 0) tr.events.push_back({MidiEventType::ControlChange, ch, 32, static_cast<uint8_t>(lsb), 0});
    if (pc >= 0) tr.events.push_back({MidiEventType::ProgramChange, ch, static_cast<uint8_t>(pc), 0, 0});
    for (const auto& [tk, cc, v] : ccs) tr.events.push_back({MidiEventType::ControlChange, ch, cc, v, tk});
    for (const auto& [on, off, p, v] : notes) {
        tr.events.push_back({MidiEventType::NoteOn, ch, p, v, on});
        tr.events.push_back({MidiEventType::NoteOff, ch, p, 0, off});
    }
    return tr;
}

SectionDefinition sec(SectionType t, const char* name, uint32_t bars, std::vector<TrackDefinition> tracks) {
    SectionDefinition s{};
    s.type = t;
    s.name = name;
    s.bars = bars;
    s.resolution = 480;
    s.beats_per_bar = 4;
    s.beat_note = 4;
    s.tracks = std::move(tracks);
    return s;
}

StyleDefinition style(const char* name, std::vector<SectionDefinition> secs) {
    StyleDefinition st{};
    st.name = name;
    st.tempo_bpm = 100;
    st.resolution = 480;
    st.sections = std::move(secs);
    return st;
}

// Same-channel same-pitch NoteOn while that note is still sounding, across the whole style output.
uint32_t stackedOutputNoteOns(const Style& s) {
    uint32_t n = 0;
    for (const auto& el : s.elements) {
        std::map<std::pair<int, int>, int> active;
        for (const auto& e : el.events) {   // events are tick sorted, NoteOff before NoteOn on a tick
            const int ch = e.status & 0x0F;
            const bool on = (e.status & 0xF0u) == 0x90u && e.d2 > 0;
            const bool off = (e.status & 0xF0u) == 0x80u || ((e.status & 0xF0u) == 0x90u && e.d2 == 0);
            if (on) { if (active[{ch, e.d1}] > 0) ++n; ++active[{ch, e.d1}]; }
            else if (off && active[{ch, e.d1}] > 0) --active[{ch, e.d1}];
        }
    }
    return n;
}

const Element* findEl(const Style& s, const std::string& marker) {
    for (const auto& el : s.elements) if (el.marker == marker) return &el;
    return nullptr;
}

int ccAtTick0(const Element& el, int ch, int cc) {
    int v = -1;
    for (const auto& e : el.events)
        if (e.tick == 0 && (e.status & 0xF0u) == 0xB0u && (e.status & 0x0F) == ch && e.d1 == cc) v = e.d2;
    return v;
}

std::string ksvStatus(const Style& s, const char* id) {
    const auto w = write(s);
    if (!w.ok) return "WRITE_REFUSED";
    const auto r = validator::validateBytes(w.bytes);
    const auto* c = r.find(id);
    return c ? c->status : "MISSING";
}

TrackTimbreProfile prof(uint8_t src, TimbreFamily fam, int msb, int lsb, int pc, uint8_t conf, VerificationStatus v,
                        uint8_t korg = 11, uint8_t median = 70, uint8_t poly = 4, double dur = 1.5) {
    TrackTimbreProfile p;
    p.src_ch = src; p.korg_ch = korg;
    p.yamaha_msb = msb; p.yamaha_lsb = lsb; p.yamaha_pc = pc;
    p.inferred.family = fam;
    p.confidence = conf;
    p.evidence.verification = v;
    p.pitch_median = median; p.max_polyphony = poly; p.mean_duration_beats = dur;
    p.note_count = 50;
    p.rationale = v == VerificationStatus::SemanticCorroborated ? "yamaha-bank:8-panel-semantic" : "yamaha-bank:8-non-gm-unverified";
    return p;
}

}  // namespace

int main() {
    std::printf("Test: Phase 7.1 M1..M5 fidelity recovery\n");

    // ───────────────────────── M1: matched-condition section fingerprints ─────────────────────────
    {
        // Main A: dense Major alternative + sparse Minor alternative share dest ch 11 (chord-disjoint, differing density).
        std::vector<Note> maj, mino, mel;
        for (uint32_t i = 0; i < 16; ++i) maj.push_back({i * 120, i * 120 + 100, static_cast<uint8_t>(60 + (i % 3) * 4), 90});   // C E G# ...
        mino.push_back({0, 400, 63, 80});                                                                                         // one Eb note
        for (uint32_t i = 0; i < 4; ++i) mel.push_back({i * 480, i * 480 + 400, static_cast<uint8_t>(72 + i), 85});
        CasmOpts majC; majC.dest = 11; majC.chord = kMaskMajor;
        CasmOpts minC; minC.dest = 11; minC.chord = kMaskMinor;
        CasmOpts allC; allC.dest = 12;
        const auto st = style("P71_M1", {
            sec(SectionType::Intro1, "Intro A", 1, {mk(12, "Mel", TrackRole::Phrase1, 0, 0, 73, allC, mel)}),
            sec(SectionType::Main1, "Main A", 1, {mk(11, "PnMaj", TrackRole::Chord, 0, 0, 0, majC, maj),
                                                  mk(13, "PnMin", TrackRole::Chord, 0, 0, 0, minC, mino)})});
        const auto raw = fingerprintSource(st);
        const auto cv1 = fingerprintSourceConditioned(st, 1);
        const auto cv2 = fingerprintSourceConditioned(st, 2);
        TEST("M1: unconditioned source mixes both alternatives (17 notes) and is kept as a separate diagnostic",
             raw.size() == 2 && raw[1].note_count == 17);
        TEST("M1: CV1-matched source selects only the Major alternative and reports what it set aside",
             cv1[1].note_count == 16 && cv1[1].tracks_total == 2 && cv1[1].tracks_selected == 1 &&
             cv1[1].tracks_excluded_by_mask == 1 && cv1[1].cv_index == 1);
        TEST("M1: CV2-matched source selects only the Minor alternative (CV2 vs CV2, not all-track)",
             cv2[1].note_count == 1 && cv2[1].tracks_selected == 1 && cv2[1].cv_index == 2);
        TEST("M1: chord-disjoint alternatives on one destination are reported as a mask conflict, never dropped silently",
             cv1[1].channel_mask_conflicts == 1 && cv1[1].tracks_mask_absent == 0);
        TEST("M1: unaffected melodic Intro (all-chord mask) is identical raw vs CV1-matched",
             raw[0].note_count == cv1[0].note_count && fingerprintSimilarity(raw[0], cv1[0]) > 0.9999);

        MapOptions opt = MapOptions::quality();
        opt.ppqn = 480;
        const auto res = mapToKorg(st, opt);
        const auto outFp = fingerprintKorgStyle(res.style);
        const SectionFingerprint* outMain = nullptr;
        for (const auto& f : outFp) if (f.base == "v1") outMain = &f;
        const double dRaw = outMain ? fingerprintSimilarity(raw[1], *outMain) : 0.0;
        const double dMatched = outMain ? fingerprintSimilarity(cv1[1], *outMain) : 0.0;
        TEST("M1: matched-condition density component is closer to the CV1 output than the unconditioned one",
             res.ok && outMain && fingerprintComponents(cv1[1], *outMain).density >= fingerprintComponents(raw[1], *outMain).density &&
             dMatched >= dRaw);
        const auto comp = fingerprintComponents(cv1[1], *outMain);
        TEST("M1: all five weighted components are reported and sum to the total",
             std::abs(comp.onset + comp.low_onset + comp.pitch_class + comp.density + comp.channel_count - comp.total) < 1e-12 &&
             comp.total == fingerprintSimilarity(cv1[1], *outMain));

        GateInputs gi;
        gi.source = &st; gi.final_style = &res.style; gi.report = &res.report;
        const auto gate = evaluateIndependentAcceptance(gi);
        TEST("M1: gate exposes the matched identity and the unconditioned diagnostic side by side",
             gate.source_identity_reference == "PARSED_SOURCE_UASF_CV1_MATCHED" && gate.source_identity >= gate.source_identity_unconditioned &&
             gate.source_identity_unconditioned > 0.0);
        const std::string gj = formatGateJson(gate);
        TEST("M1: gate JSON carries unconditionedDiagnostic",
             gj.find("unconditionedDiagnostic") != std::string::npos && gj.find("sectionPairs") != std::string::npos);
    }

    // ───────────────────────── M2: Mode 0 chord-mask CV split, lifecycle closure ─────────────────────────
    {
        const MapOptions ref = MapOptions::reference();
        TEST("M2: MODE_0_REFERENCE enables the CV split but keeps every creative adaptation off",
             ref.enable_cv_split && !ref.enable_source_chord_normalization && !ref.enable_drum_remap &&
             !ref.enable_mix_groove_normalization && ref.megavoice_mode == MegaVoiceMode::Preserve);

        // Two chord-disjoint source parts share Korg ch 12 and play the SAME pitches at the SAME ticks.
        std::vector<Note> same = {{0, 480, 60, 90}, {480, 960, 64, 90}, {960, 1440, 67, 90}};
        CasmOpts majC; majC.dest = 12; majC.chord = kMaskMajor;
        CasmOpts minC; minC.dest = 12; minC.chord = kMaskMinor;
        const auto st = style("P71_M2_SPLIT", {
            sec(SectionType::Intro2, "Intro B", 1, {mk(2, "PadMaj", TrackRole::Chord, 0, 0, 48, majC, same),
                                                    mk(11, "PadMin", TrackRole::Chord, 0, 0, 48, minC, same)})});
        MapOptions opt = MapOptions::reference();
        opt.ppqn = 480;
        const auto res = mapToKorg(st, opt);
        const bool haveCv1 = res.ok && findEl(res.style, "i2cv1"), haveCv2 = res.ok && findEl(res.style, "i2cv2");
        TEST("M2: Mode 0 lands chord-disjoint parts in distinct CVs (cv1 + cv2)", haveCv1 && haveCv2);
        TEST("M2: Mode 0 output has 0 stacked same-pitch NoteOns and KSV-010/KSV-018 PASS",
             res.ok && stackedOutputNoteOns(res.style) == 0 && ksvStatus(res.style, "KSV-010") == "PASS" &&
             ksvStatus(res.style, "KSV-018") == "PASS");
        TEST("M2: all 6 source notes survive pitch/velocity-identical (no creative adaptation)",
             res.ok && res.report.fidelity_ledger.output_note_count >= 6 &&
             validateSourceRoundTrip(res.report.fidelity_ledger).conservation_ok);
        TEST("M2: raw-source diagnostics are captured separately from the target conversion",
             res.report.fidelity_ledger.raw_source_note_count == 6 && res.report.fidelity_ledger.raw_source_section_count == 1 &&
             res.report.fidelity_ledger.raw_source_track_count == 2 && res.report.fidelity_ledger.raw_source_same_pitch_overlaps == 0);
        const std::string lj = formatFidelityLedgerJson(res.report.fidelity_ledger);
        TEST("M2: ledger JSON states that converted.mid is not raw lossless source",
             lj.find("raw_source_diagnostics") != std::string::npos && lj.find("not raw lossless source bytes") != std::string::npos);

        // Staggered same-pitch retrigger on one track: prior note 0..960, retrigger at 480.
        CasmOpts one; one.dest = 12;
        const auto st2 = style("P71_M2_STAGGER", {
            sec(SectionType::Main1, "Main A", 1, {mk(2, "Pad", TrackRole::Chord, 0, 0, 48, one,
                                                     {{0, 960, 60, 90}, {480, 1440, 60, 80}, {1440, 1800, 62, 70}})})});
        const auto r2 = mapToKorg(st2, opt);
        TEST("M2: source really has the overlap (raw diagnostic = 1)", r2.report.fidelity_ledger.raw_source_same_pitch_overlaps == 1);
        const Element* v1 = r2.ok ? findEl(r2.style, "v1cv1") : nullptr;
        int on480 = 0, offAt480 = 0, ons = 0; uint8_t velFirst = 0, velSecond = 0;
        if (v1) for (const auto& e : v1->events) {
            if (e.status != (0x90u | 12) && e.status != (0x80u | 12)) continue;
            if (e.status == (0x90u | 12) && e.d2 > 0 && e.d1 == 60) { ++ons; if (e.tick == 0) velFirst = e.d2; if (e.tick == 480) { ++on480; velSecond = e.d2; } }
            if (e.status == (0x80u | 12) && e.d1 == 60 && e.tick == 480) ++offAt480;
        }
        TEST("M2: staggered retrigger keeps both NoteOns (pitch/vel/onset) and closes the prior note at the retrigger tick",
             ons == 2 && on480 == 1 && offAt480 == 1 && velFirst == 90 && velSecond == 80);
        TEST("M2: closure is ordered NoteOff-before-NoteOn at the retrigger tick (KSV-010 PASS, 0 stacked)",
             r2.ok && stackedOutputNoteOns(r2.style) == 0 && ksvStatus(r2.style, "KSV-010") == "PASS");
        TEST("M2: ledger records mandatory_target_adapted reason same_pitch_lifecycle_retrigger_close with exact conservation",
             r2.report.fidelity_ledger.adaptation_reasons.count("same_pitch_lifecycle_retrigger_close") == 1 &&
             r2.report.fidelity_ledger.adaptation_reasons.at("same_pitch_lifecycle_retrigger_close") == 1 &&
             r2.report.fidelity_ledger.same_pitch_retrigger_closures == 1 &&
             validateSourceRoundTrip(r2.report.fidelity_ledger).conservation_ok &&
             validateSourceRoundTrip(r2.report.fidelity_ledger).unaccounted_silent_drops == 0);

        // Equal-tick same-channel same-pitch duplicate: unrepresentable, diagnosed, validator unchanged.
        const auto st3 = style("P71_M2_SAMETICK", {
            sec(SectionType::Main1, "Main A", 1, {mk(2, "Pad", TrackRole::Chord, 0, 0, 48, one,
                                                     {{0, 480, 60, 90}, {0, 960, 60, 90}})})});
        const auto r3 = mapToKorg(st3, opt);
        bool diag = false;
        for (const auto& d : r3.report.quality_diagnostics) if (d == "STYLE_QUAL_UNREPRESENTABLE_SAME_TICK_OVERLAP") diag = true;
        TEST("M2: equal-tick same-pitch duplicate is explicitly diagnosed as unrepresentable_same_tick_overlap",
             r3.ok && diag && r3.report.fidelity_ledger.unrepresentable_same_tick_overlaps == 1 &&
             r3.report.fidelity_ledger.same_pitch_retrigger_closures == 0);
        TEST("M2: the unchanged validator still rejects the unrepresentable duplicate (KSV-010 not weakened)",
             stackedOutputNoteOns(r3.style) == 1 && ksvStatus(r3.style, "KSV-010") != "PASS");

        // Helper-level: triple overlap closes both priors.
        std::vector<NoteSpan> trip = {{0, 1000, 60, 90}, {100, 600, 60, 90}, {200, 700, 60, 90}};
        const auto cs = closeSamePitchRetriggers(trip);
        TEST("M2: triple overlap closes both prior spans at the next onset",
             cs.closed == 2 && trip[0].off_tick == 100 && trip[1].off_tick == 200 && trip[2].off_tick == 700);
    }

    // ───────────────────────── M3: generic -> explicit name upgrade, guarded tuple propagation ─────────────────────────
    {
        CasmOpts strC; strC.dest = 14; strC.ntr = 1; strC.ntt = 2;
        std::vector<Note> n5 = {{0, 960, 72, 80}, {960, 1920, 76, 80}};
        auto setup5 = mk(5, "Channel 5", TrackRole::Chord, 8, 0, 49, strC, {});          // Intro A: setup only, synthesized name
        auto intro2 = mk(5, "Str", TrackRole::Chord, 8, 0, 49, strC, n5);                // Intro B: explicit CASM name with notes
        auto donor1 = mk(14, "Str", TrackRole::Chord, 8, 0, 49, strC, n5);
        auto donor2 = mk(14, "Str", TrackRole::Chord, 8, 0, 49, strC, n5);
        const auto st = style("P71_M3_LATCH", {
            sec(SectionType::Intro1, "Intro A", 1, {setup5, donor1}),
            sec(SectionType::Intro2, "Intro B", 1, {intro2, donor2})});
        const auto profs = profileStyleTracks(st);
        const TrackTimbreProfile* p5 = nullptr; const TrackTimbreProfile* p14 = nullptr;
        for (const auto& p : profs) { if (p.src_ch == 5) p5 = &p; if (p.src_ch == 14) p14 = &p; }
        TEST("M3: a generic 'Channel 5' latch is upgraded to explicit 'Str' (profileStyleTracks)",
             p5 && p14 && p5->inferred.family == TimbreFamily::Strings && p5->confidence >= 72 && p5->confidence <= 84 &&
             p5->evidence.verification == VerificationStatus::SemanticCorroborated &&
             p5->evidence.catalog_family == TimbreFamily::Unknown);
        const auto res = mapToKorg(st, MapOptions::quality());
        std::string fam5;
        for (const auto& t : res.report.tracks) if (t.src_ch == 5) fam5 = t.family;
        TEST("M3: the production accumulator (genos_to_korg) upgrades the same latch (Strings, not Unidentified)",
             res.ok && fam5 == "Strings");

        // no regression: explicit first name stays; both accumulators.
        auto a = mk(12, "60sCl", TrackRole::Chord, 0, 0, 27, strC, n5);
        auto b = mk(12, "DsGt 1", TrackRole::Chord, 0, 0, 27, strC, n5);
        const auto stB = style("P71_M3_EXPLICIT_FIRST", {sec(SectionType::Intro1, "Intro A", 1, {a}), sec(SectionType::Intro2, "Intro B", 1, {b})});
        const auto pb = profileStyleTracks(stB);
        const auto pbRef = profileTrackTimbre(0, 0, 27, "60sCl", TrackRole::Chord, {}, {}, 12, 12, {});
        TEST("M3: an explicit first name is never replaced by a later explicit name (same rationale as the first-name profile)",
             pb.size() == 1 && pb[0].rationale == pbRef.rationale);
        TEST("M3: isGenericYamahaTrackName covers synthesized fallbacks and rejects real names",
             isGenericYamahaTrackName("") && isGenericYamahaTrackName("Channel 5") && isGenericYamahaTrackName("Track 3") &&
             isGenericYamahaTrackName("Ch 2") && !isGenericYamahaTrackName("Str") && !isGenericYamahaTrackName("DsGt 5th"));

        // guarded same-tuple propagation (second line)
        std::map<uint8_t, bool> expl = {{5, false}, {14, true}, {9, true}, {6, false}};
        auto donor = prof(14, TimbreFamily::Strings, 8, 0, 49, 84, VerificationStatus::SemanticCorroborated);
        auto recip = prof(5, TimbreFamily::Unknown, 8, 0, 49, 0, VerificationStatus::UnknownUnverified);
        {
            std::vector<TrackTimbreProfile> v = {recip, donor};
            const auto d = propagateSameTupleIdentity(v, expl);
            TEST("M3: same-tuple propagation happy path (Strings, conf 78, SemanticCorroborated, never ExactCatalog)",
                 d.size() == 1 && d[0].code == "same_tuple_propagated" && v[0].inferred.family == TimbreFamily::Strings &&
                 v[0].confidence == 78 && v[0].evidence.propagated_from_src == 14 && v[0].confidence < donor.confidence &&
                 v[0].rationale.rfind("same-tuple-propagated", 0) == 0 &&
                 matcher_detail::determineSameFamilyMatchClass(v[0]) == MatchClass::VerifiedSemanticFamily);
        }
        {
            auto donor2b = prof(9, TimbreFamily::AcousticGuitar, 8, 0, 49, 80, VerificationStatus::SemanticCorroborated);
            std::vector<TrackTimbreProfile> v = {recip, donor, donor2b};
            const auto d = propagateSameTupleIdentity(v, expl);
            TEST("M3: conflicting donors abstain and emit tuple_label_conflict",
                 d.size() == 1 && d[0].code == "tuple_label_conflict" && v[0].confidence == 0 && v[0].inferred.family == TimbreFamily::Unknown);
            std::vector<TrackTimbreProfile> w = {donor2b, donor, recip};   // order independent
            const auto d2 = propagateSameTupleIdentity(w, expl);
            TEST("M3: conflict abstention is independent of channel order", d2.size() == 1 && d2[0].code == "tuple_label_conflict" && w[2].confidence == 0);
        }
        {
            std::map<uint8_t, bool> e2 = expl; e2[5] = true;   // recipient has an explicit label
            std::vector<TrackTimbreProfile> v = {recip, donor};
            const auto d = propagateSameTupleIdentity(v, e2);
            TEST("M3: an explicit non-generic label is never overridden", d.empty() && v[0].confidence == 0);
        }
        {
            auto drumR = recip; drumR.korg_ch = 9;
            auto keyswitch = recip; keyswitch.pitch_median = 110; keyswitch.max_polyphony = 1; keyswitch.mean_duration_beats = 0.24;
            auto bassR = recip; bassR.pitch_median = 36; bassR.max_polyphony = 1;
            auto fxR = recip; fxR.evidence.is_fx_only_track = true;
            auto emptyR = recip; emptyR.note_count = 0;
            auto midStream = recip; midStream.element_yamaha_voices[SectionType::Main1] = {8, 2, 3};
            std::vector<TrackTimbreProfile> v = {drumR, donor};
            std::vector<TrackTimbreProfile> k = {keyswitch, donor}, b = {bassR, donor}, f = {fxR, donor}, e = {emptyR, donor}, m = {midStream, donor};
            propagateSameTupleIdentity(v, expl); propagateSameTupleIdentity(k, expl); propagateSameTupleIdentity(b, expl);
            propagateSameTupleIdentity(f, expl); propagateSameTupleIdentity(e, expl); propagateSameTupleIdentity(m, expl);
            TEST("M3: context contradictions (drum, key-switch register, bass-vs-non-bass, FX, empty, mid-stream tuple) all abstain",
                 v[0].confidence == 0 && k[0].confidence == 0 && b[0].confidence == 0 && f[0].confidence == 0 &&
                 e[0].confidence == 0 && m[0].confidence == 0);
            auto fxDonor = donor; fxDonor.evidence.is_fx_only_track = true;
            auto lowDonor = donor; lowDonor.confidence = 60;
            std::vector<TrackTimbreProfile> x = {recip, fxDonor}, y = {recip, lowDonor};
            propagateSameTupleIdentity(x, expl); propagateSameTupleIdentity(y, expl);
            TEST("M3: an FX or low-confidence donor never propagates", x[0].confidence == 0 && y[0].confidence == 0);
        }
        {
            // MegaVoice FX trigger channels stay unresolved even though their tuple equals a playable guitar's tuple.
            CasmOpts gC; gC.dest = 11; gC.ntr = 2;
            std::vector<Note> fxn = {{0, 120, 108, 80}, {480, 600, 110, 80}, {960, 1080, 106, 80}};
            std::vector<Note> gtn;
            for (uint32_t i = 0; i < 8; ++i) gtn.push_back({i * 240, i * 240 + 200, 52, 80}), gtn.push_back({i * 240, i * 240 + 200, 55, 80}), gtn.push_back({i * 240, i * 240 + 200, 59, 80});
            const auto stF = style("P71_M3_FX", {sec(SectionType::Main1, "Main A", 2, {
                mk(7, "StGt FX", TrackRole::Chord, 8, 0, 1, gC, fxn), mk(11, "StGt", TrackRole::Chord, 8, 0, 1, gC, gtn)})});
            const auto pf = profileStyleTracks(stF);
            bool ok = pf.size() == 2;
            for (const auto& p : pf) if (p.src_ch == 7) ok = ok && p.evidence.is_fx_only_track && p.rationale.find("same-tuple-propagated") == std::string::npos;
            TEST("M3: MegaVoice FX trigger stays is_fx_only_track with no propagated identity", ok);
            const auto rf = mapToKorg(stF, MapOptions::quality());
            std::string fxTarget = "?";
            for (const auto& t : rf.report.tracks) if (t.src_ch == 7) fxTarget = t.target;
            TEST("M3: no Korg bank/program is invented for the FX trigger channel", rf.ok && fxTarget.find("MSB ") == std::string::npos);   // "UNRESOLVED" or "not exported", never a bank/program
        }
    }

    // ───────────────────────── M4: per-source-owner controller recovery ─────────────────────────
    {
        // ch 15 owns Korg ch 15 in Main A / Main C with SInt-style CC11=60; ch 4 (dest 15) owns it only in Main B with
        // CC7=45 and NO CC11 (MIDI default 127). Section-disjoint owners share one target channel.
        CasmOpts c15; c15.dest = 15; c15.ntr = 1; c15.ntt = 2;
        CasmOpts c4; c4.dest = 15; c4.ntr = 0; c4.ntt = 2;
        std::vector<Note> pad;
        for (uint32_t i = 0; i < 4; ++i) pad.push_back({i * 480, i * 480 + 440, static_cast<uint8_t>(60 + i), 100});
        const auto st = style("P71_M4_OWNER", {
            sec(SectionType::Main1, "Main A", 1, {mk(15, "HaPad", TrackRole::Chord, 0, 0, 89, c15, pad, {{0, 7, 100}, {0, 11, 60}})}),
            sec(SectionType::Main2, "Main B", 1, {mk(4, "AnPad RT", TrackRole::Chord, 0, 0, 89, c4, pad, {{0, 7, 45}})}),
            sec(SectionType::Main3, "Main C", 1, {mk(15, "HaPad", TrackRole::Chord, 0, 0, 89, c15, pad, {{0, 7, 100}, {0, 11, 60}})})});
        for (const char* label : {"reference", "faithful"}) {
            MapOptions opt = std::string(label) == "reference" ? MapOptions::reference() : MapOptions::quality();
            opt.ppqn = 480;
            const auto res = mapToKorg(st, opt);
            const Element* a = res.ok ? findEl(res.style, "v1cv1") : nullptr;
            const Element* b = res.ok ? findEl(res.style, "v2cv1") : nullptr;
            const bool ok = a && b && ccAtTick0(*b, 15, 7) == 45 && ccAtTick0(*b, 15, 11) == 127 && ccAtTick0(*a, 15, 11) == 60;
            std::string m = std::string("M4: ") + label + ": the Main B pad owner keeps its own CC7=45/CC11=127; the other owner's CC11=60 does not leak";
            TEST(m.c_str(), ok);
            if (std::string(label) == "reference") {
                std::string n = "M4: reference: all 4 modeled pad notes in v2cv1 survive with 45/127 at their onset";
                int notes = 0;
                if (b) for (const auto& e : b->events) if ((e.status & 0xF0u) == 0x90u && e.d2 > 0) ++notes;
                TEST(n.c_str(), notes == 4);
            }
        }
        // genuine in-section fade to CC11=0 is preserved in faithful mode, with the gain-lift path active (quiet notes).
        CasmOpts c; c.dest = 13;
        std::vector<Note> quiet;
        for (uint32_t i = 0; i < 4; ++i) quiet.push_back({i * 480, i * 480 + 440, static_cast<uint8_t>(60 + i), 20});
        const auto stF = style("P71_M4_FADE", {sec(SectionType::Main1, "Main A", 1, {mk(13, "Pad", TrackRole::Chord, 0, 0, 89, c, quiet,
                                                  {{0, 7, 40}, {0, 11, 127}, {960, 11, 64}, {1440, 11, 0}})})});
        for (bool ref : {true, false}) {
            MapOptions opt = ref ? MapOptions::reference() : MapOptions::quality();
            opt.ppqn = 480;
            const auto res = mapToKorg(stF, opt);
            const Element* el = res.ok ? findEl(res.style, "v1cv1") : nullptr;
            int zeros = 0, ones = 0;
            if (el) for (const auto& e : el->events)
                if ((e.status & 0xF0u) == 0xB0u && (e.status & 0x0F) == 13 && e.d1 == 11 && e.tick > 0) { if (e.d2 == 0) ++zeros; if (e.d2 == 1) ++ones; }
            std::string m = std::string("M4: ") + (ref ? "reference" : "faithful") + ": an authored in-section CC11=0 fade endpoint is preserved (not clamped to 1)";
            TEST(m.c_str(), el && zeros >= 1 && ones == 0);
        }
    }

    // ───────────────────────── M5: NTT-aware compatibility + blocking-reason diagnostics ─────────────────────────
    {
        CasmTrackView a{}, b{};
        a.has_casm = b.has_casm = true;
        a.ntr = b.ntr = 0; a.ntt = 3; b.ntt = 4; a.ntt_bass = true; b.ntt_bass = false;
        TEST("M5: areNtrNttCompatible rejects NTT 3+bass vs NTT 4", !allocator_detail::areNtrNttCompatible(a, b));
        b.ntt_bass = true;
        TEST("M5: areNtrNttCompatible rejects differing NTT table values even with the same bass bit", !allocator_detail::areNtrNttCompatible(a, b));
        b.ntt = 3;
        TEST("M5: areNtrNttCompatible still accepts identical NTT behaviour", allocator_detail::areNtrNttCompatible(a, b));

        // Main D shape: 5 occupied Acc slots, DsGt 5th (NTT 4) collides with DsGt 1 (NTT 3 + bass) on dest 12.
        CasmOpts ds1; ds1.dest = 12; ds1.ntt = 3; ds1.bass = true; ds1.note_low = 40; ds1.rtr = 2;
        CasmOpts ds5; ds5.dest = 12; ds5.ntt = 4; ds5.note_low = 45; ds5.rtr = 1;
        CasmOpts o11; o11.dest = 11; CasmOpts o13; o13.dest = 13; CasmOpts o14; o14.dest = 14; CasmOpts o15; o15.dest = 15;
        const std::vector<Note> sus = {{0, 1900, 52, 80}};
        const auto st = style("P71_M5", {sec(SectionType::Main4, "Main D", 1, {
            mk(11, "StGt", TrackRole::Chord, 8, 0, 1, o11, sus),
            mk(12, "DsGt 1", TrackRole::Chord, 8, 0, 5, ds1, sus),
            mk(3, "DsGt 5th", TrackRole::Chord, 8, 0, 5, ds5, {{0, 1900, 55, 80}}),
            mk(13, "AnPad", TrackRole::Chord, 8, 0, 89, o13, sus),
            mk(14, "Str", TrackRole::Chord, 8, 0, 49, o14, sus),
            mk(15, "HaPad", TrackRole::Chord, 8, 0, 90, o15, sus)})});
        const auto res = mapToKorg(st, MapOptions::quality());
        TEST("M5: the incompatible 5th-guitar part is refused (no merge) and recorded as exactly one compromise, 0 silent drops",
             res.ok && res.report.allocation_compromises.size() == 1 && res.report.allocation_compromises[0].src_ch == 3 &&
             validateSourceRoundTrip(res.report.fidelity_ledger).unaccounted_silent_drops == 0);
        if (!res.report.allocation_compromises.empty()) {
            const auto& c = res.report.allocation_compromises[0];
            TEST("M5: compromise names its blocking reason, the occupant, and requires a review decision",
                 c.blocking_reason.rfind("korg_5_acc_capacity_exhausted_plus_", 0) == 0 && c.blocking_src_ch != 0xFF &&
                 c.review_decision_required && !c.manual_style_edit_note.empty() && !c.blocking_detail.empty());
            const std::string lj = formatFidelityLedgerJson(res.report.fidelity_ledger);
            TEST("M5: ledger JSON serializes blocking_reason, review_decision_required and the manual note",
                 lj.find("\"blocking_reason\": \"korg_5_acc_capacity_exhausted_plus_") != std::string::npos &&
                 lj.find("\"review_decision_required\": true") != std::string::npos && lj.find("manual_style_edit_note") != std::string::npos);
            const std::string rep = formatReport(res.report, res.style);
            TEST("M5: report.md text lists the compromise with its blocking reason and manual option",
                 rep.find("blocking_reason=korg_5_acc_capacity_exhausted_plus_") != std::string::npos && rep.find("Manual Pa5X Style Edit") != std::string::npos);
        }
        MapOptions so = MapOptions::quality();
        so.capture_style_edit_sheet = true;
        const auto rs = mapToKorg(st, so);
        TEST("M5/M7: style_edit_sheet.md carries the compromise, the 5-tier stamp and the manual import checklist",
             rs.report.style_edit_sheet_md.find("Tier 1: Valid MIDI") != std::string::npos &&
             rs.report.style_edit_sheet_md.find("Tier 2: Offline-Validated Korg SMF") != std::string::npos &&
             rs.report.style_edit_sheet_md.find("Tier 3–4: NOT_TESTED / P7-M9 HOLD") != std::string::npos &&
             rs.report.style_edit_sheet_md.find("Tier 5: Native Korg Style BLOCKED / Gate 4 HOLD") != std::string::npos &&
             rs.report.style_edit_sheet_md.find("Manual Pa5X Import Checklist") != std::string::npos &&
             rs.report.style_edit_sheet_md.find("Allocation compromises") != std::string::npos);

        // shape (b): one free slot -> reallocated, no compromise
        const auto stB = style("P71_M5_FREE", {sec(SectionType::Main4, "Main D", 1, {
            mk(11, "StGt", TrackRole::Chord, 8, 0, 1, o11, sus), mk(12, "DsGt 1", TrackRole::Chord, 8, 0, 5, ds1, sus),
            mk(3, "DsGt 5th", TrackRole::Chord, 8, 0, 5, ds5, {{0, 1900, 55, 80}})})});
        const auto rb = mapToKorg(stB, MapOptions::quality());
        TEST("M5: with a free Acc slot the part is reallocated and no compromise is recorded", rb.ok && rb.report.allocation_compromises.empty());
    }

    // ───────────────────────── Audit P2-1..P2-3 regressions ─────────────────────────
    {   // P2-1: Tier 1/2 derive from validator + gate, never printed ACHIEVED unconditionally
        MapOptions so = MapOptions::quality();
        so.capture_style_edit_sheet = true;
        const auto st = style("P71_P21_TIER", {sec(SectionType::Main1, "Main A", 1, {
            mk(11, "StGt", TrackRole::Chord, 8, 0, 1, CasmOpts{}, {{0, 960, 60, 80}})})});
        const std::string sheet = mapToKorg(st, so).report.style_edit_sheet_md;
        TEST("P2-1: before validation Tier 1/2 are NOT_EVALUATED, never ACHIEVED",
             sheet.find("`Tier 1: Valid MIDI` — NOT_EVALUATED") != std::string::npos &&
             sheet.find("`Tier 2: Offline-Validated Korg SMF` — NOT_EVALUATED") != std::string::npos &&
             sheet.find("ACHIEVED") == std::string::npos);
        Phase7BundleOutputs bad;
        bad.smf.verdict = "FAIL"; bad.smf.summary.fail_count = 1; bad.gate.verdict = "REJECT";
        const std::string failed = stampTierStatus(sheet, bad, true);
        TEST("P2-1: a FAILed SMF reports Tier 1 and Tier 2 NOT_ACHIEVED",
             failed.find("`Tier 1: Valid MIDI` — FAIL / NOT_ACHIEVED") != std::string::npos &&
             failed.find("`Tier 2: Offline-Validated Korg SMF` — FAIL / NOT_ACHIEVED") != std::string::npos &&
             failed.find("ACHIEVED offline") == std::string::npos);
        Phase7BundleOutputs good;
        good.smf.verdict = "PASS"; good.gate.verdict = "ACCEPT";
        const std::string ok = stampTierStatus(sheet, good, true);
        TEST("P2-1: a PASS validator + ACCEPT gate reports both tiers ACHIEVED offline",
             ok.find("`Tier 1: Valid MIDI` — ACHIEVED offline") != std::string::npos &&
             ok.find("`Tier 2: Offline-Validated Korg SMF` — ACHIEVED offline only") != std::string::npos);
        Phase7BundleOutputs rej;
        rej.smf.verdict = "PASS"; rej.gate.verdict = "REJECT";
        const std::string t2 = stampTierStatus(sheet, rej, true);
        TEST("P2-1: valid SMF but rejected gate => Tier 1 ACHIEVED, Tier 2 NOT_ACHIEVED",
             t2.find("`Tier 1: Valid MIDI` — ACHIEVED") != std::string::npos &&
             t2.find("`Tier 2: Offline-Validated Korg SMF` — FAIL / NOT_ACHIEVED") != std::string::npos);
        TEST("P2-1: no SMF evaluated => sheet stays NOT_EVALUATED", stampTierStatus(sheet, good, false) == sheet);
    }
    {   // P2-2: explicit Intro label is never overwritten by generic Main 'Channel N'
        CasmOpts strC; strC.dest = 14; strC.ntr = 1; strC.ntt = 2;
        std::vector<Note> n5 = {{0, 960, 72, 80}};
        const auto st = style("P71_P22_NAME", {
            sec(SectionType::Intro1, "Intro A", 1, {mk(5, "Str", TrackRole::Chord, 8, 0, 49, strC, {})}),
            sec(SectionType::Main1, "Main A", 1, {mk(5, "Channel 5", TrackRole::Chord, 8, 0, 49, strC, n5)})});
        const auto res = mapToKorg(st, MapOptions::quality());
        std::string nm;
        for (const auto& t : res.report.tracks) if (t.src_ch == 5) nm = t.name;
        TEST("P2-2: explicit Intro name 'Str' survives a generic Main 'Channel 5'", res.ok && nm == "Str");
    }
    {   // P2-3: [NoteOn, CC7, NoteOn, CC11] at one tick affects both onsets
        TrackDefinition tr = mk(11, "StGt", TrackRole::Chord, 8, 0, 1, CasmOpts{}, {});
        tr.events.push_back({MidiEventType::NoteOn, 11, 60, 80, 0});
        tr.events.push_back({MidiEventType::ControlChange, 11, 7, 90, 0});
        tr.events.push_back({MidiEventType::NoteOn, 11, 64, 80, 0});
        tr.events.push_back({MidiEventType::ControlChange, 11, 11, 100, 0});
        tr.events.push_back({MidiEventType::NoteOff, 11, 60, 0, 960});
        tr.events.push_back({MidiEventType::NoteOff, 11, 64, 0, 960});
        const auto res = mapToKorg(style("P71_P23_ONSETS", {sec(SectionType::Main1, "Main A", 1, {tr})}), MapOptions::quality());
        TEST("P2-3: [NoteOn,CC7,NoteOn,CC11] at one tick counts 2 affected onsets",
             res.ok && res.report.fidelity_ledger.raw_source_same_tick_cc_after_noteon_notes == 2);
    }

    std::printf("\n%d passed, %d failed\n", passes, failures);
    return failures == 0 ? 0 : 1;
}
