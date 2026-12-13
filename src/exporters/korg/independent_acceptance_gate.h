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
#include "exporters/korg/groove_normalizer.h"
#include "exporters/korg/pa5x_smf_validator.h"
#include "exporters/korg/section_fingerprint.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <locale>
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
    bool sound_matching_disabled = false;            // explicit --no-auto-sound-map override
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
    // Additive Dim #7 explanatory decomposition & common-reference comparison (never alters verdict).
    FingerprintComponents common_ref_a_b;                     // CV1-matched source normalized to common reference chord
    bool collapsed_common_reference = false;                  // diagnostic only: output vs common-reference source
    FingerprintComponentDeltas matched_to_output_deltas;      // output - matched weighted component deltas
    FingerprintComponentDeltas common_ref_to_output_deltas;   // output - common_ref weighted component deltas
    CollapseDriverClass collapse_driver = CollapseDriverClass::None;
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
    // Additive Dim #7 explanatory summary (never alters authoritative verdict).
    double source_identity_common_reference = 0.0;
    uint32_t dim7_collapsed_common_reference = 0;
    double dim7_max_delta_common_reference = 0.0;
    uint32_t dim7_pitch_only_collapsed = 0;
    uint32_t dim7_rhythmic_or_density_collapsed = 0;
    uint32_t dim7_mixed_collapsed = 0;
    uint32_t dim7_empty_output_collapsed = 0;
    uint32_t dim7_tracks_excluded_by_conflict = 0;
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
    auto srcFpCommonRef = fingerprintSourceCommonReference(*in.source, 1);
    std::vector<SectionFingerprint> srcFpCommonRefUncond;
    bool builtCommonRefUncond = false;
    for (size_t i = 0; i < srcFp.size() && i < srcFpRaw.size(); ++i)
        if (srcFp[i].note_count == 0 && srcFpRaw[i].note_count > 0) {
            const auto m = srcFp[i];
            srcFp[i] = srcFpRaw[i];
            srcFp[i].cv_index = 0;
            srcFp[i].tracks_total = m.tracks_total;
            srcFp[i].tracks_excluded_by_mask = m.tracks_excluded_by_mask;
            srcFp[i].tracks_excluded_by_conflict = m.tracks_excluded_by_conflict;
            ++R.matched_fallback_sections;
            if (!builtCommonRefUncond) {
                srcFpCommonRefUncond = fingerprintSourceCommonReference(*in.source, 0);
                builtCommonRefUncond = true;
            }
            if (i < srcFpCommonRef.size() && i < srcFpCommonRefUncond.size()) {
                srcFpCommonRef[i] = srcFpCommonRefUncond[i];
                srcFpCommonRef[i].cv_index = 0;
                srcFpCommonRef[i].tracks_total = m.tracks_total;
                srcFpCommonRef[i].tracks_excluded_by_mask = m.tracks_excluded_by_mask;
                srcFpCommonRef[i].tracks_excluded_by_conflict = m.tracks_excluded_by_conflict;
            }
        }
    for (const auto& f : srcFp) {
        R.dim7_tracks_excluded_by_conflict += f.tracks_excluded_by_conflict;
    }

    // 1 source_event_conservation (+ non-circular identity)
    {
        const auto rt = validateSourceRoundTrip(rep.fidelity_ledger);
        const uint64_t emitted = countKorgStyleNoteOns(*in.final_style);
        double sum = 0, sumRaw = 0, sumCommonRef = 0; int n = 0;
        for (const auto& s : srcFp) for (const auto& o : outFp)
            if (s.base == o.base && s.note_count > 0) {
                sum += fingerprintSimilarity(s, o);
                for (const auto& rw : srcFpRaw) if (rw.base == s.base) { sumRaw += fingerprintSimilarity(rw, o); break; }
                for (const auto& cr : srcFpCommonRef) if (cr.base == s.base) { sumCommonRef += fingerprintSimilarity(cr, o); break; }
                ++n; break;
            }
        R.source_identity = n ? sum / n : 0.0;
        R.source_identity_unconditioned = n ? sumRaw / n : 0.0;
        R.source_identity_common_reference = n ? sumCommonRef / n : 0.0;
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
        // CCR-02/04: Scan final_style directly for active note-bearing channels (ch 8..15) lacking tick-0 (CC0,CC32,PC).
        uint32_t activeMissingBankPc = 0;
        for (const auto& el : in.final_style->elements) {
            std::set<uint8_t> activeChs;
            std::map<uint8_t, uint8_t> bankBits; // bit0=CC0, bit1=CC32, bit2=PC
            for (const auto& e : el.events) {
                const uint8_t hi = e.status & 0xF0u;
                const uint8_t ch = e.status & 0x0Fu;
                if (ch < 8 || ch > 15) continue;
                if (hi == 0x90u && e.d2 > 0) activeChs.insert(ch);
                if (e.tick == 0) {
                    if (hi == 0xB0u && e.d1 == 0) bankBits[ch] |= 1u;
                    else if (hi == 0xB0u && e.d1 == 32) bankBits[ch] |= 2u;
                    else if (hi == 0xC0u) bankBits[ch] |= 4u;
                }
            }
            for (uint8_t ch : activeChs) {
                if ((bankBits[ch] & 7u) != 7u) ++activeMissingBankPc;
            }
        }
        const std::string m2 = "family contaminations=" + std::to_string(conflict) + ", surfaced signal conflicts=" + std::to_string(surfaced) + ", uncalibrated EXACT claims=" + std::to_string(uncal);
        if (conflict) setv(D[1], "FAIL", m2); else if (uncal || surfaced) setv(D[1], "WARN", m2); else setv(D[1], "PASS", m2);
        const std::string m3 = "unresolved exported tracks=" + std::to_string(unres) + " (critical Bass/Drum=" + std::to_string(unresCrit) + "), active channels missing tick-0 Bank/PC=" + std::to_string(activeMissingBankPc);
        if (unresCrit || (activeMissingBankPc > 0 && !in.sound_matching_disabled && in.effective_mode != "reference" && in.effective_mode != "raw")) setv(D[2], "FAIL", m3);
        else if (unres || (activeMissingBankPc > 0 && !in.sound_matching_disabled)) setv(D[2], "WARN", m3);
        else setv(D[2], "PASS", m3);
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
        const auto colCommonRef = compareSectionDistinction(srcFpCommonRef, outFp);
        R.dim7_collapsed_common_reference = colCommonRef.collapsed_pairs;
        R.dim7_max_delta_common_reference = colCommonRef.max_delta;
        R.dim7_pitch_only_collapsed = col.pitch_only_collapsed_pairs;
        R.dim7_rhythmic_or_density_collapsed = col.rhythmic_or_density_collapsed_pairs;
        R.dim7_mixed_collapsed = col.mixed_collapsed_pairs;
        R.dim7_empty_output_collapsed = col.empty_output_collapsed_pairs;
        {
            std::map<std::string, const SectionFingerprint*> S, Sr, Sc, O;
            for (const auto& f : srcFp) if (!S.count(f.base)) S[f.base] = &f;
            for (const auto& f : srcFpRaw) if (!Sr.count(f.base)) Sr[f.base] = &f;
            for (const auto& f : srcFpCommonRef) if (!Sc.count(f.base)) Sc[f.base] = &f;
            for (const auto& f : outFp) if (!O.count(f.base)) O[f.base] = &f;
            for (const auto& p : col.pairs) {
                SectionPairDiagnostic d;
                d.a = p.a; d.b = p.b;
                d.matched_a_b = fingerprintComponents(*S[p.a], *S[p.b]);
                d.raw_a_b = fingerprintComponents(*Sr[p.a], *Sr[p.b]);
                d.output_a_b = fingerprintComponents(*O[p.a], *O[p.b]);
                const bool haveCommonRef = Sc.count(p.a) && Sc.count(p.b);
                d.common_ref_a_b = haveCommonRef
                                       ? fingerprintComponents(*Sc[p.a], *Sc[p.b])
                                       : d.matched_a_b;
                const bool commonRefBothEmpty = haveCommonRef
                                                    ? (Sc[p.a]->note_count == 0 && Sc[p.b]->note_count == 0)
                                                    : (S[p.a]->note_count == 0 && S[p.b]->note_count == 0);
                const bool outBothEmpty = (O[p.a]->note_count == 0 && O[p.b]->note_count == 0);
                d.collapsed_matched = p.collapsed;
                for (const auto& q : colRaw.pairs) if (q.a == p.a && q.b == p.b) d.collapsed_unconditioned = q.collapsed;
                for (const auto& q : colCommonRef.pairs) if (q.a == p.a && q.b == p.b) d.collapsed_common_reference = q.collapsed;
                d.matched_to_output_deltas = p.component_deltas;
                d.common_ref_to_output_deltas = fingerprintComponentDeltas(
                    d.common_ref_a_b, d.output_a_b, commonRefBothEmpty, outBothEmpty);
                d.collapse_driver = p.driver;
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
        m7.imbue(std::locale::classic());
        m7 << "compared pairs=" << col.compared_pairs << ", collapsed=" << col.collapsed_pairs << ", max similarity increase=" << col.max_delta;
        for (const auto& p : col.pairs) {
            if (p.collapsed) {
                m7 << "; " << p.a << "/" << p.b << " " << p.source_similarity << "->" << p.output_similarity
                   << " (" << collapseDriverClassName(p.driver);
                if (p.component_deltas.decomposition_applicable) {
                    m7 << ": pitchClassDelta=" << p.component_deltas.pitch_class_delta
                       << ", onsetDelta=" << p.component_deltas.onset_delta
                       << ", lowOnsetDelta=" << p.component_deltas.low_onset_delta
                       << ", densityDelta=" << p.component_deltas.density_delta
                       << ", channelCountDelta=" << p.component_deltas.channel_count_delta << ")";
                } else {
                    m7 << ": decompositionApplicable=false, bothOutputsEmpty="
                       << (p.component_deltas.both_outputs_empty ? "true" : "false")
                       << ", totalDelta=" << p.component_deltas.total_delta << ")";
                }
            }
        }
        m7 << " [source baseline = CV1-matched; unconditioned diagnostic: collapsed=" << colRaw.collapsed_pairs
           << ", max similarity increase=" << colRaw.max_delta << ", sections using raw fallback=" << R.matched_fallback_sections
           << "; common-reference explanatory diagnostic: collapsed=" << colCommonRef.collapsed_pairs
           << ", max similarity increase=" << colCommonRef.max_delta
           << ", drivers: pitch_only=" << col.pitch_only_collapsed_pairs
           << ", rhythmic_or_density=" << col.rhythmic_or_density_collapsed_pairs
           << ", mixed=" << col.mixed_collapsed_pairs
           << ", empty_output=" << col.empty_output_collapsed_pairs
           << ", tracks_excluded_by_conflict=" << R.dim7_tracks_excluded_by_conflict << "]";
        setv(D[6], col.collapsed_pairs ? "FAIL" : "PASS", m7.str());
    }
    // 8 chord_variation_fidelity (CCR-02/04: also catches minor-3rd-in-CV1 collapse on Major v1cv1..v4cv1)
    {
        bool jazz = false;
        for (const auto& r : in.mode_b_rule_ids) if (r.find("jazz_cv_melody_split") != std::string::npos) jazz = true;
        const bool allowed = in.user_jazz_opt_in || in.genre_evidence == "Jazz" || in.genre_evidence == "Unspecified";
        uint32_t minorInCv1Violations = 0;
        if (in.effective_mode != "reference" && in.effective_mode != "raw") {
            for (const auto& sec : in.source->sections) {
                if (sec.type < uasf::SectionType::Main1 || sec.type > uasf::SectionType::Main4) continue;
                bool hasMinorCasm = false;
                for (const auto& tr : sec.tracks) {
                    if (tr.is_drum || !tr.articulation.has_casm_meta) continue;
                    const uint8_t st = tr.articulation.source_chord_type;
                    if (st >= 0x08u && st <= 0x10u) { hasMinorCasm = true; break; }
                }
                if (!hasMinorCasm) continue;
                const char* m = korgMarkerFor(sec.type);
                if (!m) continue;
                for (const auto& el : in.final_style->elements) {
                    if (el.marker != m) continue;
                    uint32_t ebCount = 0, eCount = 0;
                    for (const auto& ev : el.events) {
                        const uint8_t hi = ev.status & 0xF0u;
                        const uint8_t ch = ev.status & 0x0Fu;
                        if (hi != 0x90u || ev.d2 == 0 || !isChordDriven(ch)) continue;
                        const int pc = ev.d1 % 12;
                        if (pc == 3) ++ebCount;
                        else if (pc == 4) ++eCount;
                    }
                    if (ebCount > 0 && eCount == 0) ++minorInCv1Violations;
                }
            }
        }
        const std::string m = std::string("jazz_cv_melody_split applied=") + (jazz ? "yes" : "no") +
                              ", genre evidence=" + in.genre_evidence +
                              ", minor-3rd-in-CV1 collapses=" + std::to_string(minorInCv1Violations);
        if ((jazz && !allowed) || minorInCv1Violations > 0) setv(D[7], "FAIL", m + (minorInCv1Violations ? " (minor-3rd-in-CV1 collapse)" : " (genre-inappropriate CV split)"));
        else setv(D[7], "PASS", m);
    }
    // 9 / 10 / 12 from the independent validator
    const auto ksv = [&](const char* id) -> const validator::CheckResult* { return in.smf ? in.smf->find(id) : nullptr; };
    if (!in.smf) {
        for (int i : {8, 9, 11}) setv(D[i], "FAIL", "independent Pa5X SMF validator result missing (fail-closed)");
    } else {
        const auto* c13 = ksv("KSV-013"); const auto* c14 = ksv("KSV-014"); const auto* c16 = ksv("KSV-016");
        const bool k16Bad = (c16 && c16->status != "PASS");
        const std::string m9 = "same-tick conflict groups=" + std::to_string(in.smf->summary.same_tick_cc_conflict_groups) +
                               ", controller-after-NoteOn=" + std::to_string(in.smf->summary.cc_after_note_on_count) +
                               ", KSV-016=" + (c16 ? c16->status : std::string("N/A"));
        const bool fail9 = (c13 && c13->status == "FAIL") || (c14 && c14->status == "FAIL") ||
                           (k16Bad && in.effective_mode != "reference" && in.effective_mode != "raw");
        setv(D[8], fail9 ? "FAIL" : (k16Bad ? "WARN" : "PASS"), m9);
        const auto* c15 = ksv("KSV-015"); const auto* c11 = ksv("KSV-011");
        const std::string m10 = "CC7/CC11==0 carry-over notes=" + std::to_string(in.smf->summary.silent_cc11_carry_over_notes) +
                                ", intentional in-section fade notes allowed=" + std::to_string(in.smf->summary.in_section_fade_zero_notes) +
                                ", unclosed sustain channels=" + std::to_string(in.smf->summary.unclosed_sustain_channels);
        setv(D[9], (c15->status == "FAIL" || c11->status == "FAIL") ? "FAIL" : (c15->status == "WARN" ? "WARN" : "PASS"), m10);
        const auto* c10 = ksv("KSV-010");
        const bool k10Fail = (c10 && c10->status == "FAIL");
        setv(D[11], (in.smf->verdict == "FAIL" || k10Fail) ? "FAIL" : (in.smf->verdict == "WARN" ? "WARN" : "PASS"),
             "KSV-001..020 verdict " + in.smf->verdict + " (KSV-010=" + (c10 ? c10->status : std::string("N/A")) +
                 ", fail=" + std::to_string(in.smf->summary.fail_count) +
                 ", warn=" + std::to_string(in.smf->summary.warn_count) + ")");
    }
    // 11 melodic intro/ending preservation (CCR-02/04/05 Round-3: explicit provenance flag + exact
    // per-source-track (tick, pitch) audit cross-verified against parsed output SMF + per-section rubato!)
    {
        uint32_t melodic = 0, pitchMismatches = 0, tempoDrops = 0;
        // Index per-source-track provenance audits by marker when populated by mapToKorg().
        std::map<std::string, std::vector<const Report::IntroEndingTrackPitchAudit*>> auditsByMarker;
        for (const auto& aud : rep.intro_ending_pitch_audits) {
            if (aud.selected) auditsByMarker[aud.marker].push_back(&aud);
        }
        const bool haveProvenanceAudits = rep.intro_ending_audit_populated || !rep.intro_ending_pitch_audits.empty();

        const uint32_t baseMpqn = (in.final_style && in.final_style->mpqn > 0)
            ? in.final_style->mpqn
            : ((in.source && in.source->tempo_bpm > 0)
                ? ((60'000'000u + in.source->tempo_bpm / 2) / in.source->tempo_bpm)
                : 500000u);
        const uint32_t dstPpqn = (in.final_style && in.final_style->ppqn > 0) ? in.final_style->ppqn : 384u;

        for (const auto& sec : in.source->sections) {
            const bool ie = (sec.type <= uasf::SectionType::Intro3) ||
                            (sec.type >= uasf::SectionType::Ending1 && sec.type <= uasf::SectionType::Ending3);
            if (!ie) continue;
            const char* m = korgMarkerFor(sec.type);
            if (!m) continue;
            // Per-section tempo preservation check using the EXACT SAME shared helper as
            // buildRubatoWarpMap() (same-tick deduplication keeping last + [0, len) clamp)
            // so the gate and warper can never disagree.
            if (!sec.tempos.empty()) {
                const uint32_t srcRes = sec.resolution > 0
                    ? sec.resolution
                    : (in.source->resolution > 0 ? in.source->resolution : 480u);
                const uint32_t num = sec.beats_per_bar > 0 ? sec.beats_per_bar : 4u;
                const uint32_t den = sec.beat_note > 0 ? sec.beat_note : 4u;
                const uint64_t barDst = static_cast<uint64_t>(dstPpqn) * 4ULL * num / den;
                const uint64_t lenDst64 = barDst * std::max<uint32_t>(1u, sec.bars);
                const uint32_t lenDst = (lenDst64 > std::numeric_limits<uint32_t>::max())
                    ? std::numeric_limits<uint32_t>::max()
                    : static_cast<uint32_t>(lenDst64);
                std::vector<std::pair<uint32_t, uint32_t>> secTemposDst;
                secTemposDst.reserve(sec.tempos.size());
                for (const auto& [srcTk, mpqn] : sec.tempos) {
                    const uint64_t dstTk = (static_cast<uint64_t>(srcTk) * dstPpqn + srcRes / 2u) / srcRes;
                    if (dstTk < lenDst && mpqn > 0u) {
                        secTemposDst.emplace_back(static_cast<uint32_t>(dstTk), mpqn);
                    }
                }
                if (sectionNeedsRubatoWarp(secTemposDst, lenDst, baseMpqn) &&
                    !rep.rubato_baked_markers.count(m)) {
                    ++tempoDrops;
                }
            }

            // Collect actual parsed output chord-driven pitch multisets and sorted (tick, pitch) pairs for marker `m`.
            std::map<uint8_t, std::array<uint32_t, 128>> actualOutByKch;
            std::map<uint8_t, std::vector<std::pair<uint32_t, uint8_t>>> actualTickPitchesByKch;
            for (const auto& el : in.final_style->elements) {
                if (el.marker != m) continue;
                for (const auto& ev : el.events) {
                    const uint8_t ch = ev.status & 0x0Fu;
                    if ((ev.status & 0xF0u) == 0x90u && ev.d2 > 0 && isChordDriven(ch) && ev.d1 < 128u) {
                        ++actualOutByKch[ch][ev.d1];
                        actualTickPitchesByKch[ch].emplace_back(ev.tick, ev.d1);
                    }
                }
            }
            for (auto& [ch, vec] : actualTickPitchesByKch) {
                (void)ch;
                std::sort(vec.begin(), vec.end());
            }

            if (haveProvenanceAudits) {
                const auto ait = auditsByMarker.find(m);
                const bool hasAuditedTracks = (ait != auditsByMarker.end() && !ait->second.empty());
                if (!hasAuditedTracks && actualOutByKch.empty()) continue;
                ++melodic;
                bool secMismatch = false;
                std::map<uint8_t, std::array<uint32_t, 128>> auditSumByKch;
                std::map<uint8_t, std::vector<std::pair<uint32_t, uint8_t>>> auditTickPitchesByKch;
                bool haveTickPitches = false;
                if (hasAuditedTracks) {
                    for (const auto* aud : ait->second) {
                        // Per-source-track exact multiset & (tick, pitch) equality (catches P2-1 minor/reallocated,
                        // P2-2 MegaVoice 72..83, and P2-3 shared-channel cross-track pitch swaps!).
                        if (aud->expected_pitches != aud->emitted_pitches ||
                            aud->expected_tick_pitches != aud->emitted_tick_pitches) {
                            secMismatch = true;
                        }
                        if (!aud->emitted_tick_pitches.empty() || !aud->expected_tick_pitches.empty()) {
                            haveTickPitches = true;
                        }
                        if (isChordDriven(aud->target_channel)) {
                            auto& acc = auditSumByKch[aud->target_channel];
                            for (size_t p = 0; p < 128u; ++p) {
                                acc[p] += aud->emitted_pitches[p];
                            }
                            auto& tp = auditTickPitchesByKch[aud->target_channel];
                            tp.insert(tp.end(), aud->emitted_tick_pitches.begin(), aud->emitted_tick_pitches.end());
                        }
                    }
                    for (auto& [ch, vec] : auditTickPitchesByKch) {
                        (void)ch;
                        std::sort(vec.begin(), vec.end());
                    }
                }
                // Cross-verify both per-channel pitch totals AND exact sorted (tick, pitch) pairs against
                // actual parsed output SMF (catches post-mapToKorg mutations, serialization drift, and
                // cross-track pitch swaps at different ticks on a shared channel!).
                if (auditSumByKch != actualOutByKch) {
                    secMismatch = true;
                }
                if (haveTickPitches && auditTickPitchesByKch != actualTickPitchesByKch) {
                    secMismatch = true;
                }
                if (secMismatch) ++pitchMismatches;
            } else {
                // Fallback only when a synthetic caller passes an unpopulated Report{} without running mapToKorg().
                std::map<uint8_t, std::array<uint32_t, 128>> srcCountsByKch;
                for (const auto& tr : sec.tracks) {
                    if (tr.is_drum) continue;
                    const uint8_t dest = (tr.articulation.has_casm_meta && tr.articulation.dest_channel <= 15)
                                             ? tr.articulation.dest_channel : tr.midi_channel;
                    const uint8_t kch = korgChannelFor(dest);
                    if (kch == 0xFF || !isChordDriven(kch)) continue;
                    for (const auto& ev : tr.events) {
                        if (ev.type != uasf::MidiEventType::NoteOn || ev.data2 == 0) continue;
                        if (ev.data1 <= kChordEventNoteMax || ev.data1 >= 128u) continue;
                        ++srcCountsByKch[kch][ev.data1];
                    }
                }
                if (srcCountsByKch.empty()) continue;
                ++melodic;
                if (srcCountsByKch != actualOutByKch) {
                    ++pitchMismatches;
                }
            }
        }
        const std::string m = "melodic Intro/Ending sections=" + std::to_string(melodic) +
                              ", pitch_rewrites=" + std::to_string(pitchMismatches) +
                              ", flattened_tempo_curves=" + std::to_string(tempoDrops);
        if ((pitchMismatches > 0 || tempoDrops > 0) && in.effective_mode != "reference" && in.effective_mode != "raw") setv(D[10], "FAIL", m);
        else if (pitchMismatches > 0 || tempoDrops > 0) setv(D[10], "WARN", m);
        else setv(D[10], "PASS", m);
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
    auto fin = [](double v) { return std::isfinite(v) ? v : 0.0; };
    std::ostringstream o;
    o.imbue(std::locale::classic());
    o << "{\n  \"schema\": \"aiarranger-independent-acceptance/1\",\n  \"hardwareVerified\": false,\n  \"l3Status\": \"NOT_TESTED\",\n"
      << "  \"offlineSoftwareEvidenceOnly\": true,\n  \"compositeScore\": null,\n"
      << "  \"verdict\": \"" << r.verdict << "\",\n  \"modeLabel\": \"" << esc(r.mode_label) << "\",\n"
      << "  \"sourceIdentity\": {\"value\": " << fin(r.source_identity) << ", \"reference\": \"" << r.source_identity_reference
      << "\", \"unconditionedDiagnostic\": " << fin(r.source_identity_unconditioned)
      << ", \"commonReferenceDiagnostic\": " << fin(r.source_identity_common_reference)
      << ", \"matchedFallbackSections\": " << r.matched_fallback_sections << "},\n"
      << "  \"dim7ExplanatorySummary\": {\"collapsedCommonReference\": " << r.dim7_collapsed_common_reference
      << ", \"maxDeltaCommonReference\": " << fin(r.dim7_max_delta_common_reference)
      << ", \"pitchOnlyCollapsed\": " << r.dim7_pitch_only_collapsed
      << ", \"rhythmicOrDensityCollapsed\": " << r.dim7_rhythmic_or_density_collapsed
      << ", \"mixedCollapsed\": " << r.dim7_mixed_collapsed
      << ", \"emptyOutputCollapsed\": " << r.dim7_empty_output_collapsed
      << ", \"tracksExcludedByConflict\": " << r.dim7_tracks_excluded_by_conflict << "},\n"
      << "  \"rejectReasons\": [";
    for (size_t i = 0; i < r.reject_reasons.size(); ++i) o << (i ? ", " : "") << "\"" << esc(r.reject_reasons[i]) << "\"";
    o << "],\n  \"sectionPairs\": [";
    auto comp = [&fin](const FingerprintComponents& c) {
        std::ostringstream x;
        x.imbue(std::locale::classic());
        x << "{\"onset\": " << fin(c.onset) << ", \"low_onset\": " << fin(c.low_onset) << ", \"pitch_class\": " << fin(c.pitch_class)
          << ", \"density\": " << fin(c.density) << ", \"channel_count\": " << fin(c.channel_count) << ", \"total\": " << fin(c.total) << "}";
        return x.str();
    };
    auto deltas = [&fin](const FingerprintComponentDeltas& d) {
        std::ostringstream x;
        x.imbue(std::locale::classic());
        x << "{\"onsetDelta\": " << fin(d.onset_delta) << ", \"lowOnsetDelta\": " << fin(d.low_onset_delta)
          << ", \"pitchClassDelta\": " << fin(d.pitch_class_delta) << ", \"densityDelta\": " << fin(d.density_delta)
          << ", \"channelCountDelta\": " << fin(d.channel_count_delta) << ", \"totalDelta\": " << fin(d.total_delta)
          << ", \"decompositionApplicable\": " << (d.decomposition_applicable ? "true" : "false")
          << ", \"bothOutputsEmpty\": " << (d.both_outputs_empty ? "true" : "false") << "}";
        return x.str();
    };
    for (size_t i = 0; i < r.section_pairs.size(); ++i) {
        const auto& p = r.section_pairs[i];
        o << (i ? ",\n    " : "\n    ") << "{\"a\": \"" << p.a << "\", \"b\": \"" << p.b << "\", \"collapsedMatched\": "
          << (p.collapsed_matched ? "true" : "false") << ", \"collapsedUnconditioned\": " << (p.collapsed_unconditioned ? "true" : "false")
          << ", \"collapsedCommonReference\": " << (p.collapsed_common_reference ? "true" : "false")
          << ", \"collapseDriver\": \"" << collapseDriverClassName(p.collapse_driver) << "\""
          << ", \"sourceUnconditioned\": " << comp(p.raw_a_b) << ", \"sourceMatched\": " << comp(p.matched_a_b)
          << ", \"sourceCommonReference\": " << comp(p.common_ref_a_b)
          << ", \"output\": " << comp(p.output_a_b)
          << ", \"matchedToOutputDeltas\": " << deltas(p.matched_to_output_deltas)
          << ", \"commonReferenceToOutputDeltas\": " << deltas(p.common_ref_to_output_deltas) << "}";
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
