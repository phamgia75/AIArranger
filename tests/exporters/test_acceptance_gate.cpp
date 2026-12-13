// Unit tests for Phase 3 P3-M7 Proposed Production Acceptance Gate (acceptance_gate.h).
// Covers all 5 grades (A, B, C, D, U), strict offline-only epistemic boundary,
// strict fail-closed JSON listening record ingestion, JSON control-char escaping,
// and NaN/Inf/bounds safety.

#include "exporters/korg/acceptance_gate.h"
#include "exporters/korg/genos_to_korg.h"
#include "exporters/korg/independent_acceptance_gate.h"
#include "exporters/korg/pa5x_smf_validator.h"
#include "exporters/korg/section_fingerprint.h"
#include "exporters/korg/sff1_route.h"
#include "importers/sff1/sff1_mapper.h"
#include "importers/sff1/sff1_reader.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <string>
#include <tuple>
#include <vector>

using namespace ai_arranger::exporters::korg;
using namespace ai_arranger::exporters::korg::quality;

static int passes = 0;
static int failures = 0;

#define TEST(name, expr)                                                       \
    do {                                                                       \
        if (!(expr)) {                                                         \
            std::fprintf(stderr, "  FAIL: %s\n", (name));                      \
            ++failures;                                                        \
        } else {                                                               \
            std::printf("  PASS: %s\n", (name));                               \
            ++passes;                                                          \
        }                                                                      \
    } while (0)

static OfflineAcceptanceEvidence makeCleanOffline() {
    OfflineAcceptanceEvidence ev{};
    ev.style_name = "SYNTH_POP_SFF2.sty";
    ev.has_fatal_conversion_error = false;
    ev.hard_invariant_violations = 0;
    ev.unresolved_critical_sounds = 0;
    ev.unresolved_total_sounds = 0;
    ev.has_analyzer_summary = true;
    ev.overall_musical_score = 94.25;
    return ev;
}

static HumanListeningRecord makeVerifiedListening(int rating, uint32_t crit = 0, uint32_t minor = 0) {
    HumanListeningRecord rec{};
    rec.present = true;
    rec.evaluator_id = "musician-01";
    rec.overall_rating_1_to_5 = rating;
    rec.critical_defect_count = crit;
    rec.minor_defect_count = minor;
    rec.hardware_verified = true;
    rec.hardware_model = "Korg Pa5X";
    rec.reference_type = "Genos_Direct_AB";
    rec.required_sections_verified = true;
    rec.required_chords_verified = true;
    return rec;
}

int main() {
    std::printf("Test: Phase 3 P3-M7 Proposed Acceptance Gate (Grade A/B/C/D/U)\n");

    // 1. Offline PASS alone MUST ALWAYS yield Grade U (NEVER Grade A or B)
    {
        const auto ev = makeCleanOffline();
        const auto rep = evaluateAcceptanceGate(ev);
        TEST("offline PASS alone yields Grade U (Unverified)",
             rep.grade == AcceptanceGrade::U &&
             rep.grade_code == "U" &&
             rep.grade_label == "Unverified" &&
             rep.criteria_status == "PROPOSED_ACCEPTANCE_CRITERIA" &&
             !rep.hardware_verified &&
             rep.l3_status == "NOT_TESTED" &&
             rep.independent_from_frozen_q1);

        // Even with a 5/5 listening record, hardware_verified=false MUST stay Grade U!
        auto unhw = makeVerifiedListening(5, 0, 0);
        unhw.hardware_verified = false;
        const auto rep2 = evaluateAcceptanceGate(ev, unhw);
        TEST("listening 5/5 with hardwareVerified=false still yields Grade U (never Grade A)",
             rep2.grade == AcceptanceGrade::U && !rep2.hardware_verified && rep2.l3_status == "NOT_TESTED");
    }

    // 2. Grade A (Performance Ready): requires hardware_verified + rating >= 4 + 0 defects + 0 unresolved
    {
        const auto ev = makeCleanOffline();
        const auto rep4 = evaluateAcceptanceGate(ev, makeVerifiedListening(4, 0, 0));
        TEST("hardware-verified rating 4/5 with 0 defects & 0 unresolved yields Grade A",
             rep4.grade == AcceptanceGrade::A &&
             rep4.grade_code == "A" &&
             rep4.grade_label == "Performance Ready" &&
             rep4.hardware_verified &&
             rep4.l3_status == "VERIFIED");

        const auto rep5 = evaluateAcceptanceGate(ev, makeVerifiedListening(5, 0, 0));
        TEST("hardware-verified rating 5/5 with 0 defects yields Grade A",
             rep5.grade == AcceptanceGrade::A && rep5.hardware_verified);
    }

    // 3. Grade B (Usable With Minor Refinement)
    {
        const auto ev = makeCleanOffline();
        const auto rep3 = evaluateAcceptanceGate(ev, makeVerifiedListening(3, 0, 0));
        TEST("hardware-verified rating 3/5 (no major correction) yields Grade B",
             rep3.grade == AcceptanceGrade::B && rep3.grade_code == "B");

        const auto repMinor = evaluateAcceptanceGate(ev, makeVerifiedListening(4, 0, 2));
        TEST("hardware-verified rating 4/5 with minor_defect_count=2 yields Grade B",
             repMinor.grade == AcceptanceGrade::B);

        auto evNonCrit = makeCleanOffline();
        evNonCrit.unresolved_total_sounds = 1;
        evNonCrit.unresolved_critical_sounds = 0;
        const auto repNonCrit = evaluateAcceptanceGate(evNonCrit, makeVerifiedListening(5, 0, 0));
        TEST("hardware-verified rating 5/5 with 1 non-critical unresolved sound yields Grade B",
             repNonCrit.grade == AcceptanceGrade::B);

        auto missingChords = makeVerifiedListening(5, 0, 0);
        missingChords.required_chords_verified = false;
        const auto repChords = evaluateAcceptanceGate(ev, missingChords);
        TEST("hardware-verified rating 5/5 with required_chords_verified=false yields Grade B",
             repChords.grade == AcceptanceGrade::B);
    }

    // 4. Grade C (Manual Correction Required)
    {
        auto evUnresCrit = makeCleanOffline();
        evUnresCrit.unresolved_critical_sounds = 1;
        evUnresCrit.unresolved_total_sounds = 2;
        const auto repUnresOffline = evaluateAcceptanceGate(evUnresCrit);
        TEST("unresolved critical sound (offline) yields Grade C",
             repUnresOffline.grade == AcceptanceGrade::C && !repUnresOffline.hardware_verified);

        const auto repUnresHw = evaluateAcceptanceGate(evUnresCrit, makeVerifiedListening(5, 0, 0));
        TEST("unresolved critical sound blocks Grade A even with 5/5 listening -> Grade C",
             repUnresHw.grade == AcceptanceGrade::C);

        const auto ev = makeCleanOffline();
        const auto repR2 = evaluateAcceptanceGate(ev, makeVerifiedListening(2, 0, 0));
        TEST("listening rating 2/5 yields Grade C",
             repR2.grade == AcceptanceGrade::C);

        auto r3Major = makeVerifiedListening(3, 0, 1);
        r3Major.major_correction_needed = true;
        const auto repR3Major = evaluateAcceptanceGate(ev, r3Major);
        TEST("listening rating 3/5 with majorCorrectionNeeded=true yields Grade C",
             repR3Major.grade == AcceptanceGrade::C);
    }

    // 5. Grade D (Rejected)
    {
        auto evFatal = makeCleanOffline();
        evFatal.has_fatal_conversion_error = true;
        evFatal.fatal_error_message = "corrupt SMF header";
        TEST("fatal conversion error yields Grade D",
             evaluateAcceptanceGate(evFatal).grade == AcceptanceGrade::D);

        auto evHard = makeCleanOffline();
        evHard.hard_invariant_violations = 1;
        TEST("hard_invariant_violations > 0 yields Grade D (even with 5/5 HW listening)",
             evaluateAcceptanceGate(evHard, makeVerifiedListening(5, 0, 0)).grade == AcceptanceGrade::D);

        const auto ev = makeCleanOffline();
        TEST("listening rating 1/5 yields Grade D",
             evaluateAcceptanceGate(ev, makeVerifiedListening(1, 0, 0)).grade == AcceptanceGrade::D);

        TEST("listening critical_defect_count > 0 yields Grade D even if rating == 4",
             evaluateAcceptanceGate(ev, makeVerifiedListening(4, 1, 0)).grade == AcceptanceGrade::D);
    }

    // 6. Strict HumanListeningRecord JSON parser (valid + fail-closed malformed/out-of-range)
    {
        const std::string validJson = R"({
            "schema": "aiarranger-human-listening-record/1",
            "evaluatorId": "musician-01",
            "overallRating": 4,
            "perDimensionRatings": [5, 4, 4, 4, 5, null, 4, 4, 5, 4, 4, 5],
            "criticalDefectCount": 0,
            "minorDefectCount": 0,
            "hardwareVerified": true,
            "hardwareModel": "Korg Pa5X 76",
            "referenceType": "Genos_Direct_AB",
            "notes": "Clean guitar strums & \"tight\" bass\\drum groove\nline2"
        })";
        const auto p = parseHumanListeningRecordJson(validJson);
        TEST("valid listening JSON parses cleanly with all fields",
             p.ok && p.record.present && p.record.evaluator_id == "musician-01" &&
             p.record.overall_rating_1_to_5 == 4 && p.record.hardware_verified &&
             p.record.hardware_model == "Korg Pa5X 76" &&
             p.record.per_dimension_present[0] && p.record.per_dimension_ratings[0] == 5 &&
             !p.record.per_dimension_present[5] && p.record.per_dimension_ratings[5] == 0);

        const auto pObjDims = parseHumanListeningRecordJson(R"({
            "evaluator_id": "musician-02",
            "overall_rating_1_to_5": 3,
            "per_dimension_ratings": {"D01": 4, "D12_mix_balance_effects": 3},
            "hardware_verified": false
        })");
        TEST("snake_case aliases & object per_dimension_ratings parse cleanly",
             pObjDims.ok && pObjDims.record.overall_rating_1_to_5 == 3 &&
             pObjDims.record.per_dimension_present[0] && pObjDims.record.per_dimension_ratings[0] == 4 &&
             pObjDims.record.per_dimension_present[11] && pObjDims.record.per_dimension_ratings[11] == 3);

        TEST("rejects empty JSON", !parseHumanListeningRecordJson("").ok);
        TEST("rejects empty object {}", !parseHumanListeningRecordJson("{}").ok);
        TEST("rejects missing overallRating",
             !parseHumanListeningRecordJson(R"({"evaluatorId":"m1"})").ok);
        TEST("rejects out-of-range overallRating 0",
             !parseHumanListeningRecordJson(R"({"evaluatorId":"m1","overallRating":0})").ok);
        TEST("rejects out-of-range overallRating 6",
             !parseHumanListeningRecordJson(R"({"evaluatorId":"m1","overallRating":6})").ok);
        TEST("rejects floating-point overallRating 4.5",
             !parseHumanListeningRecordJson(R"({"evaluatorId":"m1","overallRating":4.5})").ok);
        TEST("rejects negative criticalDefectCount",
             !parseHumanListeningRecordJson(R"({"evaluatorId":"m1","overallRating":4,"criticalDefectCount":-1})").ok);
        TEST("rejects hardwareVerified=true without hardwareModel",
             !parseHumanListeningRecordJson(R"({"evaluatorId":"m1","overallRating":4,"hardwareVerified":true})").ok);
        TEST("rejects wrong perDimensionRatings array length (11)",
             !parseHumanListeningRecordJson(R"({"evaluatorId":"m1","overallRating":4,"perDimensionRatings":[4,4,4,4,4,4,4,4,4,4,4]})").ok);
        TEST("rejects out-of-range perDimensionRatings value (6)",
             !parseHumanListeningRecordJson(R"({"evaluatorId":"m1","overallRating":4,"perDimensionRatings":[6,4,4,4,4,4,4,4,4,4,4,4]})").ok);
        TEST("rejects unknown field typo (fail-closed)",
             !parseHumanListeningRecordJson(R"({"evaluatorId":"m1","overallRating":4,"overalRating":5})").ok);
        TEST("rejects duplicate key",
             !parseHumanListeningRecordJson(R"({"evaluatorId":"m1","overallRating":4,"overall_rating_1_to_5":5})").ok);
        TEST("rejects trailing garbage",
             !parseHumanListeningRecordJson(R"({"evaluatorId":"m1","overallRating":4} trailing)").ok);
        TEST("rejects wrong schema",
             !parseHumanListeningRecordJson(R"({"schema":"wrong/99","evaluatorId":"m1","overallRating":4})").ok);

        const std::string tmpl = formatListeningRecordTemplateJson("TEST.sty", "Candidate B", "deadbeef");
        TEST("generated LISTENING_RECORD_TEMPLATE.json is rejected until is_template=false",
             !parseHumanListeningRecordJson(tmpl).ok &&
             tmpl.find("\"is_template\": true") != std::string::npos &&
             tmpl.find("\"candidate_label\": \"B_FAITHFUL\"") != std::string::npos &&
             tmpl.find("\"overall_rating_1_to_5\": null") != std::string::npos &&
             tmpl.find("\"per_dimension_ratings\": {") != std::string::npos);

        // P1-1: Full P3-M5 canonical TEMPLATE_LISTENING_RECORD.json schema (filled) parses cleanly in C++
        const std::string p3m5Record = R"({
            "schema": "aiarranger-human-listening-record/1",
            "is_template": false,
            "record_id": "REC_SYNTH_POP_01",
            "style_id": "SYNTH_POP_SFF2",
            "style_filename": "SYNTH_POP_SFF2.sty",
            "style_sha256": "abcdef0123456789",
            "genre": "Pop/Ballad",
            "source_class": "SYNTHETIC_CC0",
            "candidate_label": "B_FAITHFUL",
            "evaluator_id": "EVAL_01",
            "hardware_verified": true,
            "session_date": "2026-11-28",
            "blind_session": true,
            "listening_environment": "Korg Pa5X direct studio monitors",
            "analyzer_version": "phase2-m4-v1",
            "overall_rating_1_to_5": 5,
            "per_dimension_ratings": {
                "D01": 5, "D02": 5, "D03": null, "D04": 4,
                "D05": 5, "D06": 5, "D07": 4, "D08": 5,
                "D09": 5, "D10": 4, "D11": 5, "D12": 5
            },
            "critical_defect_count": 0,
            "minor_defect_count": 0,
            "defect_annotations": [
                {
                    "timestamp_sec": 12.5,
                    "section": "v1cv1",
                    "track": "Acc1",
                    "dimension": "D04",
                    "severity": "MINOR",
                    "note": "Checked cleanly"
                }
            ],
            "evaluator_comments": "Completed P3-M5 canonical listening record."
        })";
        const auto pP3m5 = parseHumanListeningRecordJson(p3m5Record);
        TEST("P1-1: completed P3-M5 schema JSON parses cleanly & populates hardware_model + notes",
             pP3m5.ok && pP3m5.record.present &&
             pP3m5.record.evaluator_id == "EVAL_01" &&
             pP3m5.record.overall_rating_1_to_5 == 5 &&
             pP3m5.record.hardware_verified &&
             pP3m5.record.hardware_model == "Korg Pa5X direct studio monitors" &&
             pP3m5.record.notes == "Completed P3-M5 canonical listening record." &&
             pP3m5.record.per_dimension_present[0] && pP3m5.record.per_dimension_ratings[0] == 5 &&
             !pP3m5.record.per_dimension_present[2]);

        TEST("P1-1: rejects conflicting camelCase + snake_case duplicate keys (is_template + templatePlaceholder)",
             !parseHumanListeningRecordJson(R"({"evaluator_id":"m1","overall_rating_1_to_5":4,"is_template":false,"templatePlaceholder":false})").ok);
        TEST("P1-1: rejects conflicting notes + evaluator_comments duplicate keys",
             !parseHumanListeningRecordJson(R"({"evaluator_id":"m1","overall_rating_1_to_5":4,"notes":"a","evaluator_comments":"b"})").ok);
        TEST("P1-1: rejects synthetic_self_test=true fail-closed",
             !parseHumanListeningRecordJson(R"({"evaluator_id":"m1","overall_rating_1_to_5":4,"synthetic_self_test":true})").ok);
        TEST("P1-1: rejects unfilled P3-M5 placeholder listening_environment when hardware_verified=true",
             !parseHumanListeningRecordJson(R"({"evaluator_id":"m1","overall_rating_1_to_5":4,"hardware_verified":true,"listening_environment":"REPLACE_WITH_ANONYMIZED_MONITORING_CHAIN"})").ok);

        // P2-1: Reject duplicate dimension keys inside perDimensionRatings / per_dimension_ratings object
        TEST("P2-1: rejects exact duplicate dimension key in per_dimension_ratings object",
             !parseHumanListeningRecordJson(R"({"evaluator_id":"m1","overall_rating_1_to_5":4,"per_dimension_ratings":{"D01":4,"D01":5}})").ok);
        TEST("P2-1: rejects aliased duplicate dimension key (D01 + D01_drum_perc_balance)",
             !parseHumanListeningRecordJson(R"({"evaluator_id":"m1","overall_rating_1_to_5":4,"per_dimension_ratings":{"D01":4,"D01_drum_perc_balance":5}})").ok);
    }

    // 7. JSON control-char escaping, Markdown formatting, and NaN/Inf/empty bounds safety
    {
        OfflineAcceptanceEvidence ev{};
        ev.style_name = "Bad\"Name\\With\tCtrl\x01\x1f.sty";
        ev.has_analyzer_summary = true;
        ev.overall_musical_score = std::numeric_limits<double>::quiet_NaN();
        ev.dimension_scores[0] = std::numeric_limits<double>::infinity();
        ev.dimension_scores[1] = -42.0;

        HumanListeningRecord rec = makeVerifiedListening(4, 0, 0);
        rec.notes = std::string("Quote:\" Backslash:\\ Tab:\t Ctrl:") + static_cast<char>(0x07) + " NL:\nEnd";

        const auto rep = evaluateAcceptanceGate(ev, rec);
        const std::string js = formatAcceptanceReportJson(rep);
        const std::string md = formatAcceptanceReportMd(rep);

        TEST("JSON escaping handles quotes, backslashes, tabs, newlines, and control chars < 0x20",
             js.find("\"criteriaStatus\": \"PROPOSED_ACCEPTANCE_CRITERIA\"") != std::string::npos &&
             js.find("\\\"Name\\\\With\\tCtrl\\u0001\\u001f.sty") != std::string::npos &&
             js.find("\\u0007") != std::string::npos &&
             js.find("NaN") == std::string::npos &&
             js.find("inf") == std::string::npos &&
             js.find("INF") == std::string::npos &&
             js.find("\"overallMusicalScore\": 0.00") != std::string::npos);

        TEST("Markdown report renders PROPOSED_ACCEPTANCE_CRITERIA and grade safely",
             md.find("PROPOSED_ACCEPTANCE_CRITERIA") != std::string::npos &&
             md.find("Grade A (Performance Ready)") != std::string::npos &&
             md.find("hardwareVerified: true") != std::string::npos);
    }

    // 8. buildOfflineAcceptanceEvidence classifies critical (drum/bass/acc1) vs non-critical (acc2..5/perc)
    {
        ConversionManifest m{};
        m.ok = true;
        TrackSoundResolution tDrum{}; tDrum.track_key = "drum"; tDrum.status = "EXACT";
        TrackSoundResolution tAcc1{}; tAcc1.track_key = "acc1"; tAcc1.status = "UNRESOLVED_LOW_CONFIDENCE";
        TrackSoundResolution tAcc4{}; tAcc4.track_key = "acc4"; tAcc4.status = "UNSUPPORTED";
        m.track_resolutions = {tDrum, tAcc1, tAcc4};

        const auto ev = buildOfflineAcceptanceEvidence("EXP15_LIKE.sty", m, nullptr, false, 0);
        TEST("buildOfflineAcceptanceEvidence counts acc1 as critical (1) and total unresolved (2)",
             ev.unresolved_critical_sounds == 1u &&
             ev.unresolved_total_sounds == 2u &&
             evaluateAcceptanceGate(ev).grade == AcceptanceGrade::C);
    }

    // 9. Phase 4 P4-M6 DEF-P4-011: Fail-closed provenance placeholder in LISTENING_RECORD_TEMPLATE.json
    {
        const std::string tP3 = formatListeningRecordTemplateJson(
            "P3_01_POP_MODERN_BALLAD_SFF2.sty", "Candidate B", "deadbeef");
        const std::string tSynth = formatListeningRecordTemplateJson(
            "SYNTH_POP_SFF2.sty", "Candidate C", "cafebabe");
        const std::string tCustom = formatListeningRecordTemplateJson(
            "USER_STYLE_01.sty", "Candidate B", "01234567");
        TEST("P4-M6 DEF-P4-011: generated template defaults source_class to UNSPECIFIED_PENDING_PROVENANCE (never REAL_GENOS_HUMAN)",
             tP3.find("\"source_class\": \"UNSPECIFIED_PENDING_PROVENANCE\"") != std::string::npos &&
             tP3.find("\"source_class\": \"REAL_GENOS_HUMAN\"") == std::string::npos &&
             tSynth.find("\"source_class\": \"UNSPECIFIED_PENDING_PROVENANCE\"") != std::string::npos &&
             tCustom.find("\"source_class\": \"UNSPECIFIED_PENDING_PROVENANCE\"") != std::string::npos);

        const std::string tExplicit = formatListeningRecordTemplateJson(
            "P3_01_POP_MODERN_BALLAD_SFF2.sty", "Candidate B", "deadbeef", "SYNTHETIC_CC0");
        TEST("P4-M6 DEF-P4-011: explicit_source_class parameter overrides template placeholder when supplied",
             tExplicit.find("\"source_class\": \"SYNTHETIC_CC0\"") != std::string::npos);

        // Flipping is_template=false without replacing source_class MUST fail closed!
        const auto pUnfilled = parseHumanListeningRecordJson(R"({
            "schema": "aiarranger-human-listening-record/1",
            "is_template": false,
            "source_class": "UNSPECIFIED_PENDING_PROVENANCE",
            "evaluator_id": "EVAL_01",
            "hardware_verified": true,
            "hardware_model": "Korg Pa5X",
            "overall_rating_1_to_5": 5
        })");
        TEST("P4-M6 DEF-P4-011: rejects UNSPECIFIED_PENDING_PROVENANCE even when is_template=false",
             !pUnfilled.ok);

        TEST("P4-M6 DEF-P4-011: rejects explicit null source_class/sourceClass fail-closed (matches calibrate_analyzer_human.py)",
             !parseHumanListeningRecordJson(R"({
                 "evaluator_id": "EVAL_01",
                 "overall_rating_1_to_5": 4,
                 "source_class": null
             })").ok &&
             !parseHumanListeningRecordJson(R"({
                 "evaluatorId": "EVAL_01",
                 "overallRating": 4,
                 "sourceClass": null
             })").ok);

        TEST("P4-M6 DEF-P4-011: rejects arbitrary invalid source_class fail-closed",
             !parseHumanListeningRecordJson(R"({
                 "evaluator_id": "EVAL_01",
                 "overall_rating_1_to_5": 4,
                 "source_class": "TODO_SELECT_SOURCE_PROVENANCE"
             })").ok &&
             !parseHumanListeningRecordJson(R"({
                 "evaluator_id": "EVAL_01",
                 "overall_rating_1_to_5": 4,
                 "source_class": "UNKNOWN_ORIGIN"
             })").ok);

        const auto pReal = parseHumanListeningRecordJson(R"({
            "evaluator_id": "EVAL_01",
            "overall_rating_1_to_5": 4,
            "hardware_verified": true,
            "hardware_model": "Korg Pa5X",
            "source_class": "REAL_GENOS_HUMAN"
        })");
        const auto pSynth = parseHumanListeningRecordJson(R"({
            "evaluator_id": "EVAL_01",
            "overall_rating_1_to_5": 4,
            "hardware_verified": true,
            "hardware_model": "Korg Pa5X",
            "source_class": "SYNTHETIC_CC0_PERFORMANCE_MODEL"
        })");
        TEST("P4-M6 DEF-P4-011: accepts valid canonical source_class values matching calibrate_analyzer_human.py",
             pReal.ok && pReal.record.source_class == "REAL_GENOS_HUMAN" &&
             pSynth.ok && pSynth.record.source_class == "SYNTHETIC_CC0_PERFORMANCE_MODEL");
    }

    // 10. Dim #7 Pitch-Only Convergence + Common-Reference Explanatory Comparison
    {
        using ai_arranger::uasf::MidiEventType;
        using ai_arranger::uasf::SectionDefinition;
        using ai_arranger::uasf::SectionType;
        using ai_arranger::uasf::StyleDefinition;
        using ai_arranger::uasf::TrackDefinition;
        using ai_arranger::uasf::TrackRole;
        using NoteTuple = std::tuple<uint32_t, uint32_t, uint8_t, uint8_t>; // on, off, pitch, vel

        auto makeTrack = [](uint8_t ch, const char* name, TrackRole role,
                            uint8_t srcRoot, uint8_t srcType,
                            uint64_t chordMask, bool hasCasm,
                            const std::vector<NoteTuple>& notes,
                            uint8_t ntr = 0, uint8_t ntt = 2, uint8_t destCh = 0xFF) {
            TrackDefinition tr{};
            tr.midi_channel = ch;
            tr.name = name;
            tr.role = role;
            tr.is_drum = (role == TrackRole::Drum || role == TrackRole::Percussion);
            tr.articulation.has_casm_meta = hasCasm;
            tr.articulation.dest_channel = (destCh == 0xFF) ? ch : destCh;
            tr.articulation.ntr = ntr;
            tr.articulation.ntt = ntt;
            tr.articulation.source_chord_root = srcRoot;
            tr.articulation.source_chord_type = srcType;
            tr.articulation.chord_mute_mask = chordMask;
            tr.articulation.note_mute_mask = 0x0FFF;
            if (!tr.is_drum) {
                tr.events.push_back({MidiEventType::ControlChange, ch, 0, 0, 0});
                tr.events.push_back({MidiEventType::ControlChange, ch, 32, 0, 0});
                tr.events.push_back({MidiEventType::ProgramChange, ch, (role == TrackRole::Bass ? uint8_t{33} : uint8_t{0}), 0, 0});
            } else {
                tr.events.push_back({MidiEventType::ControlChange, ch, 0, 127, 0});
                tr.events.push_back({MidiEventType::ControlChange, ch, 32, 0, 0});
                tr.events.push_back({MidiEventType::ProgramChange, ch, 0, 0, 0});
            }
            for (const auto& [on, off, p, v] : notes) {
                tr.events.push_back({MidiEventType::NoteOn, ch, p, v, on});
                tr.events.push_back({MidiEventType::NoteOff, ch, p, 0, off});
            }
            return tr;
        };

        auto makeSection = [](SectionType stype, const char* name, uint32_t bars,
                              uint32_t beatsPerBar, uint32_t beatNote,
                              std::vector<TrackDefinition> tracks) {
            SectionDefinition s{};
            s.type = stype;
            s.name = name;
            s.bars = bars;
            s.resolution = 480;
            s.beats_per_bar = beatsPerBar;
            s.beat_note = beatNote;
            s.tracks = std::move(tracks);
            return s;
        };

        // 10a. Synthetic PITCH_ONLY_CONVERGENCE: Main1 (C Maj) vs Main2 (F# Min, root=6, type=0x08)
        //      Identical rhythm, onset histogram, density, and channels; only pitch classes differ in source.
        {
            const std::vector<NoteTuple> cMajNotes = {
                {0, 440, 60, 90}, {0, 440, 64, 90}, {0, 440, 67, 90},
                {480, 920, 60, 88}, {480, 920, 64, 88}, {480, 920, 67, 88},
                {960, 1400, 60, 90}, {960, 1400, 64, 90}, {960, 1400, 67, 90},
                {1440, 1880, 60, 86}, {1440, 1880, 64, 86}, {1440, 1880, 67, 86}
            };
            const std::vector<NoteTuple> fsMinNotes = {
                {0, 440, 66, 90}, {0, 440, 69, 90}, {0, 440, 73, 90},
                {480, 920, 66, 88}, {480, 920, 69, 88}, {480, 920, 73, 88},
                {960, 1400, 66, 90}, {960, 1400, 69, 90}, {960, 1400, 73, 90},
                {1440, 1880, 66, 86}, {1440, 1880, 69, 86}, {1440, 1880, 73, 86}
            };
            const std::vector<NoteTuple> drumNotes = {
                {0, 200, 36, 100}, {480, 680, 38, 95}, {960, 1160, 36, 100}, {1440, 1640, 38, 95}
            };

            StyleDefinition st{};
            st.name = "SYNTH_DIM7_PITCH_ONLY";
            st.tempo_bpm = 120;
            st.resolution = 480;
            st.sections = {
                makeSection(SectionType::Main1, "Main A", 1, 4, 4, {
                    makeTrack(9, "Drum", TrackRole::Drum, 0, 0x00, kMaskAllChords, true, drumNotes, 1, 0),
                    makeTrack(11, "Piano", TrackRole::Chord, 0, 0x00, kMaskAllChords, true, cMajNotes)
                }),
                makeSection(SectionType::Main2, "Main B", 1, 4, 4, {
                    makeTrack(9, "Drum", TrackRole::Drum, 0, 0x00, kMaskAllChords, true, drumNotes, 1, 0),
                    makeTrack(11, "Piano", TrackRole::Chord, 6, 0x08, kMaskAllChords, true, fsMinNotes)
                })
            };

            const auto mapped = mapToKorg(st, MapOptions::referenceTranslatorV1());
            const auto written = write(mapped.style);
            const auto smfVal = validator::validateBytes(written.bytes);
            GateInputs gi;
            gi.source = &st;
            gi.final_style = &mapped.style;
            gi.report = &mapped.report;
            gi.smf = &smfVal;
            gi.requested_mode = "faithful";
            gi.effective_mode = "faithful";
            const auto gate = evaluateIndependentAcceptance(gi);

            TEST("Dim #7 PITCH_ONLY: authoritative verdict stays REVIEW and Dim #7 stays FAIL (thresholds unchanged)",
                 mapped.ok && written.ok && gate.verdict == "REVIEW" && gate.dimensions[6].verdict == "FAIL");
            TEST("Dim #7 PITCH_ONLY: single v1/v2 pair classified PITCH_ONLY_CONVERGENCE with pitchClassDelta >= 0.04 and stable onset/density",
                 gate.section_pairs.size() == 1 &&
                 gate.section_pairs[0].a == "v1" && gate.section_pairs[0].b == "v2" &&
                 gate.section_pairs[0].collapsed_matched &&
                 gate.section_pairs[0].collapse_driver == CollapseDriverClass::PitchOnlyConvergence &&
                 gate.section_pairs[0].matched_to_output_deltas.pitch_class_delta >= 0.04 &&
                 std::fabs(gate.section_pairs[0].matched_to_output_deltas.onset_delta) < 1e-9 &&
                 std::fabs(gate.section_pairs[0].matched_to_output_deltas.density_delta) < 1e-9);
            TEST("Dim #7 PITCH_ONLY: common-reference explanatory comparison shows 0 collapse and ~0 delta",
                 !gate.section_pairs[0].collapsed_common_reference &&
                 std::fabs(gate.section_pairs[0].common_ref_to_output_deltas.total_delta) < 1e-6 &&
                 gate.dim7_collapsed_common_reference == 0u &&
                 gate.dim7_pitch_only_collapsed == 1u &&
                 gate.dim7_rhythmic_or_density_collapsed == 0u &&
                 gate.dim7_mixed_collapsed == 0u);

            const std::string gj = formatGateJson(gate);
            const std::string& d7 = gate.dimensions[6].detail;
            TEST("Dim #7 PITCH_ONLY: detail string & JSON emit additive decomposition while preserving existing keys",
                 d7.find("PITCH_ONLY_CONVERGENCE") != std::string::npos &&
                 d7.find("pitchClassDelta=") != std::string::npos &&
                 d7.find("onsetDelta=") != std::string::npos &&
                 d7.find("densityDelta=") != std::string::npos &&
                 d7.find("common-reference explanatory diagnostic: collapsed=0") != std::string::npos &&
                 gj.find("\"schema\": \"aiarranger-independent-acceptance/1\"") != std::string::npos &&
                 gj.find("\"compositeScore\": null") != std::string::npos &&
                 gj.find("\"unconditionedDiagnostic\":") != std::string::npos &&
                 gj.find("\"commonReferenceDiagnostic\":") != std::string::npos &&
                 gj.find("\"dim7ExplanatorySummary\":") != std::string::npos &&
                 gj.find("\"collapseDriver\": \"PITCH_ONLY_CONVERGENCE\"") != std::string::npos &&
                 gj.find("\"collapsedCommonReference\": false") != std::string::npos &&
                 gj.find("\"sourceCommonReference\":") != std::string::npos &&
                 gj.find("\"matchedToOutputDeltas\":") != std::string::npos &&
                 gj.find("\"commonReferenceToOutputDeltas\":") != std::string::npos);
        }

        // 10b. Real in-repo SYNTH_SRC_CHORD_NON_C.sty end-to-end Dim #7 diagnostic check
        {
            const auto fxPath = std::filesystem::path(REPO_DIR) / "fixtures" / "synthetic" / "SYNTH_SRC_CHORD_NON_C.sty";
            ai_arranger::importers::sff1::Sff1Reader reader;
            const auto pr = reader.parseFile(fxPath.string());
            ai_arranger::importers::sff1::Sff1ToUasfMapper mapper;
            const auto mr = mapper.map(pr);
            MapOptions opt = MapOptions::referenceTranslatorV1();
            opt.route = routeFromCasm(pr);
            opt.section_tempos = sectionTemposFromSff1(pr);
            const auto kr = mapToKorg(mr.style, opt);
            const auto w = write(kr.style);
            const auto smfVal = validator::validateBytes(w.bytes);

            GateInputs gi;
            gi.source = &mr.style;
            gi.final_style = &kr.style;
            gi.report = &kr.report;
            gi.smf = &smfVal;
            gi.requested_mode = "faithful";
            gi.effective_mode = "faithful";
            const auto gate = evaluateIndependentAcceptance(gi);

            bool allCollapsedArePitchOnly = !gate.section_pairs.empty();
            uint32_t collapsedCount = 0;
            for (const auto& sp : gate.section_pairs) {
                if (sp.collapsed_matched) {
                    ++collapsedCount;
                    if (sp.collapse_driver != CollapseDriverClass::PitchOnlyConvergence || sp.collapsed_common_reference) {
                        allCollapsedArePitchOnly = false;
                    }
                }
            }
            TEST("Dim #7 SYNTH_SRC_CHORD_NON_C: authoritative REVIEW preserved; all 2 collapsed pairs are PITCH_ONLY_CONVERGENCE with 0 common-ref collapses",
                 pr.success && mr.success && kr.ok && w.ok &&
                 gate.verdict == "REVIEW" &&
                 gate.dimensions[6].verdict == "FAIL" &&
                 collapsedCount == 2u &&
                 allCollapsedArePitchOnly &&
                 gate.dim7_pitch_only_collapsed == 2u &&
                 gate.dim7_rhythmic_or_density_collapsed == 0u &&
                 gate.dim7_mixed_collapsed == 0u &&
                 gate.dim7_collapsed_common_reference == 0u);
        }

        // 11. Dim #7 RHYTHMIC_OR_DENSITY_LOSS: same pitch classes, distinct rhythm/density collapsed in output
        {
            const std::vector<NoteTuple> sparseC = {
                {0, 900, 60, 90}, {0, 900, 64, 90}, {0, 900, 67, 90},
                {960, 1860, 60, 90}, {960, 1860, 64, 90}, {960, 1860, 67, 90}
            };
            std::vector<NoteTuple> denseC;
            for (uint32_t s = 0; s < 16; ++s) {
                const uint32_t tk = s * 120u;
                denseC.push_back({tk, tk + 90u, 60, 90});
                denseC.push_back({tk, tk + 90u, 64, 90});
                denseC.push_back({tk, tk + 90u, 67, 90});
            }
            StyleDefinition st{};
            st.name = "SYNTH_DIM7_RHYTHM_LOSS";
            st.tempo_bpm = 120;
            st.resolution = 480;
            st.sections = {
                makeSection(SectionType::Main1, "Main A", 1, 4, 4, {
                    makeTrack(11, "Piano", TrackRole::Chord, 0, 0x00, kMaskAllChords, true, sparseC)
                }),
                makeSection(SectionType::Main2, "Main B", 1, 4, 4, {
                    makeTrack(11, "Piano", TrackRole::Chord, 0, 0x00, kMaskAllChords, true, denseC)
                })
            };

            // Build a valid mapped baseline, then collapse v2cv1's events to match v1cv1 (simulating rhythmic/density loss).
            const auto baseMap = mapToKorg(st, MapOptions::referenceTranslatorV1());
            Style collapsedStyle = baseMap.style;
            Report collapsedRep = baseMap.report;
            const Element* v1El = nullptr;
            for (const auto& el : collapsedStyle.elements) if (el.marker == "v1cv1") v1El = &el;
            if (v1El) {
                for (auto& el : collapsedStyle.elements) {
                    if (el.marker == "v2cv1") el.events = v1El->events;
                }
            }
            // Adjust ledger count so Dim #1 stays PASS and Dim #7 is the sole FAIL -> verdict == REVIEW.
            const uint64_t emittedNotes = countKorgStyleNoteOns(collapsedStyle);
            const uint64_t diffNotes = (collapsedRep.fidelity_ledger.output_note_count > emittedNotes)
                                           ? (collapsedRep.fidelity_ledger.output_note_count - emittedNotes)
                                           : 0u;
            if (diffNotes > 0) {
                uint64_t rem = diffNotes;
                const uint64_t fromPres = std::min(rem, collapsedRep.fidelity_ledger.notes_preserved);
                collapsedRep.fidelity_ledger.notes_preserved -= fromPres;
                collapsedRep.fidelity_ledger.preserved_unchanged -= fromPres;
                rem -= fromPres;
                const uint64_t fromAdap = std::min(rem, collapsedRep.fidelity_ledger.notes_adapted);
                collapsedRep.fidelity_ledger.notes_adapted -= fromAdap;
                collapsedRep.fidelity_ledger.mandatory_target_adapted -= fromAdap;
                collapsedRep.fidelity_ledger.notes_suppressed += diffNotes;
                collapsedRep.fidelity_ledger.suppressed_or_dropped += diffNotes;
                collapsedRep.fidelity_ledger.suppression_reasons["cv_shadowed_track"] += diffNotes;
                collapsedRep.fidelity_ledger.output_note_count = emittedNotes;
                collapsedRep.fidelity_ledger.setActualOutputNotes(emittedNotes);
            }

            const auto w = write(collapsedStyle);
            const auto smfVal = validator::validateBytes(w.bytes);
            GateInputs gi;
            gi.source = &st;
            gi.final_style = &collapsedStyle;
            gi.report = &collapsedRep;
            gi.smf = &smfVal;
            gi.requested_mode = "faithful";
            gi.effective_mode = "faithful";
            const auto gate = evaluateIndependentAcceptance(gi);

            TEST("Dim #7 RHYTHMIC_OR_DENSITY_LOSS: verdict is REVIEW, Dim #7 FAIL, classified RHYTHMIC_OR_DENSITY_LOSS",
                 w.ok && gate.verdict == "REVIEW" && gate.dimensions[6].verdict == "FAIL" &&
                 gate.section_pairs.size() == 1 &&
                 gate.section_pairs[0].collapsed_matched &&
                 gate.section_pairs[0].collapse_driver == CollapseDriverClass::RhythmicOrDensityLoss &&
                 (gate.section_pairs[0].matched_to_output_deltas.onset_delta +
                  gate.section_pairs[0].matched_to_output_deltas.density_delta) >= 0.04 &&
                 std::fabs(gate.section_pairs[0].matched_to_output_deltas.pitch_class_delta) < 1e-9);
            TEST("Dim #7 RHYTHMIC_OR_DENSITY_LOSS: common-reference explanatory comparison STILL flags genuine rhythmic/density collapse",
                 gate.section_pairs[0].collapsed_common_reference &&
                 gate.dim7_collapsed_common_reference == 1u &&
                 gate.dim7_rhythmic_or_density_collapsed == 1u &&
                 gate.dim7_pitch_only_collapsed == 0u &&
                 gate.dimensions[6].detail.find("RHYTHMIC_OR_DENSITY_LOSS") != std::string::npos &&
                 formatGateJson(gate).find("\"collapseDriver\": \"RHYTHMIC_OR_DENSITY_LOSS\"") != std::string::npos);
        }

        // 12. Driver classification unit matrix + threshold boundary invariance (0.93 / +0.04)
        {
            FingerprintComponentDeltas dPitch{};
            dPitch.pitch_class_delta = 0.08;
            dPitch.total_delta = 0.08;
            TEST("classifyCollapseDriver: !collapsed always returns NONE",
                 classifyCollapseDriver(dPitch, false) == CollapseDriverClass::None);
            TEST("classifyCollapseDriver: pure pitch convergence returns PITCH_ONLY_CONVERGENCE",
                 classifyCollapseDriver(dPitch, true) == CollapseDriverClass::PitchOnlyConvergence);

            FingerprintComponentDeltas dPitchC3{};
            dPitchC3.pitch_class_delta = 0.08;
            dPitchC3.low_onset_delta = 0.005;
            dPitchC3.total_delta = 0.085;
            TEST("classifyCollapseDriver: pitch convergence with tiny C3-boundary lowOnset shift returns PITCH_ONLY_CONVERGENCE",
                 classifyCollapseDriver(dPitchC3, true) == CollapseDriverClass::PitchOnlyConvergence);

            FingerprintComponentDeltas dExp11{};
            dExp11.density_delta = 0.074074;
            dExp11.onset_delta = 0.032194;
            dExp11.pitch_class_delta = 0.01;
            dExp11.total_delta = 0.116268;
            TEST("classifyCollapseDriver: EXP11-shaped onset+density convergence returns RHYTHMIC_OR_DENSITY_LOSS",
                 classifyCollapseDriver(dExp11, true) == CollapseDriverClass::RhythmicOrDensityLoss);

            FingerprintComponentDeltas dMixed{};
            dMixed.pitch_class_delta = 0.045;
            dMixed.onset_delta = 0.025;
            dMixed.density_delta = 0.020;
            dMixed.total_delta = 0.090;
            TEST("classifyCollapseDriver: combined pitch + onset/density convergence returns MIXED",
                 classifyCollapseDriver(dMixed, true) == CollapseDriverClass::Mixed);

            FingerprintComponentDeltas dChanOnly{};
            dChanOnly.channel_count_delta = 0.05;
            dChanOnly.total_delta = 0.05;
            TEST("classifyCollapseDriver: channel-count-only convergence returns MIXED",
                 classifyCollapseDriver(dChanOnly, true) == CollapseDriverClass::Mixed);

            // Threshold boundary invariance on compareSectionDistinction (min_output_similarity=0.93, min_delta=0.04):
            auto makeFp = [](const char* base, double notesPerBar, const std::array<double, 16>& onset,
                             const std::array<double, 12>& pc, uint16_t mask) {
                SectionFingerprint f{};
                f.base = base;
                f.note_count = 16;
                f.notes_per_bar = notesPerBar;
                f.onset_all = onset;
                f.onset_low = onset;
                f.pitch_class = pc;
                f.channel_mask = mask;
                return f;
            };
            std::array<double, 16> onA{}; onA[0] = 0.5; onA[8] = 0.5;
            std::array<double, 16> onB{}; onB[4] = 0.5; onB[12] = 0.5;
            std::array<double, 12> pcC{}; pcC[0] = 0.5; pcC[4] = 0.5;
            std::array<double, 12> pcF{}; pcF[5] = 0.5; pcF[9] = 0.5;

            // Output similarity = 0.85 (< 0.93) even with large positive delta (+0.35) -> MUST NOT collapse!
            std::array<double, 16> onNear{}; onNear[0] = 0.85; onNear[4] = 0.15;
            const auto srcLow = std::vector<SectionFingerprint>{
                makeFp("v1", 8.0, onA, pcC, 0x08u),
                makeFp("v2", 8.0, onB, pcF, 0x08u)
            };
            const auto outBelow93 = std::vector<SectionFingerprint>{
                makeFp("v1", 8.0, onA, pcC, 0x08u),
                makeFp("v2", 4.0, onNear, pcC, 0x08u)
            };
            const auto colBelow93 = compareSectionDistinction(srcLow, outBelow93);
            TEST("Dim #7 threshold invariance: output_sim < 0.93 does NOT collapse even with delta >= +0.04",
                 colBelow93.pairs.size() == 1 &&
                 colBelow93.pairs[0].output_similarity < 0.93 &&
                 (colBelow93.pairs[0].output_similarity - colBelow93.pairs[0].source_similarity) >= 0.04 &&
                 !colBelow93.pairs[0].collapsed &&
                 colBelow93.pairs[0].driver == CollapseDriverClass::None &&
                 colBelow93.collapsed_pairs == 0u);

            // Output similarity = 1.0 (>= 0.93) but delta < 0.04 (source already >= 0.97) -> MUST NOT collapse!
            const auto srcAlreadyAlike = std::vector<SectionFingerprint>{
                makeFp("v1", 8.0, onA, pcC, 0x08u),
                makeFp("v2", 7.5, onA, pcC, 0x08u)
            };
            const auto outIdentical = std::vector<SectionFingerprint>{
                makeFp("v1", 8.0, onA, pcC, 0x08u),
                makeFp("v2", 8.0, onA, pcC, 0x08u)
            };
            const auto colSmallDelta = compareSectionDistinction(srcAlreadyAlike, outIdentical);
            TEST("Dim #7 threshold invariance: output_sim >= 0.93 with delta < +0.04 does NOT collapse",
                 colSmallDelta.pairs.size() == 1 &&
                 colSmallDelta.pairs[0].output_similarity >= 0.93 &&
                 (colSmallDelta.pairs[0].output_similarity - colSmallDelta.pairs[0].source_similarity) < 0.04 &&
                 !colSmallDelta.pairs[0].collapsed &&
                 colSmallDelta.collapsed_pairs == 0u);

            // Both pitch AND onset/density collapse together -> MIXED
            const auto colMixed = compareSectionDistinction(srcLow, outIdentical);
            TEST("Dim #7 MIXED: combined pitch + onset collapse classified MIXED",
                 colMixed.pairs.size() == 1 &&
                 colMixed.pairs[0].collapsed &&
                 colMixed.pairs[0].driver == CollapseDriverClass::Mixed &&
                 colMixed.mixed_collapsed_pairs == 1u);
        }

        // 13. Empty/filtered tracks, ambiguous CASM, low-note/drum/bypass & Intro/Ending exemption (ASan/UBSan)
        {
            // 13a. Empty style & CC-only/empty tracks
            StyleDefinition emptySt{};
            emptySt.name = "EMPTY_STYLE";
            emptySt.resolution = 480;
            SectionDefinition ccOnlySec = makeSection(SectionType::Main1, "Main A", 1, 4, 4, {
                makeTrack(11, "EmptyPiano", TrackRole::Chord, 2, 0x08, kMaskAllChords, true, {})
            });
            emptySt.sections.push_back(ccOnlySec);
            const auto fpEmptyRaw = fingerprintSource(emptySt);
            const auto fpEmptyCond = fingerprintSourceConditioned(emptySt, 1);
            const auto fpEmptyRef = fingerprintSourceCommonReference(emptySt, 1);
            TEST("Dim #7 empty/CC-only track produces 0 notes, finite metrics, zero crash",
                 fpEmptyRaw.size() == 1 && fpEmptyCond.size() == 1 && fpEmptyRef.size() == 1 &&
                 fpEmptyRef[0].note_count == 0u && fpEmptyRef[0].tracks_total == 0u &&
                 std::isfinite(fpEmptyRef[0].notes_per_bar) && std::isfinite(fpEmptyRef[0].mean_velocity));

            // 13b. All tracks excluded from CV1 (fallback to unconditioned) + ambiguous CASM fields
            StyleDefinition ambigSt{};
            ambigSt.name = "AMBIG_CASM_FALLBACK";
            ambigSt.tempo_bpm = 110;
            ambigSt.resolution = 480;
            const std::vector<NoteTuple> lowAndNormal = {
                {0, 240, 5, 80},    // chord-event range (<= 11)
                {240, 480, 38, 90}, // low register (< 48)
                {480, 960, 62, 95}
            };
            ambigSt.sections = {
                // Main1: Minor-only track on CV1 -> excluded under CV1, triggers raw fallback in gate!
                makeSection(SectionType::Main1, "Main A", 1, 4, 4, {
                    makeTrack(11, "MinorOnly", TrackRole::Chord, 2, 0x08, kMaskMinor, true, lowAndNormal)
                }),
                // Main2: Ambiguous CASM: out-of-range root=255, type=0xFF, dest=0xFF, plus absent-CASM track,
                //        plus chord-disjoint pair on same dest, plus Drum and Bypass (ntr=1, ntt=0).
                makeSection(SectionType::Main2, "Main B", 1, 4, 4, {
                    makeTrack(11, "BadCasm", TrackRole::Chord, 255, 0xFF, kMaskMajor, true, lowAndNormal, 0, 2, 0xFF),
                    makeTrack(12, "DisjointMin", TrackRole::Chord, 7, 0x13, kMaskMinor, true, lowAndNormal, 0, 2, 11),
                    makeTrack(13, "NoCasm", TrackRole::Pad, 5, 0x08, 0ULL, false, {{0, 480, 65, 85}}),
                    makeTrack(14, "BypassMel", TrackRole::Phrase1, 5, 0x08, kMaskAllChords, true, {{0, 480, 65, 85}}, 1, 0),
                    makeTrack(9, "DrumKit", TrackRole::Drum, 5, 0x08, kMaskAllChords, true, {{0, 240, 36, 100}}, 1, 0)
                }),
                // Intro1: Non-C chord (Dm, root=2, type=0x08) -> exempt when exempt_intro_ending_rewrite=true!
                makeSection(SectionType::Intro1, "Intro A", 1, 4, 4, {
                    makeTrack(11, "IntroMel", TrackRole::Phrase1, 2, 0x08, kMaskAllChords, true, {{0, 480, 62, 90}, {480, 960, 65, 90}})
                })
            };

            const auto fpCond = fingerprintSourceConditioned(ambigSt, 1);
            const auto fpRefExempt = fingerprintSourceCommonReference(ambigSt, 1, /*exempt_intro_ending_rewrite=*/true);
            const auto fpRefNoExempt = fingerprintSourceCommonReference(ambigSt, 1, /*exempt_intro_ending_rewrite=*/false);
            TEST("Dim #7 ambiguous CASM: CV1 exclusion, mask conflict, and absent-CASM counts match exactly",
                 fpCond.size() == 3 && fpRefExempt.size() == 3 &&
                 fpRefExempt[0].note_count == 0u && fpRefExempt[0].tracks_excluded_by_mask == 1u &&
                 fpRefExempt[1].channel_mask_conflicts == 1u && fpRefExempt[1].tracks_mask_absent == 1u &&
                 fpRefExempt[1].note_count == fpCond[1].note_count);
            TEST("Dim #7 Intro/Ending exemption: Intro1 non-C chord untouched when exempt=true and normalized when exempt=false",
                 fpRefExempt[2].tracks_common_ref_normalized == 0u &&
                 fingerprintSimilarity(fpCond[2], fpRefExempt[2]) > 0.999999 &&
                 fpRefNoExempt[2].tracks_common_ref_normalized == 1u &&
                 fpRefNoExempt[2].notes_common_ref_transposed > 0u);
            TEST("Dim #7 Bypass & Drum tracks untouched by common-reference normalization",
                 fpRefExempt[1].tracks_common_ref_normalized == 0u);

            // Evaluate full gate on ambigSt with matched fallback active -> zero crash, finite JSON
            Style dummyOut{};
            dummyOut.ppqn = 384;
            dummyOut.mpqn = 500000;
            for (const char* m : {"v1cv1", "v2cv1", "i1cv1"}) {
                Element el;
                el.marker = m; el.num = 4; el.den = 4; el.length = 1536;
                el.events.push_back({0, static_cast<uint8_t>(0x90u | 11u), 60, 90});
                el.events.push_back({384, static_cast<uint8_t>(0x80u | 11u), 60, 0});
                dummyOut.elements.push_back(std::move(el));
            }
            Report dummyRep{};
            GateInputs gi;
            gi.source = &ambigSt;
            gi.final_style = &dummyOut;
            gi.report = &dummyRep;
            const auto gateAmbig = evaluateIndependentAcceptance(gi);
            const std::string gjAmbig = formatGateJson(gateAmbig);
            TEST("Dim #7 matched-fallback & ambiguous CASM gate evaluation produces finite JSON and matchedFallbackSections==1",
                 gateAmbig.matched_fallback_sections == 1u &&
                 gjAmbig.find("NaN") == std::string::npos &&
                 gjAmbig.find("inf") == std::string::npos &&
                 gjAmbig.find("INF") == std::string::npos &&
                 gjAmbig.find("\"matchedFallbackSections\": 1") != std::string::npos);
        }

        // 14. Mixed-meter synthetic style + in-repo SYNTH_MIXED_METER_RUBATO.sty & SYNTH_WALTZ_68.sty
        {
            StyleDefinition mm{};
            mm.name = "SYNTH_MIXED_METER_GATE";
            mm.tempo_bpm = 112;
            mm.resolution = 480;
            mm.sections = {
                makeSection(SectionType::Intro1, "Intro A", 1, 3, 4, {
                    makeTrack(11, "Pn", TrackRole::Chord, 0, 0x00, kMaskAllChords, true, {{0, 440, 60, 90}, {480, 920, 64, 90}, {960, 1400, 67, 90}})
                }),
                makeSection(SectionType::Main1, "Main A", 1, 4, 4, {
                    makeTrack(11, "Pn", TrackRole::Chord, 0, 0x00, kMaskAllChords, true, {{0, 440, 60, 90}, {960, 1400, 67, 90}})
                }),
                makeSection(SectionType::Main2, "Main B", 1, 6, 8, {
                    makeTrack(11, "Pn", TrackRole::Chord, 5, 0x00, kMaskAllChords, true, {{0, 220, 65, 90}, {240, 460, 69, 90}, {720, 940, 72, 90}})
                }),
                makeSection(SectionType::Fill1, "Fill In AA", 1, 7, 8, {
                    makeTrack(9, "Drum", TrackRole::Drum, 0, 0x00, kMaskAllChords, true, {{0, 200, 36, 100}, {480, 680, 38, 100}, {1200, 1400, 49, 105}}, 1, 0)
                }),
                makeSection(SectionType::Ending1, "Ending A", 1, 5, 4, {
                    makeTrack(11, "Pn", TrackRole::Chord, 0, 0x00, kMaskAllChords, true, {{0, 900, 60, 88}, {1440, 2300, 72, 85}})
                })
            };
            const auto fpMm = fingerprintSourceCommonReference(mm, 1);
            bool allFinite = (fpMm.size() == 5);
            for (const auto& f : fpMm) {
                if (!std::isfinite(f.notes_per_bar) || !std::isfinite(f.mean_velocity) || f.note_count == 0u) allFinite = false;
            }
            TEST("Dim #7 mixed-meter (3/4, 4/4, 6/8, 7/8, 5/4) common-reference fingerprints are finite & non-empty",
                 allFinite && fpMm[2].tracks_common_ref_normalized == 1u);

            // End-to-end check on SYNTH_WALTZ_68.sty (ACCEPT) and SYNTH_MIXED_METER_RUBATO.sty (ACCEPT_WITH_WARNINGS)
            struct ExpectedFixtureVerdict {
                const char* filename;
                const char* expectedVerdict;
            };
            const ExpectedFixtureVerdict kChecks[] = {
                {"SYNTH_WALTZ_68.sty", "ACCEPT"},
                {"SYNTH_MIXED_METER_RUBATO.sty", "ACCEPT_WITH_WARNINGS"}
            };
            for (const auto& fc : kChecks) {
                const auto fxPath = std::filesystem::path(REPO_DIR) / "fixtures" / "synthetic" / fc.filename;
                ai_arranger::importers::sff1::Sff1Reader reader;
                const auto pr = reader.parseFile(fxPath.string());
                ai_arranger::importers::sff1::Sff1ToUasfMapper mapper;
                const auto mr = mapper.map(pr);
                MapOptions opt = MapOptions::referenceTranslatorV1();
                opt.route = routeFromCasm(pr);
                opt.section_tempos = sectionTemposFromSff1(pr);
                const auto kr = mapToKorg(mr.style, opt);
                const auto w = write(kr.style);
                const auto smfVal = validator::validateBytes(w.bytes);
                GateInputs gi;
                gi.source = &mr.style;
                gi.final_style = &kr.style;
                gi.report = &kr.report;
                gi.smf = &smfVal;
                gi.requested_mode = "faithful";
                gi.effective_mode = "faithful";
                const auto gate = evaluateIndependentAcceptance(gi);
                const std::string label = std::string("Dim #7 ") + fc.filename + ": verdict unchanged (" + fc.expectedVerdict + ") & Dim #7 PASS";
                TEST(label.c_str(),
                     pr.success && mr.success && kr.ok && w.ok &&
                     gate.verdict == fc.expectedVerdict &&
                     gate.dimensions[6].verdict == "PASS" &&
                     gate.dim7_collapsed_common_reference == 0u &&
                     gate.dim7_pitch_only_collapsed == 0u &&
                     gate.dim7_rhythmic_or_density_collapsed == 0u &&
                     gate.dim7_mixed_collapsed == 0u &&
                     gate.dim7_empty_output_collapsed == 0u);
            }
        }

        // 15. P2-1 Regression: Empty-output pair sentinel (note_count == 0 on both outputs)
        //     Preserves REVIEW verdict, classifies EMPTY_OUTPUT_COLLAPSE (never MIXED), sets
        //     decompositionApplicable=false / bothOutputsEmpty=true, and preserves exact
        //     sums-to-total_delta invariant whenever decompositionApplicable==true.
        {
            // 15a. Direct unit checks on sentinel detection & invariant
            SectionFingerprint emptyA{}; emptyA.base = "v1"; emptyA.note_count = 0;
            SectionFingerprint emptyB{}; emptyB.base = "v2"; emptyB.note_count = 0;
            const auto bothEmptyComp = fingerprintComponents(emptyA, emptyB);
            TEST("P2-1: both-empty sentinel detected cleanly by isBothEmptySentinel()",
                 bothEmptyComp.total == 1.0 && isBothEmptySentinel(bothEmptyComp));

            FingerprintComponents nonEmptySrc{};
            nonEmptySrc.onset = 0.15;
            nonEmptySrc.low_onset = 0.0;
            nonEmptySrc.pitch_class = 0.05;
            nonEmptySrc.density = 0.0875;
            nonEmptySrc.channel_count = 0.05;
            nonEmptySrc.total = 0.3375;

            const auto dEmptyOut = fingerprintComponentDeltas(nonEmptySrc, bothEmptyComp);
            TEST("P2-1: outBothEmpty yields decompositionApplicable=false, bothOutputsEmpty=true, zeroed component deltas, EMPTY_OUTPUT_COLLAPSE",
                 !dEmptyOut.decomposition_applicable &&
                 dEmptyOut.both_outputs_empty &&
                 !dEmptyOut.both_sources_empty &&
                 std::fabs(dEmptyOut.total_delta - 0.6625) < 1e-12 &&
                 dEmptyOut.onset_delta == 0.0 &&
                 dEmptyOut.low_onset_delta == 0.0 &&
                 dEmptyOut.pitch_class_delta == 0.0 &&
                 dEmptyOut.density_delta == 0.0 &&
                 dEmptyOut.channel_count_delta == 0.0 &&
                 classifyCollapseDriver(dEmptyOut, true) == CollapseDriverClass::EmptyOutputCollapse);

            const auto dEmptySrc = fingerprintComponentDeltas(bothEmptyComp, nonEmptySrc);
            TEST("P2-1: srcBothEmpty yields decompositionApplicable=false, bothSourcesEmpty=true, zeroed component deltas",
                 !dEmptySrc.decomposition_applicable &&
                 dEmptySrc.both_sources_empty &&
                 !dEmptySrc.both_outputs_empty &&
                 dEmptySrc.onset_delta == 0.0 &&
                 dEmptySrc.pitch_class_delta == 0.0 &&
                 classifyCollapseDriver(dEmptySrc, false) == CollapseDriverClass::None);

            // 15b. Full evaluateIndependentAcceptance() with distinct non-empty source sections and both outputs wiped empty
            const std::vector<NoteTuple> distinctA = {
                {0, 440, 60, 90}, {480, 920, 64, 90}
            };
            const std::vector<NoteTuple> distinctB = {
                {240, 360, 66, 90}, {360, 480, 69, 90}, {720, 840, 73, 90},
                {840, 960, 66, 90}, {1200, 1320, 69, 90}, {1320, 1440, 73, 90},
                {1560, 1680, 66, 90}, {1680, 1800, 73, 90}
            };
            StyleDefinition wipeSt{};
            wipeSt.name = "SYNTH_DIM7_EMPTY_OUTPUT";
            wipeSt.tempo_bpm = 120;
            wipeSt.resolution = 480;
            wipeSt.sections = {
                makeSection(SectionType::Main1, "Main A", 1, 4, 4, {
                    makeTrack(11, "Piano", TrackRole::Chord, 0, 0x00, kMaskAllChords, true, distinctA)
                }),
                makeSection(SectionType::Main2, "Main B", 1, 4, 4, {
                    makeTrack(12, "Guitar", TrackRole::Chord, 6, 0x08, kMaskAllChords, true, distinctB)
                })
            };

            const auto baseMap = mapToKorg(wipeSt, MapOptions::referenceTranslatorV1());
            Style wipedStyle = baseMap.style;
            Report wipedRep = baseMap.report;
            // Strip all NoteOn/NoteOff events from v1cv1 and v2cv1 so both output sections have note_count == 0
            for (auto& el : wipedStyle.elements) {
                el.events.erase(
                    std::remove_if(el.events.begin(), el.events.end(), [](const Event& e) {
                        const uint8_t hi = e.status & 0xF0u;
                        return hi == 0x90u || hi == 0x80u;
                    }),
                    el.events.end());
            }
            const uint64_t wipedDropped = wipedRep.fidelity_ledger.output_note_count;
            if (wipedDropped > 0) {
                uint64_t rem = wipedDropped;
                const uint64_t fromPres = std::min(rem, wipedRep.fidelity_ledger.notes_preserved);
                wipedRep.fidelity_ledger.notes_preserved -= fromPres;
                wipedRep.fidelity_ledger.preserved_unchanged -= fromPres;
                rem -= fromPres;
                const uint64_t fromAdap = std::min(rem, wipedRep.fidelity_ledger.notes_adapted);
                wipedRep.fidelity_ledger.notes_adapted -= fromAdap;
                wipedRep.fidelity_ledger.mandatory_target_adapted -= fromAdap;
                wipedRep.fidelity_ledger.notes_suppressed += wipedDropped;
                wipedRep.fidelity_ledger.suppressed_or_dropped += wipedDropped;
                wipedRep.fidelity_ledger.suppression_reasons["cv_shadowed_track"] += wipedDropped;
                wipedRep.fidelity_ledger.output_note_count = 0u;
                wipedRep.fidelity_ledger.setActualOutputNotes(0u);
            }

            const auto w = write(wipedStyle);
            const auto smfVal = validator::validateBytes(w.bytes);
            GateInputs gi;
            gi.source = &wipeSt;
            gi.final_style = &wipedStyle;
            gi.report = &wipedRep;
            gi.smf = &smfVal;
            gi.requested_mode = "faithful";
            gi.effective_mode = "faithful";
            const auto gate = evaluateIndependentAcceptance(gi);

            TEST("P2-1: wiped-empty output pair preserves REVIEW verdict & Dim #7 FAIL",
                 w.ok && gate.verdict == "REVIEW" && gate.dimensions[6].verdict == "FAIL");
            TEST("P2-1: wiped-empty output pair classified EMPTY_OUTPUT_COLLAPSE with decompositionApplicable=false and zeroed deltas",
                 gate.section_pairs.size() == 1 &&
                 gate.section_pairs[0].collapsed_matched &&
                 gate.section_pairs[0].output_a_b.total == 1.0 &&
                 gate.section_pairs[0].matched_a_b.total < 0.85 &&
                 gate.section_pairs[0].collapse_driver == CollapseDriverClass::EmptyOutputCollapse &&
                 !gate.section_pairs[0].matched_to_output_deltas.decomposition_applicable &&
                 gate.section_pairs[0].matched_to_output_deltas.both_outputs_empty &&
                 gate.section_pairs[0].matched_to_output_deltas.onset_delta == 0.0 &&
                 gate.section_pairs[0].matched_to_output_deltas.pitch_class_delta == 0.0 &&
                 gate.section_pairs[0].matched_to_output_deltas.total_delta > 0.15 &&
                 gate.section_pairs[0].collapsed_common_reference &&
                 !gate.section_pairs[0].common_ref_to_output_deltas.decomposition_applicable &&
                 gate.section_pairs[0].common_ref_to_output_deltas.both_outputs_empty &&
                 gate.dim7_empty_output_collapsed == 1u &&
                 gate.dim7_mixed_collapsed == 0u &&
                 gate.dim7_pitch_only_collapsed == 0u &&
                 gate.dim7_rhythmic_or_density_collapsed == 0u);

            const std::string gj = formatGateJson(gate);
            const std::string& d7 = gate.dimensions[6].detail;
            TEST("P2-1: Dim #7 detail & JSON emit EMPTY_OUTPUT_COLLAPSE, decompositionApplicable=false, bothOutputsEmpty=true, emptyOutputCollapsed=1",
                 d7.find("EMPTY_OUTPUT_COLLAPSE") != std::string::npos &&
                 d7.find("decompositionApplicable=false") != std::string::npos &&
                 d7.find("bothOutputsEmpty=true") != std::string::npos &&
                 d7.find("empty_output=1") != std::string::npos &&
                 gj.find("\"collapseDriver\": \"EMPTY_OUTPUT_COLLAPSE\"") != std::string::npos &&
                 gj.find("\"decompositionApplicable\": false") != std::string::npos &&
                 gj.find("\"bothOutputsEmpty\": true") != std::string::npos &&
                 gj.find("\"emptyOutputCollapsed\": 1") != std::string::npos);

            // Verify sums-to-total_delta holds EXACTLY for non-empty decomposable pairs
            const auto fpNonEmpty = fingerprintSourceConditioned(wipeSt, 1);
            const auto colSelf = compareSectionDistinction(fpNonEmpty, fpNonEmpty);
            const auto& dd = colSelf.pairs[0].component_deltas;
            const double compSum = dd.onset_delta + dd.low_onset_delta + dd.pitch_class_delta + dd.density_delta + dd.channel_count_delta;
            TEST("P2-1: non-empty pair preserves decompositionApplicable=true and exact sum(deltas) == total_delta",
                 colSelf.pairs.size() == 1 &&
                 dd.decomposition_applicable && !dd.both_outputs_empty && !dd.both_sources_empty &&
                 std::fabs(compSum - dd.total_delta) < 1e-12);
        }

        // 16. M3-1 Regression: Channel-Exclusive CV1 Conditioning on 2-CV Sections
        //     (a) Mutually exclusive multi-CV tracks on dest_ch in 2-CV sections (Intro/Fill) do NOT
        //         falsely inflate srcFp and report tracks_excluded_by_conflict > 0;
        //     (b) Compatible non-clashing tracks on dest_ch in 2-CV sections still fold cleanly;
        //     (c) Genuine rhythmic/density collapse STILL triggers RHYTHMIC_OR_DENSITY_LOSS and fails Dim #7.
        {
            const std::vector<NoteTuple> drumPulse = {
                {0, 200, 36, 100}, {480, 680, 38, 95}, {960, 1160, 36, 100}, {1440, 1640, 38, 95}
            };
            const std::vector<NoteTuple> majChords = {
                {0, 440, 60, 88}, {0, 440, 64, 88}, {0, 440, 67, 88},
                {960, 1400, 60, 86}, {960, 1400, 64, 86}, {960, 1400, 67, 86}
            };
            const std::vector<NoteTuple> altVariantA = {
                {240, 440, 60, 84}, {720, 920, 64, 84}, {1200, 1400, 67, 84}, {1680, 1880, 70, 84}
            };
            const std::vector<NoteTuple> altVariantB = {
                {120, 240, 60, 82}, {360, 480, 65, 82}, {600, 720, 67, 82}, {840, 960, 60, 82},
                {1080, 1200, 65, 82}, {1320, 1440, 67, 82}
            };

            // 16a. 6 mutually exclusive chord-variant tracks on dest=14 across Intro1 (2-CV), Fill1 (2-CV), Main1 (6-CV)
            StyleDefinition conflictSt{};
            conflictSt.name = "SYNTH_M31_2CV_EXCLUSIVE";
            conflictSt.tempo_bpm = 120;
            conflictSt.resolution = 480;
            auto makeSixVariantTracks = [&]() {
                return std::vector<TrackDefinition>{
                    makeTrack(9, "Drum", TrackRole::Drum, 0, 0x00, kMaskAllChords, true, drumPulse, 1, 0, 9),
                    makeTrack(0, "EP_Maj", TrackRole::Chord, 0, 0x00, kMaskMajor, true, majChords, 0, 2, 14),
                    makeTrack(1, "EP_Min", TrackRole::Chord, 0, 0x08, kMaskMinor, true, altVariantA, 0, 2, 14),
                    makeTrack(2, "EP_Dom7", TrackRole::Chord, 0, 0x13, kMaskDom7, true, altVariantA, 0, 2, 14),
                    makeTrack(3, "EP_Dim7", TrackRole::Chord, 0, 0x12, kMaskDim, true, altVariantA, 0, 2, 14),
                    makeTrack(4, "EP_Sus4", TrackRole::Chord, 0, 0x20, kMaskSus, true, altVariantB, 0, 2, 14),
                    makeTrack(5, "EP_Alt", TrackRole::Chord, 0, 0x1F, kMaskOther, true, altVariantB, 0, 2, 14)
                };
            };
            conflictSt.sections = {
                makeSection(SectionType::Intro1, "Intro A", 1, 4, 4, makeSixVariantTracks()),
                makeSection(SectionType::Main1, "Main A", 1, 4, 4, makeSixVariantTracks()),
                makeSection(SectionType::Fill1, "Fill In AA", 1, 4, 4, makeSixVariantTracks())
            };

            const auto fpCondExcl = fingerprintSourceConditioned(conflictSt, 1);
            const auto fpRefExcl = fingerprintSourceCommonReference(conflictSt, 1);
            TEST("M3-1 (a): 2-CV Intro/Fill exclude conflicting Dom7/Sus/Other on occupied dest=14 without inflating srcFp",
                 fpCondExcl.size() == 3 && fpRefExcl.size() == 3 &&
                 fpCondExcl[0].note_count == 10u && fpCondExcl[1].note_count == 10u && fpCondExcl[2].note_count == 10u &&
                 fpCondExcl[0].tracks_total == 7u && fpCondExcl[0].tracks_selected == 2u &&
                 fpCondExcl[0].tracks_excluded_by_mask == 2u && fpCondExcl[0].tracks_excluded_by_conflict == 3u &&
                 fpCondExcl[2].tracks_excluded_by_conflict == 3u &&
                 fpRefExcl[0].note_count == 10u && fpRefExcl[0].tracks_excluded_by_conflict == 3u &&
                 fpRefExcl[2].note_count == 10u && fpRefExcl[2].tracks_excluded_by_conflict == 3u);

            const auto mappedExcl = mapToKorg(conflictSt, MapOptions::referenceTranslatorV1());
            const auto writtenExcl = write(mappedExcl.style);
            const auto smfExcl = validator::validateBytes(writtenExcl.bytes);
            GateInputs giExcl;
            giExcl.source = &conflictSt;
            giExcl.final_style = &mappedExcl.style;
            giExcl.report = &mappedExcl.report;
            giExcl.smf = &smfExcl;
            giExcl.requested_mode = "faithful";
            giExcl.effective_mode = "faithful";
            const auto gateExcl = evaluateIndependentAcceptance(giExcl);
            TEST("M3-1 (a): 2-CV exclusive conditioning eliminates false Dim #7 RHYTHMIC_OR_DENSITY_LOSS collapses",
                 mappedExcl.ok && writtenExcl.ok &&
                 gateExcl.dimensions[6].verdict == "PASS" &&
                 gateExcl.dim7_rhythmic_or_density_collapsed == 0u &&
                 gateExcl.dim7_collapsed_common_reference == 0u &&
                 gateExcl.dim7_tracks_excluded_by_conflict == 6u &&
                 gateExcl.verdict != "REVIEW");

            const std::string gjExcl = formatGateJson(gateExcl);
            TEST("M3-1 P2-c: tracksExcludedByConflict propagated into GateReport, Dim #7 detail, and JSON",
                 gateExcl.dimensions[6].detail.find("tracks_excluded_by_conflict=6") != std::string::npos &&
                 gjExcl.find("\"tracksExcludedByConflict\": 6") != std::string::npos);

            // 16a-ii. Round-1 P1 + P2-a Regression: A=(kMaskAllChords & ~1, 2 notes) vs B=(1ULL<<0, 16 notes)
            //         on ch14 in Main1 -> srcFp, srcFpCommonRef, planSingleCvMajor (refV1), and planSectionCvs
            //         MUST ALL select B (plain Major active) with 100% agreement!
            {
                const std::vector<NoteTuple> twoNotes = {
                    {0, 440, 62, 85}, {960, 1400, 65, 85}
                };
                std::vector<NoteTuple> sixteenMajNotes;
                for (uint32_t s = 0; s < 16; ++s) {
                    const uint32_t tk = s * 120u;
                    sixteenMajNotes.push_back({tk, tk + 90u, static_cast<uint8_t>(60 + (s % 3) * 4), 88});
                }
                StyleDefinition probeSt{};
                probeSt.name = "SYNTH_M31_PLAIN_MAJ_PROBE";
                probeSt.tempo_bpm = 120;
                probeSt.resolution = 480;
                probeSt.sections = {
                    makeSection(SectionType::Main1, "Main A", 1, 4, 4, {
                        makeTrack(2, "NonPlainMaj", TrackRole::Chord, 0, 0x02, kMaskAllChords & ~1ULL, true, twoNotes, 0, 2, 14),
                        makeTrack(3, "PlainMaj", TrackRole::Chord, 0, 0x00, 1ULL << 0, true, sixteenMajNotes, 0, 2, 14)
                    })
                };

                const auto fpProbe = fingerprintSourceConditioned(probeSt, 1);
                const auto fpProbeRef = fingerprintSourceCommonReference(probeSt, 1);
                const auto mapRefV1 = mapToKorg(probeSt, MapOptions::referenceTranslatorV1());
                MapOptions splitOpt = MapOptions::quality();
                splitOpt.enable_cv_split = true;
                const auto mapMultiCv = mapToKorg(probeSt, splitOpt);
                const auto outFpRefV1 = fingerprintKorgStyle(mapRefV1.style);
                const auto outFpMulti = fingerprintKorgStyle(mapMultiCv.style);

                TEST("M3-1 P1/P2-a: A=(all&~1, 2 notes) vs B=(Maj-only, 16 notes) agrees 100% across srcFp, refV1, and multi-CV",
                     fpProbe.size() == 1 && fpProbeRef.size() == 1 &&
                     fpProbe[0].note_count == 16u &&
                     fpProbe[0].tracks_selected == 1u &&
                     fpProbe[0].tracks_excluded_by_conflict == 1u &&
                     fpProbeRef[0].note_count == 16u &&
                     fpProbeRef[0].tracks_excluded_by_conflict == 1u &&
                     mapRefV1.ok && mapMultiCv.ok &&
                     outFpRefV1.size() == 1 && outFpRefV1[0].note_count == 16u &&
                     outFpMulti.size() == 1 && outFpMulti[0].note_count == 16u &&
                     fingerprintSimilarity(fpProbe[0], outFpRefV1[0]) > 0.999 &&
                     fingerprintSimilarity(fpProbe[0], outFpMulti[0]) > 0.999);
            }

            // 16a-iii. Round-1 P2-c Fallback Regression: style with both a raw-fallback section (Minor-only
            //          Main1) AND a 2-CV conflict section (Intro1) preserves tracks_excluded_by_conflict cleanly!
            {
                StyleDefinition fbConflictSt{};
                fbConflictSt.name = "SYNTH_M31_FALLBACK_AND_CONFLICT";
                fbConflictSt.tempo_bpm = 120;
                fbConflictSt.resolution = 480;
                fbConflictSt.sections = {
                    makeSection(SectionType::Intro1, "Intro A", 1, 4, 4, makeSixVariantTracks()),
                    makeSection(SectionType::Main1, "Main A", 1, 4, 4, {
                        makeTrack(1, "MinorOnly", TrackRole::Chord, 0, 0x08, kMaskMinor, true, altVariantA, 0, 2, 14)
                    })
                };
                const auto mapFb = mapToKorg(fbConflictSt, MapOptions::referenceTranslatorV1());
                const auto wFb = write(mapFb.style);
                const auto smfFb = validator::validateBytes(wFb.bytes);
                GateInputs giFb;
                giFb.source = &fbConflictSt;
                giFb.final_style = &mapFb.style;
                giFb.report = &mapFb.report;
                giFb.smf = &smfFb;
                giFb.requested_mode = "faithful";
                giFb.effective_mode = "faithful";
                const auto gateFb = evaluateIndependentAcceptance(giFb);
                const std::string gjFb = formatGateJson(gateFb);
                TEST("M3-1 P2-c: fallback path preserves tracks_excluded_by_conflict and serializes cleanly in JSON",
                     mapFb.ok && wFb.ok &&
                     gateFb.matched_fallback_sections == 1u &&
                     gateFb.dim7_tracks_excluded_by_conflict == 3u &&
                     gjFb.find("\"matchedFallbackSections\": 1") != std::string::npos &&
                     gjFb.find("\"tracksExcludedByConflict\": 3") != std::string::npos);
            }

            // 16b. Compatible (non-clashing) tracks on dest_ch in 2-CV Intro1 still fold cleanly
            StyleDefinition compatSt{};
            compatSt.name = "SYNTH_M31_2CV_COMPAT_FOLD";
            compatSt.tempo_bpm = 120;
            compatSt.resolution = 480;
            compatSt.sections = {
                makeSection(SectionType::Intro1, "Intro A", 1, 4, 4, {
                    // dest=14: lone Dom7 track (no conflicting Major peer) -> folds cleanly onto cv1
                    makeTrack(2, "SoloDom7", TrackRole::Chord, 0, 0x13, kMaskDom7, true, altVariantA, 0, 2, 14),
                    // dest=15: AllChords foundation + compatible Dom7 layer -> BOTH kept on cv1
                    makeTrack(3, "PadAll", TrackRole::Pad, 0, 0x00, kMaskAllChords, true, majChords, 0, 2, 15),
                    makeTrack(4, "PadDom7", TrackRole::Pad, 0, 0x13, kMaskDom7, true, altVariantA, 0, 2, 15),
                    // dest=13: lone Dim-only track -> folds to cv2 (mask-excluded on cv1, selected on cv2)
                    makeTrack(5, "SoloDim", TrackRole::Chord, 0, 0x12, kMaskDim, true, altVariantB, 0, 2, 13)
                })
            };
            const auto fpCompatCv1 = fingerprintSourceConditioned(compatSt, 1);
            const auto fpCompatRef1 = fingerprintSourceCommonReference(compatSt, 1);
            const auto fpCompatCv2 = fingerprintSourceConditioned(compatSt, 2);
            TEST("M3-1 (b): compatible non-clashing 2-CV fold tracks still fold cleanly (0 conflict exclusions)",
                 fpCompatCv1.size() == 1 && fpCompatRef1.size() == 1 && fpCompatCv2.size() == 1 &&
                 fpCompatCv1[0].tracks_total == 4u &&
                 fpCompatCv1[0].tracks_selected == 3u &&
                 fpCompatCv1[0].tracks_excluded_by_mask == 1u &&
                 fpCompatCv1[0].tracks_excluded_by_conflict == 0u &&
                 fpCompatCv1[0].note_count == 14u &&
                 fpCompatRef1[0].note_count == 14u &&
                 fpCompatRef1[0].tracks_excluded_by_conflict == 0u &&
                 fpCompatCv2[0].tracks_selected == 2u &&
                 fpCompatCv2[0].tracks_excluded_by_conflict == 0u);

            // 16c. Genuine rhythmic/density collapse STILL triggers RHYTHMIC_OR_DENSITY_LOSS and fails Dim #7
            const std::vector<NoteTuple> sparseMaj = {
                {0, 900, 60, 88}, {0, 900, 64, 88}, {0, 900, 67, 88}
            };
            std::vector<NoteTuple> denseMaj;
            for (uint32_t s = 0; s < 16; ++s) {
                const uint32_t tk = s * 120u;
                denseMaj.push_back({tk, tk + 90u, 60, 88});
                denseMaj.push_back({tk, tk + 90u, 64, 88});
                denseMaj.push_back({tk, tk + 90u, 67, 88});
            }
            StyleDefinition realLossSt{};
            realLossSt.name = "SYNTH_M31_GENUINE_RHYTHM_LOSS";
            realLossSt.tempo_bpm = 120;
            realLossSt.resolution = 480;
            realLossSt.sections = {
                makeSection(SectionType::Intro1, "Intro A", 1, 4, 4, {
                    makeTrack(0, "EP_Maj", TrackRole::Chord, 0, 0x00, kMaskMajor, true, sparseMaj, 0, 2, 14),
                    makeTrack(1, "EP_Min", TrackRole::Chord, 0, 0x08, kMaskMinor, true, altVariantA, 0, 2, 14),
                    makeTrack(2, "EP_Dom7", TrackRole::Chord, 0, 0x13, kMaskDom7, true, altVariantA, 0, 2, 14)
                }),
                makeSection(SectionType::Main1, "Main A", 1, 4, 4, {
                    makeTrack(0, "EP_Maj", TrackRole::Chord, 0, 0x00, kMaskMajor, true, denseMaj, 0, 2, 14),
                    makeTrack(1, "EP_Min", TrackRole::Chord, 0, 0x08, kMaskMinor, true, altVariantA, 0, 2, 14)
                })
            };
            const auto realBase = mapToKorg(realLossSt, MapOptions::referenceTranslatorV1());
            Style collapsedOut = realBase.style;
            Report collapsedOutRep = realBase.report;
            const Element* introEl = nullptr;
            for (const auto& el : collapsedOut.elements) if (el.marker == "i1cv1") introEl = &el;
            if (introEl) {
                for (auto& el : collapsedOut.elements) {
                    if (el.marker == "v1cv1") el.events = introEl->events;
                }
            }
            const uint64_t emittedReal = countKorgStyleNoteOns(collapsedOut);
            const uint64_t droppedReal = (collapsedOutRep.fidelity_ledger.output_note_count > emittedReal)
                                             ? (collapsedOutRep.fidelity_ledger.output_note_count - emittedReal)
                                             : 0u;
            if (droppedReal > 0) {
                uint64_t rem = droppedReal;
                const uint64_t fromPres = std::min(rem, collapsedOutRep.fidelity_ledger.notes_preserved);
                collapsedOutRep.fidelity_ledger.notes_preserved -= fromPres;
                collapsedOutRep.fidelity_ledger.preserved_unchanged -= fromPres;
                rem -= fromPres;
                const uint64_t fromAdap = std::min(rem, collapsedOutRep.fidelity_ledger.notes_adapted);
                collapsedOutRep.fidelity_ledger.notes_adapted -= fromAdap;
                collapsedOutRep.fidelity_ledger.mandatory_target_adapted -= fromAdap;
                collapsedOutRep.fidelity_ledger.notes_suppressed += droppedReal;
                collapsedOutRep.fidelity_ledger.suppressed_or_dropped += droppedReal;
                collapsedOutRep.fidelity_ledger.suppression_reasons["cv_shadowed_track"] += droppedReal;
                collapsedOutRep.fidelity_ledger.output_note_count = emittedReal;
                collapsedOutRep.fidelity_ledger.setActualOutputNotes(emittedReal);
            }
            const auto wReal = write(collapsedOut);
            const auto smfReal = validator::validateBytes(wReal.bytes);
            GateInputs giReal;
            giReal.source = &realLossSt;
            giReal.final_style = &collapsedOut;
            giReal.report = &collapsedOutRep;
            giReal.smf = &smfReal;
            giReal.requested_mode = "faithful";
            giReal.effective_mode = "faithful";
            const auto gateReal = evaluateIndependentAcceptance(giReal);
            TEST("M3-1 (c): genuine rhythmic/density collapse STILL triggers RHYTHMIC_OR_DENSITY_LOSS and fails Dim #7",
                 wReal.ok &&
                 gateReal.verdict == "REVIEW" &&
                 gateReal.dimensions[6].verdict == "FAIL" &&
                 gateReal.dim7_rhythmic_or_density_collapsed == 1u &&
                 gateReal.dim7_collapsed_common_reference == 1u);

            // 16d. Round-2 P2 Integration: Cross-cluster NTR=2 guitar voice choke propagates into
            //      FidelityLedger adaptation_reasons["guitar_polyphony_choke"] WITHOUT inflating
            //      suppression counts or breaking exact source note conservation!
            {
                StyleDefinition chokeSt{};
                chokeSt.name = "SYNTH_M31_GUITAR_CHOKE_LEDGER";
                chokeSt.tempo_bpm = 120;
                chokeSt.resolution = 480;
                TrackDefinition gtrTr{};
                gtrTr.midi_channel = 11;
                gtrTr.name = "MegaAcGtr";
                gtrTr.role = TrackRole::Chord;
                gtrTr.is_drum = false;
                gtrTr.articulation.has_casm_meta = true;
                gtrTr.articulation.dest_channel = 11;
                gtrTr.articulation.ntr = 2; // SFF2 Guitar
                gtrTr.articulation.ntt = 0;
                gtrTr.articulation.source_chord_root = 0;
                gtrTr.articulation.source_chord_type = 0x00;
                gtrTr.articulation.chord_mute_mask = kMaskAllChords;
                gtrTr.articulation.note_mute_mask = 0x0FFF;
                gtrTr.events.push_back({MidiEventType::ControlChange, 11, 0, 63, 0});
                gtrTr.events.push_back({MidiEventType::ControlChange, 11, 32, 120, 0});
                gtrTr.events.push_back({MidiEventType::ProgramChange, 11, 21, 0, 0});
                // Cluster 1 at tick 0 (4 sustained notes [0..960]) + Cluster 2 at tick 240 (4 notes [240..960])
                // -> 2 oldest ringing strings choked at tick 240 (0 dropped, 8/8 preserved!)
                const std::vector<NoteTuple> chokeNotes = {
                    {0,   960, 48, 50}, {0,   960, 52, 50}, {0,   960, 55, 50}, {0,   960, 60, 50},
                    {240, 960, 50, 52}, {240, 960, 54, 52}, {240, 960, 57, 52}, {240, 960, 62, 52}
                };
                for (const auto& [on, off, p, v] : chokeNotes) {
                    gtrTr.events.push_back({MidiEventType::NoteOn, 11, p, v, on});
                    gtrTr.events.push_back({MidiEventType::NoteOff, 11, p, 0, off});
                }
                chokeSt.sections = {
                    makeSection(SectionType::Main1, "Main A", 1, 4, 4, {std::move(gtrTr)})
                };

                const auto mappedChoke = mapToKorg(chokeSt, MapOptions::referenceTranslatorV1());
                const auto wChoke = write(mappedChoke.style);
                const auto smfChoke = validator::validateBytes(wChoke.bytes);
                const auto rtChoke = validateSourceRoundTrip(mappedChoke.report.fidelity_ledger);
                const auto& adReasons = mappedChoke.report.fidelity_ledger.adaptation_reasons;
                const auto& supReasons = mappedChoke.report.fidelity_ledger.suppression_reasons;
                const uint64_t chokeCount = adReasons.count("guitar_polyphony_choke")
                                                ? adReasons.at("guitar_polyphony_choke") : 0u;
                const uint64_t capSupp = supReasons.count("guitar_polyphony_cap")
                                             ? supReasons.at("guitar_polyphony_cap") : 0u;
                const std::string ledgerJson = formatFidelityLedgerJson(mappedChoke.report.fidelity_ledger);

                GateInputs giChoke;
                giChoke.source = &chokeSt;
                giChoke.final_style = &mappedChoke.style;
                giChoke.report = &mappedChoke.report;
                giChoke.smf = &smfChoke;
                giChoke.requested_mode = "faithful";
                giChoke.effective_mode = "faithful";
                const auto gateChoke = evaluateIndependentAcceptance(giChoke);

                TEST("M3-1 R2 P2: mapToKorg records guitar_polyphony_choke==2 in ledger adaptation_reasons with exact conservation",
                     mappedChoke.ok && wChoke.ok &&
                     chokeCount == 2u &&
                     capSupp == 0u &&
                     rtChoke.conservation_ok &&
                     rtChoke.note_delta == 0 &&
                     rtChoke.event_delta == 0 &&
                     rtChoke.output_note_delta == 0 &&
                     rtChoke.unaccounted_silent_drops == 0u &&
                     mappedChoke.report.fidelity_ledger.output_note_count == 8u &&
                     ledgerJson.find("\"guitar_polyphony_choke\": 2") != std::string::npos &&
                     gateChoke.dimensions[0].verdict == "PASS" &&
                     smfChoke.find("KSV-010") && smfChoke.find("KSV-010")->status == "PASS");
            }
        }
    }

    std::printf("\n%d passed, %d failed\n", passes, failures);
    return failures ? 1 : 0;
}
