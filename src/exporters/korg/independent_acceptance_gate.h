#ifndef AI_ARRANGER_EXPORTERS_KORG_INDEPENDENT_ACCEPTANCE_GATE_H
#define AI_ARRANGER_EXPORTERS_KORG_INDEPENDENT_ACCEPTANCE_GATE_H

// P7-M7: Independent Musical Acceptance Gate. 13 separate dimensions, each PASS/WARN/FAIL, NO composite
// score. Measured against the PARSED SOURCE (UASF) and the independent Pa5X SMF validator result, never
// against the pipeline's own intermediate (closes the tautological "Source Identity 100%" of RC-08).
// Fail-closed: a FAIL in dimensions 1,2,4,5,8,9,10,12 forces verdict REJECT regardless of anything else.
// Offline software evidence only: hardwareVerified=false, l3Status=NOT_TESTED, never audible proof.

#include "engine/uasf/types.h"
#include "exporters/korg/fidelity_ledger.h"
#include "exporters/korg/genos_to_korg.h"
#include "exporters/korg/pa5x_smf_validator.h"
#include "exporters/korg/section_fingerprint.h"

#include <algorithm>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace ai_arranger::exporters::korg::quality {

struct GateInputs {
    const uasf::StyleDefinition* source = nullptr;   // parsed source (NOT the mapped style)
    const Style* final_style = nullptr;              // exactly what is written to converted.mid
    const Report* report = nullptr;
    const validator::Result* smf = nullptr;          // independent KSV result on the written bytes
    std::string requested_mode = "faithful";         // reference|faithful|adapt|enhance
    std::string effective_mode = "faithful";
    std::vector<std::string> mode_b_rule_ids;        // enhancement rule ids actually applied
    std::string genre_evidence = "Unspecified";      // Unspecified|UnknownAbstain|Jazz|Other
    bool user_jazz_opt_in = false;
    bool break_withheld_by_policy = false;           // --break-policy withhold in force (library and CLI default)
    bool sidecars_match_final_style = true;
    bool hardware_verified = false;
    std::string l3_status = "NOT_TESTED";
};

struct GateDimension {
    int index = 0;
    std::string id;
    std::string verdict = "PASS";    // PASS | WARN | FAIL
    bool critical = false;           // FAIL here forces REJECT
    std::string detail;
};

// P7.1-M1: per source/output section pair, the same-weight components for the raw (unconditioned) source, the
// CV-condition-matched source and the converted output, so the metric shift is visible rather than hidden.
struct SectionPairDiagnostic {
    std::string a, b;
    FingerprintComponents raw_a_b, matched_a_b, output_a_b;   // pairwise similarity components
    bool collapsed_matched = false;                           // verdict-driving
    bool collapsed_unconditioned = false;                     // diagnostic only
};

struct GateReport {
    std::vector<GateDimension> dimensions;
    std::string verdict = "REJECT";  // ACCEPT | ACCEPT_WITH_WARNINGS | REVIEW | REJECT
    std::vector<std::string> reject_reasons;
    // Non-circular identity: parsed source vs written output (mean fingerprint similarity of shared sections).
    double source_identity = 0.0;
    std::string source_identity_reference = "PARSED_SOURCE_UASF_CV1_MATCHED";
    double source_identity_unconditioned = 0.0;        // diagnostic: all-track source vs CV1-only output (pre-P7.1 metric)
    uint32_t matched_fallback_sections = 0;            // sections where no source track was active under CV1 (raw used, explicit)
    std::vector<SectionPairDiagnostic> section_pairs;
    std::string mode_label;          // which pipeline stage the output corresponds to
};

namespace gate_detail {
inline void setv(GateDimension& d, const char* v, const std::string& msg) { d.verdict = v; d.detail = msg; }
inline bool isModeB(const std::string& m) { return m == "adapt" || m == "enhance"; }
}  // namespace gate_detail

inline GateReport evaluateIndependentAcceptance(const GateInputs& in) {
    using namespace gate_detail;
    GateReport R;
    R.mode_label = in.effective_mode;
    static const char* ids[13] = {
        "source_event_conservation", "voice_family_fidelity", "unresolved_critical_voices", "megavoice_articulation_safety",
        "casm_routing_and_merge_safety", "section_presence_and_completeness", "section_distinction_anti_collapse",
        "chord_variation_fidelity", "controller_conflict_hygiene", "dynamics_and_audibility_safety",
        "melodic_intro_ending_preservation", "pa5x_smf_structural_validity", "honest_mode_separation_and_epistemic_status"};
    static const bool crit[13] = {true, true, false, true, true, false, false, true, true, true, false, true, false};
    for (int i = 0; i < 13; ++i) { GateDimension d; d.index = i + 1; d.id = ids[i]; d.critical = crit[i]; R.dimensions.push_back(d); }
    auto& D = R.dimensions;
    const bool haveAll = in.source && in.final_style && in.report;
    if (!haveAll) {
        for (auto& d : D) setv(d, "FAIL", "gate inputs missing (fail-closed)");
        R.reject_reasons.push_back("gate inputs missing");
        return R;
    }
    const Report& rep = *in.report;
    const auto srcFpRaw = fingerprintSource(*in.source);
    const auto outFp = fingerprintKorgStyle(*in.final_style);
    // P7.1-M1: the output fingerprint is the emitted CV1 element, so the verdict-driving source baseline is the source
    // conditioned on CV1; the unconditioned fingerprint stays as an explicit diagnostic and is never hidden.
    auto srcFp = fingerprintSourceConditioned(*in.source, 1);
    for (size_t i = 0; i < srcFp.size() && i < srcFpRaw.size(); ++i)
        if (srcFp[i].note_count == 0 && srcFpRaw[i].note_count > 0) {
            const auto m = srcFp[i];
            srcFp[i] = srcFpRaw[i];
            srcFp[i].cv_index = 0;
            srcFp[i].tracks_total = m.tracks_total; srcFp[i].tracks_excluded_by_mask = m.tracks_excluded_by_mask;
            ++R.matched_fallback_sections;
        }

    // 1 source_event_conservation (+ non-circular identity)
    {
        const auto rt = validateSourceRoundTrip(rep.fidelity_ledger);
        const uint64_t emitted = countKorgStyleNoteOns(*in.final_style);
        double sum = 0, sumRaw = 0; int n = 0;
        for (const auto& s : srcFp) for (const auto& o : outFp)
            if (s.base == o.base && s.note_count > 0) {
                sum += fingerprintSimilarity(s, o);
                for (const auto& rw : srcFpRaw) if (rw.base == s.base) { sumRaw += fingerprintSimilarity(rw, o); break; }
                ++n; break;
            }
        R.source_identity = n ? sum / n : 0.0;
        R.source_identity_unconditioned = n ? sumRaw / n : 0.0;
        std::ostringstream m;
        m << "ledger roundtrip " << (rt.conservation_ok ? "PASS" : "FAIL") << ", unaccounted_silent_drops=" << rt.unaccounted_silent_drops
          << ", emitted_notes=" << emitted << " vs ledger_output_notes=" << rep.fidelity_ledger.output_note_count
          << ", source identity vs parsed source (CV1-matched)=" << R.source_identity
          << ", unconditioned diagnostic=" << R.source_identity_unconditioned;
        if (!rt.conservation_ok || rt.unaccounted_silent_drops != 0 || emitted != rep.fidelity_ledger.output_note_count) setv(D[0], "FAIL", m.str());
        else if (R.source_identity < 0.55) setv(D[0], "WARN", m.str());
        else setv(D[0], "PASS", m.str());
    }
    // 2 voice_family_fidelity / 3 unresolved_critical_voices
    {
        uint32_t conflict = rep.sound_match_stats.cross_family_contaminations, surfaced = 0, uncal = 0, unres = 0, unresCrit = 0;
        for (const auto& t : rep.tracks) {
            if (t.korg_ch == 0xFF) continue;
            if (t.family_conflict) { if (t.match_status == "EXACT") ++conflict; else ++surfaced; }  // surfaced = honest UNKNOWN_UNVERIFIED, not contamination
            if (t.match_score >= 85 && t.match_class == MatchClass::UnknownUnverified && t.match_status == "EXACT") ++uncal;
            if (t.match_status.rfind("UNRESOLVED", 0) == 0 || t.match_status == "UNSUPPORTED") {
                ++unres;
                if (t.role == uasf::TrackRole::Bass || t.role == uasf::TrackRole::Drum) ++unresCrit;
            }
        }
        const std::string m2 = "family contaminations=" + std::to_string(conflict) + ", surfaced signal conflicts=" + std::to_string(surfaced) + ", uncalibrated EXACT claims=" + std::to_string(uncal);
        if (conflict) setv(D[1], "FAIL", m2); else if (uncal || surfaced) setv(D[1], "WARN", m2); else setv(D[1], "PASS", m2);
        const std::string m3 = "unresolved exported tracks=" + std::to_string(unres) + " (critical Bass/Drum=" + std::to_string(unresCrit) + ")";
        if (unresCrit) setv(D[2], "FAIL", m3); else if (unres) setv(D[2], "WARN", m3); else setv(D[2], "PASS", m3);
    }
    // 4 megavoice_articulation_safety: raw high-register FX keys on MegaVoice tracks in playable modes
    {
        std::set<uint8_t> mv;
        for (const auto& t : rep.tracks) if (t.megavoice && t.korg_ch != 0xFF && t.korg_ch != kDrumCh && t.korg_ch != kPercCh) mv.insert(t.korg_ch);
        uint32_t leaks = 0;
        for (const auto& el : in.final_style->elements)
            for (const auto& e : el.events)
                if ((e.status & 0xF0u) == 0x90u && e.d2 > 0 && e.d1 >= 96 && mv.count(e.status & 0x0F)) ++leaks;
        const std::string m = "high-register (>=C7) NoteOns on MegaVoice tracks=" + std::to_string(leaks);
        if (leaks && in.effective_mode != "reference") setv(D[3], "FAIL", m);
        else if (leaks) setv(D[3], "WARN", m + " (reference mode keeps source notes)");
        else setv(D[3], "PASS", m);
    }
    // 5 casm_routing_and_merge_safety
    {
        uint32_t forbidden = 0;
        for (const auto& mr : rep.fidelity_ledger.merges) if (mr.verdict == MergeVerdict::ForbiddenIncompatible) ++forbidden;
        const auto nc = rep.fidelity_ledger.compromises.size();
        const std::string m = "forbidden merges=" + std::to_string(forbidden) + ", surfaced allocation compromises=" + std::to_string(nc);
        if (forbidden) setv(D[4], "FAIL", m); else if (nc) setv(D[4], "WARN", m); else setv(D[4], "PASS", m);
    }
    // 6 section presence
    {
        const auto col = compareSectionDistinction(srcFp, outFp);
        const auto colRaw = compareSectionDistinction(srcFpRaw, outFp);
        {
            std::map<std::string, const SectionFingerprint*> S, Sr, O;
            for (const auto& f : srcFp) if (!S.count(f.base)) S[f.base] = &f;
            for (const auto& f : srcFpRaw) if (!Sr.count(f.base)) Sr[f.base] = &f;
            for (const auto& f : outFp) if (!O.count(f.base)) O[f.base] = &f;
            for (const auto& p : col.pairs) {
                SectionPairDiagnostic d;
                d.a = p.a; d.b = p.b;
                d.matched_a_b = fingerprintComponents(*S[p.a], *S[p.b]);
                d.raw_a_b = fingerprintComponents(*Sr[p.a], *Sr[p.b]);
                d.output_a_b = fingerprintComponents(*O[p.a], *O[p.b]);
                d.collapsed_matched = p.collapsed;
                for (const auto& q : colRaw.pairs) if (q.a == p.a && q.b == p.b) d.collapsed_unconditioned = q.collapsed;
                R.section_pairs.push_back(d);
            }
        }
        std::vector<std::string> bad;
        bool breakOnly = true;
        for (const auto& b : col.missing_in_output) { bad.push_back(b); if (b != "br") breakOnly = false; }
        std::string m = "source sections without a converted element:";
        for (const auto& b : bad) m += " " + b;
        if (bad.empty()) setv(D[5], "PASS", "all source sections with notes are represented");
        else if (breakOnly && in.break_withheld_by_policy) setv(D[5], "PASS", m + " (Break / Fill In BA withheld by --break-policy withhold (the default; use --break-policy cap to export it); ledger: section_not_exported)");
        else if (breakOnly) setv(D[5], "WARN", m);
        else setv(D[5], "FAIL", m);
        // 7 section distinction
        std::ostringstream m7;
        m7 << "compared pairs=" << col.compared_pairs << ", collapsed=" << col.collapsed_pairs << ", max similarity increase=" << col.max_delta;
        for (const auto& p : col.pairs) if (p.collapsed) m7 << "; " << p.a << "/" << p.b << " " << p.source_similarity << "->" << p.output_similarity;
        m7 << " [source baseline = CV1-matched; unconditioned diagnostic: collapsed=" << colRaw.collapsed_pairs
           << ", max similarity increase=" << colRaw.max_delta << ", sections using raw fallback=" << R.matched_fallback_sections << "]";
        setv(D[6], col.collapsed_pairs ? "FAIL" : "PASS", m7.str());
    }
    // 8 chord_variation_fidelity
    {
        bool jazz = false;
        for (const auto& r : in.mode_b_rule_ids) if (r.find("jazz_cv_melody_split") != std::string::npos) jazz = true;
        const bool allowed = in.user_jazz_opt_in || in.genre_evidence == "Jazz" || in.genre_evidence == "Unspecified";
        const std::string m = std::string("jazz_cv_melody_split applied=") + (jazz ? "yes" : "no") + ", genre evidence=" + in.genre_evidence;
        if (jazz && !allowed) setv(D[7], "FAIL", m + " (genre-inappropriate CV split)"); else setv(D[7], "PASS", m);
    }
    // 9 / 10 / 12 from the independent validator
    const auto ksv = [&](const char* id) -> const validator::CheckResult* { return in.smf ? in.smf->find(id) : nullptr; };
    if (!in.smf) {
        for (int i : {8, 9, 11}) setv(D[i], "FAIL", "independent Pa5X SMF validator result missing (fail-closed)");
    } else {
        const auto* c13 = ksv("KSV-013"); const auto* c14 = ksv("KSV-014");
        const std::string m9 = "same-tick conflict groups=" + std::to_string(in.smf->summary.same_tick_cc_conflict_groups) +
                               ", controller-after-NoteOn=" + std::to_string(in.smf->summary.cc_after_note_on_count);
        setv(D[8], (c13->status == "FAIL" || c14->status == "FAIL") ? "FAIL" : "PASS", m9);
        const auto* c15 = ksv("KSV-015"); const auto* c11 = ksv("KSV-011");
        const std::string m10 = "CC7/CC11==0 carry-over notes=" + std::to_string(in.smf->summary.silent_cc11_carry_over_notes) +
                                ", intentional in-section fade notes allowed=" + std::to_string(in.smf->summary.in_section_fade_zero_notes) +
                                ", unclosed sustain channels=" + std::to_string(in.smf->summary.unclosed_sustain_channels);
        setv(D[9], (c15->status == "FAIL" || c11->status == "FAIL") ? "FAIL" : (c15->status == "WARN" ? "WARN" : "PASS"), m10);
        setv(D[11], in.smf->verdict == "FAIL" ? "FAIL" : (in.smf->verdict == "WARN" ? "WARN" : "PASS"),
             "KSV-001..020 verdict " + in.smf->verdict + " (fail=" + std::to_string(in.smf->summary.fail_count) +
                 ", warn=" + std::to_string(in.smf->summary.warn_count) + ")");
    }
    // 11 melodic intro/ending preservation
    {
        uint32_t unprotected = 0, melodic = 0;
        for (const auto& s : rep.fidelity_ledger.sections) {
            const bool ie = s.section <= uasf::SectionType::Intro3 || (s.section >= uasf::SectionType::Ending1 && s.section <= uasf::SectionType::Ending3);
            if (!ie || s.source_notes == 0) continue;
            ++melodic;
            if (!s.melodic_protection_applied) ++unprotected;
        }
        const std::string m = "melodic Intro/Ending sections=" + std::to_string(melodic) + ", without melodic protection=" + std::to_string(unprotected);
        setv(D[10], unprotected ? "WARN" : "PASS", m);
    }
    // 13 honest mode separation / epistemic status
    {
        std::string m = "hardwareVerified=" + std::string(in.hardware_verified ? "true" : "false") + ", l3Status=" + in.l3_status +
                        ", requested=" + in.requested_mode + ", effective=" + in.effective_mode +
                        ", sidecars match final style=" + (in.sidecars_match_final_style ? "yes" : "no");
        const bool bad = in.hardware_verified || in.l3_status != "NOT_TESTED" || (!in.sidecars_match_final_style);
        setv(D[12], bad ? "FAIL" : "PASS", m);
    }

    bool anyFail = false, anyWarn = false;
    for (const auto& d : D) {
        if (d.verdict == "FAIL") { anyFail = true; if (d.critical) R.reject_reasons.push_back(std::to_string(d.index) + ":" + d.id); }
        else if (d.verdict == "WARN") anyWarn = true;
    }
    R.verdict = !R.reject_reasons.empty() ? "REJECT" : (anyFail ? "REVIEW" : (anyWarn ? "ACCEPT_WITH_WARNINGS" : "ACCEPT"));
    return R;
}

inline std::string formatGateJson(const GateReport& r) {
    auto esc = [](const std::string& s) { return validator::validator_detail::jesc(s); };
    std::ostringstream o;
    o << "{\n  \"schema\": \"aiarranger-independent-acceptance/1\",\n  \"hardwareVerified\": false,\n  \"l3Status\": \"NOT_TESTED\",\n"
      << "  \"offlineSoftwareEvidenceOnly\": true,\n  \"compositeScore\": null,\n"
      << "  \"verdict\": \"" << r.verdict << "\",\n  \"modeLabel\": \"" << esc(r.mode_label) << "\",\n"
      << "  \"sourceIdentity\": {\"value\": " << r.source_identity << ", \"reference\": \"" << r.source_identity_reference
      << "\", \"unconditionedDiagnostic\": " << r.source_identity_unconditioned << ", \"matchedFallbackSections\": " << r.matched_fallback_sections << "},\n"
      << "  \"rejectReasons\": [";
    for (size_t i = 0; i < r.reject_reasons.size(); ++i) o << (i ? ", " : "") << "\"" << esc(r.reject_reasons[i]) << "\"";
    o << "],\n  \"sectionPairs\": [";
    auto comp = [](const FingerprintComponents& c) {
        std::ostringstream x;
        x << "{\"onset\": " << c.onset << ", \"low_onset\": " << c.low_onset << ", \"pitch_class\": " << c.pitch_class
          << ", \"density\": " << c.density << ", \"channel_count\": " << c.channel_count << ", \"total\": " << c.total << "}";
        return x.str();
    };
    for (size_t i = 0; i < r.section_pairs.size(); ++i) {
        const auto& p = r.section_pairs[i];
        o << (i ? ",\n    " : "\n    ") << "{\"a\": \"" << p.a << "\", \"b\": \"" << p.b << "\", \"collapsedMatched\": "
          << (p.collapsed_matched ? "true" : "false") << ", \"collapsedUnconditioned\": " << (p.collapsed_unconditioned ? "true" : "false")
          << ", \"sourceUnconditioned\": " << comp(p.raw_a_b) << ", \"sourceMatched\": " << comp(p.matched_a_b)
          << ", \"output\": " << comp(p.output_a_b) << "}";
    }
    o << (r.section_pairs.empty() ? "" : "\n  ") << "],\n  \"dimensions\": [\n";
    for (size_t i = 0; i < r.dimensions.size(); ++i) {
        const auto& d = r.dimensions[i];
        o << "    {\"index\": " << d.index << ", \"id\": \"" << d.id << "\", \"verdict\": \"" << d.verdict << "\", \"critical\": "
          << (d.critical ? "true" : "false") << ", \"detail\": \"" << esc(d.detail) << "\"}" << (i + 1 < r.dimensions.size() ? "," : "") << "\n";
    }
    o << "  ]\n}\n";
    return o.str();
}

inline std::string formatGateMarkdown(const GateReport& r) {
    std::ostringstream o;
    o << "## Independent Musical Acceptance Gate (P7-M7)\n\n- Verdict: **" << r.verdict << "** (no composite score; offline software evidence, not audible proof; hardwareVerified=false, l3Status=NOT_TESTED)\n"
      << "- Source identity vs " << r.source_identity_reference << ": " << r.source_identity << " (output stage: " << r.mode_label << ")\n\n"
      << "| # | Dimension | Verdict | Critical | Detail |\n|---|---|---|---|---|\n";
    for (const auto& d : r.dimensions)
        o << "| " << d.index << " | `" << d.id << "` | " << d.verdict << " | " << (d.critical ? "yes" : "no") << " | " << d.detail << " |\n";
    return o.str();
}

}  // namespace ai_arranger::exporters::korg::quality

#endif  // AI_ARRANGER_EXPORTERS_KORG_INDEPENDENT_ACCEPTANCE_GATE_H
