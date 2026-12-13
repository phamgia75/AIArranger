#ifndef AI_ARRANGER_EXPORTERS_KORG_STYLE_CORRECTION_PROPOSER_H
#define AI_ARRANGER_EXPORTERS_KORG_STYLE_CORRECTION_PROPOSER_H

// Mission 3 Slice M3-2: Verifiable Auto-Correction Proposal Engine & Opt-In
// Apply-and-Score Loop.
//
// Constitutional Rule (ADR-P5-003..005):
//   "Proposer proposes. Deterministic engine enforces. Independent Gates validate.
//    Zero regression or fail-closed rollback. User retains control."
//
// Architectural Invariants:
//   - Strictly opt-in (default OFF in all callers).
//   - Header-only portable C++20, ODR-safe, deterministic ordering, classic C locale.
//   - Zone-A pure: ZERO dependencies on src/media/ or external audio libraries;
//     optional native .stg NF-07 validation callback and optional acoustic metrics
//     POD are injected solely at the CLI / caller boundary.
//   - Offline software verification only: hardwareVerified=false, l3Status=NOT_TESTED,
//     NATIVE_SOUND_WRITE_HOLD=ACTIVE. Zero network calls, zero User-bank writes,
//     zero unverified hardware addresses, zero host paths in serialized outputs.

#include "engine/uasf/types.h"
#include "exporters/korg/conversion_manifest.h"
#include "exporters/korg/fidelity_ledger.h"
#include "exporters/korg/genos_to_korg.h"
#include "exporters/korg/independent_acceptance_gate.h"
#include "exporters/korg/korg_style_smf.h"
#include "exporters/korg/musical_quality_analyzer.h"
#include "exporters/korg/pa5x_smf_validator.h"
#include "exporters/korg/style_enhancer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <iomanip>
#include <limits>
#include <locale>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace ai_arranger::exporters::korg {

using KorgStyle = Style;
using UasfStyle = uasf::StyleDefinition;

inline constexpr const char* kCorrectionProposalsSchema = "aiarranger-correction-proposals/1";
inline constexpr const char* kCorrectionEpistemicNotice =
    "OFFLINE SOFTWARE VERIFICATION ONLY — hardwareVerified=false, l3Status=NOT_TESTED, NATIVE_SOUND_WRITE_HOLD=ACTIVE";

enum class ProposalRiskTier : uint8_t {
    Tier0_DiagnosticOnly = 0, // Never mutates MIDI/STG (source sparsity, soundmap, DNC, single-CV advisories)
    Tier1_SafeHygiene    = 1, // Zero-note-loss CC/controller/de-click hygiene
    Tier2_BoundedMusical = 2, // Bounded reversible pitch/velocity relief guarded by KSV + 13-Dim + MQ
    Tier3_Structural     = 3  // Structural / multi-CV / soundmap override (explicit opt-in / review)
};

inline const char* proposalRiskTierName(ProposalRiskTier tier) noexcept {
    switch (tier) {
        case ProposalRiskTier::Tier0_DiagnosticOnly: return "Tier0_DiagnosticOnly";
        case ProposalRiskTier::Tier1_SafeHygiene:    return "Tier1_SafeHygiene";
        case ProposalRiskTier::Tier2_BoundedMusical: return "Tier2_BoundedMusical";
        case ProposalRiskTier::Tier3_Structural:     return "Tier3_Structural";
    }
    return "Tier0_DiagnosticOnly";
}

enum class ProposalActionType : uint8_t {
    // Tier 1: Safe Hygiene
    FIX_LOOP_CC11_DECLICK = 0,
    FIX_ENDING_CC11_SNAPBACK,
    // Tier 2: Bounded Musical
    FIX_BASS_REGISTER_FLOOR,
    FIX_PIANO_MUD_CLUSTER,
    FIX_BASS_KEYS_LOW_OVERLAP,
    FIX_FILL_TURNAROUND_CRESCENDO,
    FIX_FLAT_DRUM_DYNAMICS,
    FIX_VARIATION_ENERGY_ARC,
    // Tier 0: Diagnostic-only advisories (never mutates)
    ADVISORY_SOUNDMAP_CONFLICT_OR_FALLBACK,
    ADVISORY_SOURCE_ABSENT_DRUM,
    ADVISORY_MEGAVOICE_DNC_GUIDANCE,
    ADVISORY_SINGLE_CV_SHADOWED
};

inline const char* proposalActionTypeName(ProposalActionType act) noexcept {
    switch (act) {
        case ProposalActionType::FIX_LOOP_CC11_DECLICK:                  return "FIX_LOOP_CC11_DECLICK";
        case ProposalActionType::FIX_ENDING_CC11_SNAPBACK:               return "FIX_ENDING_CC11_SNAPBACK";
        case ProposalActionType::FIX_BASS_REGISTER_FLOOR:                return "FIX_BASS_REGISTER_FLOOR";
        case ProposalActionType::FIX_PIANO_MUD_CLUSTER:                  return "FIX_PIANO_MUD_CLUSTER";
        case ProposalActionType::FIX_BASS_KEYS_LOW_OVERLAP:              return "FIX_BASS_KEYS_LOW_OVERLAP";
        case ProposalActionType::FIX_FILL_TURNAROUND_CRESCENDO:          return "FIX_FILL_TURNAROUND_CRESCENDO";
        case ProposalActionType::FIX_FLAT_DRUM_DYNAMICS:                 return "FIX_FLAT_DRUM_DYNAMICS";
        case ProposalActionType::FIX_VARIATION_ENERGY_ARC:               return "FIX_VARIATION_ENERGY_ARC";
        case ProposalActionType::ADVISORY_SOUNDMAP_CONFLICT_OR_FALLBACK: return "ADVISORY_SOUNDMAP_CONFLICT_OR_FALLBACK";
        case ProposalActionType::ADVISORY_SOURCE_ABSENT_DRUM:            return "ADVISORY_SOURCE_ABSENT_DRUM";
        case ProposalActionType::ADVISORY_MEGAVOICE_DNC_GUIDANCE:        return "ADVISORY_MEGAVOICE_DNC_GUIDANCE";
        case ProposalActionType::ADVISORY_SINGLE_CV_SHADOWED:            return "ADVISORY_SINGLE_CV_SHADOWED";
    }
    return "ADVISORY_SOUNDMAP_CONFLICT_OR_FALLBACK";
}

// Generic optional external acoustic metrics POD (zero Zone A coupling to any audio library).
struct AcousticMetricsSnapshot {
    bool present = false;
    double low_mud_ratio = 0.0;
    double loop_wrap_jump_db = 0.0;
    bool clipping = false;
};

struct CorrectionProposal {
    std::string      proposal_id;
    std::string      action_type;
    ProposalActionType action_enum = ProposalActionType::ADVISORY_SOUNDMAP_CONFLICT_OR_FALLBACK;
    ProposalRiskTier risk_tier = ProposalRiskTier::Tier0_DiagnosticOnly;
    int              priority_rank = 100;
    std::string      trigger_diagnostic;
    std::string      section_marker = "STYLE";
    uint8_t          korg_ch = 0xFF;
    std::string      parameter_summary;
    std::string      rationale;
    bool             auto_applicable = false;
    bool             reversible = false;
};

enum class ProposalOutcomeStatus : uint8_t {
    ProposedOnly = 0,
    Accepted,
    RejectedRegression,
    RejectedNoGain,
    RejectedValidationFailed,
    SkippedDiagnosticOnly
};

inline const char* proposalOutcomeStatusName(ProposalOutcomeStatus status) noexcept {
    switch (status) {
        case ProposalOutcomeStatus::ProposedOnly:             return "ProposedOnly";
        case ProposalOutcomeStatus::Accepted:                 return "Accepted";
        case ProposalOutcomeStatus::RejectedRegression:       return "RejectedRegression";
        case ProposalOutcomeStatus::RejectedNoGain:           return "RejectedNoGain";
        case ProposalOutcomeStatus::RejectedValidationFailed: return "RejectedValidationFailed";
        case ProposalOutcomeStatus::SkippedDiagnosticOnly:    return "SkippedDiagnosticOnly";
    }
    return "ProposedOnly";
}

struct ProposalVerificationRecord {
    std::string           proposal_id;
    std::string           action_type;
    ProposalOutcomeStatus status = ProposalOutcomeStatus::ProposedOnly;
    std::string           reason;
    uint32_t              before_ksv_fails = 0;
    uint32_t              after_ksv_fails = 0;
    uint32_t              before_ksv_warns = 0;
    uint32_t              after_ksv_warns = 0;
    std::string           before_gate_verdict;
    std::string           after_gate_verdict;
    double                before_source_identity = 0.0;
    double                after_source_identity = 0.0;
    double                before_mq_score = 0.0;
    double                after_mq_score = 0.0;
    double                before_target_metric = 0.0;
    double                after_target_metric = 0.0;
    bool                  native_stg_checked = false;
    bool                  native_stg_ok = true;
};

struct CorrectionStyleSummary {
    uint32_t    element_count = 0;
    uint64_t    note_on_count = 0;
    uint32_t    ksv_fails = 0;
    uint32_t    ksv_warns = 0;
    std::string ksv_verdict;
    std::string gate_verdict;
    double      source_identity = 0.0;
    uint32_t    dim7_collapsed_common_reference = 0;
    std::string dim11_verdict;
    double      mq_overall_score = 0.0;
    uint32_t    abrupt_loop_cc11_jumps = 0;
    uint32_t    ending_cc11_snapbacks = 0;
    uint32_t    bass_below_e1_notes = 0;
    uint32_t    piano_mud_clusters = 0;
    uint32_t    bass_keys_overlap_count = 0;
    uint32_t    fill_decrescendo_count = 0;
    double      worst_fill_turnaround_delta = 0.0;
};

struct CorrectionRunReport {
    std::string                             schema = kCorrectionProposalsSchema;
    std::string                             style_name;
    bool                                    applied = false;
    bool                                    hardware_verified = false;
    std::string                             l3_status = "NOT_TESTED";
    std::string                             epistemic_notice = kCorrectionEpistemicNotice;
    CorrectionStyleSummary                  baseline_summary;
    CorrectionStyleSummary                  final_summary;
    std::vector<CorrectionProposal>         proposals;
    std::vector<ProposalVerificationRecord> verifications;
    uint32_t                                accepted_count = 0;
    uint32_t                                rejected_count = 0;
    uint32_t                                advisory_count = 0;
};

// Optional native .stg NF-07 validation callback injected at the CLI / caller boundary.
using NativeStgValidateFn = std::function<bool(const KorgStyle&, std::string& out_error)>;

// Optional custom transform override hook (used in adversarial rollback unit tests).
// Return true if the hook handled the proposal (mutated or deliberately no-op'd candidate).
using CustomProposalTransformFn = std::function<bool(const CorrectionProposal&, KorgStyle& candidate)>;

struct CorrectionAnalysisContext {
    const UasfStyle*                     source = nullptr;
    const KorgStyle*                     baseline = nullptr;
    const Report*                        map_report = nullptr;
    const quality::GateReport*           gate_report = nullptr;
    const validator::Result*             smf_result = nullptr;
    const quality::MusicalQualityReport* mq_report = nullptr;
    const ConversionManifest*            manifest = nullptr;
    AcousticMetricsSnapshot              acoustic_metrics{};
    std::string                          style_name;
    std::string                          requested_mode = "faithful";
    std::string                          effective_mode = "faithful";
    std::string                          genre_evidence = "Unspecified";
    bool                                 break_withheld_by_policy = false;
    bool                                 sound_matching_disabled = false;
    std::set<uint8_t>                    locked_channels;
};

struct CorrectionEvalOptions {
    bool                      dry_run = false;
    bool                      require_strict_gain = true;
    NativeStgValidateFn       native_stg_validate;
    CustomProposalTransformFn custom_transform;
};

struct CorrectionEvalResult {
    bool                ok = true;
    std::string         error;
    KorgStyle           final_style;
    CorrectionRunReport report;
};

namespace correction_proposer_detail {

inline double safeFinite(double v, double fallback = 0.0) noexcept {
    return std::isfinite(v) ? v : fallback;
}

inline std::string fmtFixed(double v, int prec = 2) {
    std::ostringstream o;
    o.imbue(std::locale::classic());
    o << std::fixed << std::setprecision(prec) << safeFinite(v);
    return o.str();
}

inline std::string sanitizeStyleBasename(std::string_view raw) {
    if (raw.empty()) return "unnamed_style";
    size_t pos = raw.find_last_of("/\\");
    std::string_view base = (pos == std::string_view::npos) ? raw : raw.substr(pos + 1u);
    if (base.empty()) return "unnamed_style";
    return manifest_detail::sanitizeOneLine(base);
}

inline bool isIntroMarker(std::string_view m) noexcept {
    return m.size() == 5u && m[0] == 'i' && m[1] >= '1' && m[1] <= '3' &&
           m[2] == 'c' && m[3] == 'v' && m[4] >= '1' && m[4] <= '2';
}

inline bool isEndingMarker(std::string_view m) noexcept {
    return m.size() == 5u && m[0] == 'e' && m[1] >= '1' && m[1] <= '3' &&
           m[2] == 'c' && m[3] == 'v' && m[4] >= '1' && m[4] <= '2';
}

inline bool isIntroOrEndingMarker(std::string_view m) noexcept {
    return isIntroMarker(m) || isEndingMarker(m);
}

inline bool isFillMarker(std::string_view m) noexcept {
    return m.size() == 5u && m[0] == 'f' && m[1] >= '1' && m[1] <= '4' &&
           m[2] == 'c' && m[3] == 'v' && m[4] >= '1' && m[4] <= '2';
}

inline bool isVariationMarker(std::string_view m) noexcept {
    return m.size() == 5u && m[0] == 'v' && m[1] >= '1' && m[1] <= '4' &&
           m[2] == 'c' && m[3] == 'v' && m[4] >= '1' && m[4] <= '6';
}

inline int dimVerdictRank(std::string_view v) noexcept {
    if (v == "PASS") return 2;
    if (v == "WARN") return 1;
    return 0; // FAIL or unknown
}

inline int gateVerdictRank(std::string_view v) noexcept {
    if (v == "ACCEPT") return 3;
    if (v == "ACCEPT_WITH_WARNINGS") return 2;
    if (v == "REVIEW") return 1;
    return 0; // REJECT
}

inline uint64_t countStyleNoteOns(const Style& s) noexcept {
    uint64_t n = 0;
    for (const auto& el : s.elements) {
        for (const auto& ev : el.events) {
            if ((ev.status & 0xF0u) == 0x90u && ev.d2 > 0u) ++n;
        }
    }
    return n;
}

inline std::string channelLabel(uint8_t ch) {
    if (ch == 0xFFu) return "ALL";
    return "ch" + std::to_string(static_cast<unsigned>(ch));
}

inline std::string makeProposalId(ProposalActionType act,
                                  const std::string& marker,
                                  uint8_t ch) {
    return std::string("P_") + proposalActionTypeName(act) + "_" +
           (marker.empty() ? std::string("STYLE") : marker) + "_" + channelLabel(ch);
}

struct Cc11Point {
    size_t   idx = 0;
    uint32_t tick = 0;
    uint8_t  val = 0;
};

inline std::vector<Cc11Point> extractChannelCc11(const Element& el, uint8_t ch) {
    std::vector<Cc11Point> seq;
    for (size_t idx = 0; idx < el.events.size(); ++idx) {
        const auto& ev = el.events[idx];
        if ((ev.status & 0xF0u) == 0xB0u && (ev.status & 0x0Fu) == ch && ev.d1 == 11u) {
            seq.push_back(Cc11Point{idx, ev.tick, static_cast<uint8_t>(ev.d2 & 0x7Fu)});
        }
    }
    return seq;
}

inline bool isPeriodicSidechainPump(const std::vector<Cc11Point>& seq, int jump_thresh) noexcept {
    if (seq.size() < 6u) return false;
    uint32_t earlier_large_jumps = 0u;
    uint32_t earlier_up_jumps = 0u;
    uint32_t earlier_down_jumps = 0u;
    for (size_t k = 1u; k + 1u < seq.size(); ++k) {
        const int step = static_cast<int>(seq[k].val) - static_cast<int>(seq[k - 1u].val);
        if (std::abs(step) >= jump_thresh) {
            ++earlier_large_jumps;
            if (step > 0) ++earlier_up_jumps;
            else ++earlier_down_jumps;
        }
    }
    return (earlier_large_jumps >= 4u && earlier_up_jumps >= 2u && earlier_down_jumps >= 2u);
}

inline bool hasAbruptLoopCc11JumpOn(const Element& el,
                                    uint8_t ch,
                                    int jump_thresh,
                                    uint8_t* out_prev_val = nullptr,
                                    uint8_t* out_last_val = nullptr,
                                    uint32_t* out_last_tick = nullptr) noexcept {
    if (isEndingMarker(el.marker) || el.length < 2u) return false;
    const auto seq = extractChannelCc11(el, ch);
    if (seq.size() < 2u) return false;
    if (isPeriodicSidechainPump(seq, jump_thresh)) return false;
    const auto& last = seq.back();
    const auto& prev = seq[seq.size() - 2u];
    const int abs_delta = std::abs(static_cast<int>(last.val) - static_cast<int>(prev.val));
    if (last.tick + 2u >= el.length && abs_delta >= jump_thresh && last.tick > prev.tick + 1u) {
        if (out_prev_val) *out_prev_val = prev.val;
        if (out_last_val) *out_last_val = last.val;
        if (out_last_tick) *out_last_tick = last.tick;
        return true;
    }
    return false;
}

inline uint32_t countAbruptLoopCc11Jumps(const Style& s, int jump_thresh = 48) noexcept {
    uint32_t count = 0u;
    for (const auto& el : s.elements) {
        if (isEndingMarker(el.marker) || el.length < 2u) continue;
        for (uint8_t ch = kBassCh; ch <= 15u; ++ch) {
            if (hasAbruptLoopCc11JumpOn(el, ch, jump_thresh)) ++count;
        }
    }
    return count;
}

inline bool hasEndingCc11SnapbackOn(const Element& el,
                                    uint8_t ch,
                                    uint8_t* out_prev_val = nullptr,
                                    uint8_t* out_last_val = nullptr,
                                    uint32_t* out_last_tick = nullptr) noexcept {
    if (!isEndingMarker(el.marker) || el.length < 2u) return false;
    const auto seq = extractChannelCc11(el, ch);
    if (seq.size() < 2u) return false;
    uint32_t last_note_on_tick = 0u;
    bool has_note_on = false;
    for (const auto& ev : el.events) {
        if ((ev.status & 0xF0u) == 0x90u && (ev.status & 0x0Fu) == ch && ev.d2 > 0u) {
            if (!has_note_on || ev.tick > last_note_on_tick) last_note_on_tick = ev.tick;
            has_note_on = true;
        }
    }
    const auto& last = seq.back();
    const auto& prev = seq[seq.size() - 2u];
    const bool trailing_fade_low = (prev.tick >= el.length / 2u && prev.val < 32u && prev.tick < last.tick);
    const bool boundary_snapback =
        (last.tick + 2u >= el.length && last.val >= 64u &&
         (static_cast<int>(last.val) - static_cast<int>(prev.val)) >= 32 &&
         (!has_note_on || last.tick > last_note_on_tick));
    if (trailing_fade_low && boundary_snapback) {
        if (out_prev_val) *out_prev_val = prev.val;
        if (out_last_val) *out_last_val = last.val;
        if (out_last_tick) *out_last_tick = last.tick;
        return true;
    }
    return false;
}

inline uint32_t countEndingCc11Snapbacks(const Style& s) noexcept {
    uint32_t count = 0u;
    for (const auto& el : s.elements) {
        if (!isEndingMarker(el.marker) || el.length < 2u) continue;
        for (uint8_t ch = kBassCh; ch <= 15u; ++ch) {
            if (hasEndingCc11SnapbackOn(el, ch)) ++count;
        }
    }
    return count;
}

inline bool isExemptLowRegisterAccompaniment(const Element& el, uint8_t ch, const Report* map_report) {
    using namespace quality::style_enhancer_detail;
    if (ch < kAcc1Ch || ch > 15u) return true;
    if (firstTick0Msb(el, ch) == 120) return true; // Drum/Perc kit bank
    return isExemptFromPianoMud(ch, firstTick0Pc(el, ch), map_report);
}

inline uint32_t countBassBelowE1InElement(const Element& el, uint8_t floor_midi = 28u) {
    using namespace quality::style_enhancer_detail;
    if (isIntroOrEndingMarker(el.marker)) return 0u;
    const auto notes = extractChannelNotes(el, kBassCh);
    uint32_t cnt = 0u;
    for (const auto& n : notes) {
        if (n.pitch < floor_midi) ++cnt;
    }
    return cnt;
}

inline uint32_t countBassBelowE1(const Style& s, uint8_t floor_midi = 28u) {
    uint32_t cnt = 0u;
    for (const auto& el : s.elements) {
        cnt += countBassBelowE1InElement(el, floor_midi);
    }
    return cnt;
}

inline uint32_t countPianoMudClustersOn(const Element& el,
                                        uint16_t ppqn,
                                        uint8_t ch,
                                        const Report* map_report,
                                        uint8_t ceil_midi = 48u) {
    using namespace quality::style_enhancer_detail;
    if (isIntroOrEndingMarker(el.marker)) return 0u;
    if (isExemptLowRegisterAccompaniment(el, ch, map_report)) return 0u;
    const auto notes = extractChannelNotes(el, ch);
    if (notes.size() < 2u) return 0u;
    const uint32_t onset_win = (ppqn >= 16u) ? (ppqn / 16u) : 1u;
    uint32_t clusters = 0u;
    size_t i = 0u;
    while (i < notes.size()) {
        const uint32_t t0 = notes[i].on_tick;
        size_t j = i;
        std::vector<uint8_t> low_pitches;
        while (j < notes.size() && (notes[j].on_tick - t0) <= onset_win) {
            if (notes[j].pitch < ceil_midi) low_pitches.push_back(notes[j].pitch);
            ++j;
        }
        if (low_pitches.size() >= 2u) {
            std::sort(low_pitches.begin(), low_pitches.end());
            for (size_t k = 1u; k < low_pitches.size(); ++k) {
                if (low_pitches[k] > low_pitches[k - 1u] &&
                    (low_pitches[k] - low_pitches[k - 1u]) <= 4u) {
                    ++clusters;
                    break;
                }
            }
        }
        i = j;
    }
    return clusters;
}

inline uint32_t countPianoMudClusters(const Style& s, const Report* map_report, uint8_t ceil_midi = 48u) {
    uint32_t total = 0u;
    for (const auto& el : s.elements) {
        if (isIntroOrEndingMarker(el.marker)) continue;
        for (uint8_t ch = kAcc1Ch; ch <= 15u; ++ch) {
            total += countPianoMudClustersOn(el, s.ppqn, ch, map_report, ceil_midi);
        }
    }
    return total;
}

struct BassKeysOverlapInfo {
    uint32_t colliding_notes = 0;
    uint8_t  bass_max_pitch = 0;
    uint8_t  min_acc_pitch = 127;
};

inline BassKeysOverlapInfo measureBassKeysOverlapOn(const Element& el,
                                                    uint8_t ch,
                                                    const Report* map_report,
                                                    uint8_t ceil_midi = 48u) {
    using namespace quality::style_enhancer_detail;
    BassKeysOverlapInfo info{};
    if (isIntroOrEndingMarker(el.marker)) return info;
    if (isExemptLowRegisterAccompaniment(el, ch, map_report)) return info;
    const auto bass_notes = extractChannelNotes(el, kBassCh);
    if (bass_notes.empty()) return info;
    uint8_t bass_max = 0u;
    for (const auto& bn : bass_notes) {
        if (bn.pitch > bass_max) bass_max = bn.pitch;
    }
    info.bass_max_pitch = bass_max;
    const auto acc_notes = extractChannelNotes(el, ch);
    for (const auto& an : acc_notes) {
        if (an.pitch >= ceil_midi || an.pitch >= bass_max) continue;
        bool overlaps_bass = false;
        for (const auto& bn : bass_notes) {
            if (an.on_tick < bn.off_tick && bn.on_tick < an.off_tick) {
                overlaps_bass = true;
                break;
            }
        }
        if (overlaps_bass) {
            ++info.colliding_notes;
            if (an.pitch < info.min_acc_pitch) info.min_acc_pitch = an.pitch;
        }
    }
    return info;
}

inline uint32_t countBassKeysOverlaps(const Style& s, const Report* map_report, uint8_t ceil_midi = 48u) {
    uint32_t total = 0u;
    for (const auto& el : s.elements) {
        if (isIntroOrEndingMarker(el.marker)) continue;
        for (uint8_t ch = kAcc1Ch; ch <= 15u; ++ch) {
            total += measureBassKeysOverlapOn(el, ch, map_report, ceil_midi).colliding_notes;
        }
    }
    return total;
}

struct FillTurnaroundStats {
    bool     applicable = false;
    bool     needs_crescendo = false;
    double   m1 = 0.0;
    double   m2 = 0.0;
    double   delta = 0.0; // m2 - m1
    uint32_t h1_count = 0;
    uint32_t h2_count = 0;
    uint8_t  max_h1 = 0;
    uint8_t  max_h2 = 0;
    uint8_t  last_h2 = 0;
    double   q3_mean = 0.0;
    double   q4_mean = 0.0;
    bool     has_q3_q4 = false;
    bool     already_climaxed_idempotent = false;
};

inline FillTurnaroundStats measureFillDrumTurnaround(const Element& el) {
    using namespace quality::style_enhancer_detail;
    FillTurnaroundStats st{};
    if (!isFillMarker(el.marker) || el.length < 2u) return st;
    const auto notes = extractChannelNotes(el, kDrumCh);
    if (notes.empty()) return st;
    const uint32_t half = el.length / 2u;
    const uint32_t three_quarters = half + (el.length - half) / 2u;
    std::vector<uint8_t> h1, h2, q3, q4;
    for (const auto& n : notes) {
        if (n.on_tick < half) {
            h1.push_back(n.vel);
            if (n.vel > st.max_h1) st.max_h1 = n.vel;
        } else {
            h2.push_back(n.vel);
            if (n.vel > st.max_h2) st.max_h2 = n.vel;
            st.last_h2 = n.vel;
            if (n.on_tick < three_quarters) q3.push_back(n.vel);
            else q4.push_back(n.vel);
        }
    }
    if (h1.empty() || h2.empty()) return st;
    st.applicable = true;
    st.h1_count = static_cast<uint32_t>(h1.size());
    st.h2_count = static_cast<uint32_t>(h2.size());
    st.m1 = computeMeanVel(h1);
    st.m2 = computeMeanVel(h2);
    st.delta = st.m2 - st.m1;
    if (!q3.empty() && !q4.empty()) {
        st.has_q3_q4 = true;
        st.q3_mean = computeMeanVel(q3);
        st.q4_mean = computeMeanVel(q4);
    }

    // Pass-2 idempotence guard for large (>6) initial decrescendos where a single <=+6 ramp
    // already lifts the 2nd-half climax well past the 1st-half peak or forms a monotone ramp.
    const bool peaked_past_h1 =
        (static_cast<int>(st.max_h2) >= static_cast<int>(st.max_h1) + 6 &&
         static_cast<int>(st.last_h2) >= static_cast<int>(st.max_h1) + 4 &&
         (!st.has_q3_q4 || (st.q4_mean - st.q3_mean) >= 4.0));
    bool h2_monotone_non_decreasing = (h2.size() >= 2u);
    for (size_t k = 1u; h2_monotone_non_decreasing && k < h2.size(); ++k) {
        if (h2[k] < h2[k - 1u]) h2_monotone_non_decreasing = false;
    }
    const bool already_monotone_ramped =
        (h2_monotone_non_decreasing &&
         (static_cast<int>(h2.back()) - static_cast<int>(h2.front())) >= 4 &&
         (!st.has_q3_q4 || (st.q4_mean - st.q3_mean) >= 2.0));
    const bool saturated_ceiling = (st.max_h2 >= 127u && st.last_h2 >= 127u);

    st.already_climaxed_idempotent = (peaked_past_h1 || already_monotone_ramped || saturated_ceiling);
    // When deficit <= 5.5, a single <=+6 ramp pushes delta >= 0.0 (self-idempotent on Pass 2);
    // apply the climax/ramp idempotence guard only for deeper (>5.5) decrescendos (plus 127 ceiling).
    st.needs_crescendo = (st.delta < -1.5 && !saturated_ceiling &&
                          (st.delta >= -5.5 || !st.already_climaxed_idempotent));
    return st;
}

inline double fillTurnaroundDeltaForMarker(const Style& s, std::string_view marker) {
    for (const auto& el : s.elements) {
        if (el.marker == marker) {
            return measureFillDrumTurnaround(el).delta;
        }
    }
    return 0.0;
}

inline uint32_t countFlatDrumMainElements(const Style& s) {
    using namespace quality::style_enhancer_detail;
    if (s.ppqn == 0u) return 0u;
    uint32_t count = 0u;
    for (const auto& el : s.elements) {
        if (isFillMarker(el.marker)) continue;
        const auto notes = extractChannelNotes(el, kDrumCh);
        if (notes.empty()) continue;
        std::vector<uint8_t> snare_v, hat_v;
        uint32_t ghost_snares = 0u;
        for (const auto& n : notes) {
            if (n.pitch == 38u || n.pitch == 40u) {
                snare_v.push_back(n.vel);
                if (n.vel < 55u) ++ghost_snares;
            } else if (n.pitch == 42u) {
                hat_v.push_back(n.vel);
            }
        }
        const double snare_std = computeStddevVel(snare_v);
        const double hat_std = computeStddevVel(hat_v);
        const bool already_dynamic = (snare_std >= 3.0 || ghost_snares > 0u);
        if (!already_dynamic && ((snare_v.size() >= 2u && snare_std < 3.0) ||
                                 (hat_v.size() >= 2u && hat_std < 3.0))) {
            ++count;
        }
    }
    return count;
}

// =========================================================================
// Scoped Bounded Transforms (one proposal at a time, 100% note-count safe)
// =========================================================================

inline bool applyLoopCc11DeclickProposal(const CorrectionProposal& prop, Style& candidate) {
    using namespace quality::style_enhancer_detail;
    constexpr int jump_thresh = 48;
    constexpr uint32_t ramp_steps = 4u;
    bool mutated = false;
    for (auto& el : candidate.elements) {
        if (prop.section_marker != "STYLE" && el.marker != prop.section_marker) continue;
        if (isEndingMarker(el.marker) || el.length < 2u) continue;
        const uint32_t bar_ticks = barTicksFor(candidate.ppqn, el.num, el.den);
        const uint32_t sixteenth_bar = (bar_ticks >= 16u) ? (bar_ticks / 16u) : 1u;
        std::vector<Event> added;
        for (uint8_t ch = kBassCh; ch <= 15u; ++ch) {
            if (prop.korg_ch != 0xFFu && ch != prop.korg_ch) continue;
            const auto seq = extractChannelCc11(el, ch);
            if (seq.size() < 2u || isPeriodicSidechainPump(seq, jump_thresh)) continue;
            const auto& last = seq.back();
            const auto& prev = seq[seq.size() - 2u];
            const int delta = static_cast<int>(last.val) - static_cast<int>(prev.val);
            const int abs_delta = std::abs(delta);
            if (!(last.tick + 2u >= el.length && abs_delta >= jump_thresh && last.tick > prev.tick + 1u)) {
                continue;
            }
            const int max_step_allowed = std::max(1, jump_thresh - 1);
            const uint32_t intervals_needed = static_cast<uint32_t>(
                (abs_delta + max_step_allowed - 1) / max_step_allowed);
            const uint32_t min_steps_needed = (intervals_needed > 1u) ? (intervals_needed - 1u) : 1u;
            const uint32_t target_steps = std::clamp<uint32_t>(
                std::max<uint32_t>(ramp_steps, min_steps_needed), 1u, 6u);
            const uint32_t win = std::max<uint32_t>(sixteenth_bar, target_steps + 1u);
            const uint32_t desired_start = (last.tick > win) ? (last.tick - win) : (prev.tick + 1u);
            const uint32_t ramp_start = std::max(prev.tick + 1u, desired_start);
            if (last.tick <= ramp_start) continue;
            const uint32_t span = last.tick - ramp_start;
            const uint32_t steps = std::min<uint32_t>(target_steps, span);
            const int ceil_step = (abs_delta + static_cast<int>(steps)) / static_cast<int>(steps + 1u);
            if (steps < 1u || ceil_step >= jump_thresh) continue;
            std::vector<Event> cand_ramp;
            cand_ramp.reserve(steps);
            uint8_t prev_pt = prev.val;
            int max_actual_step = 0;
            for (uint32_t s = 1u; s <= steps; ++s) {
                const uint32_t t = ramp_start + (span * (s - 1u)) / steps;
                if (t <= prev.tick || t >= last.tick) continue;
                const double frac = static_cast<double>(s) / static_cast<double>(steps + 1u);
                const uint8_t v = clampMidi7(
                    static_cast<int>(std::lround(static_cast<double>(prev.val) + frac * static_cast<double>(delta))),
                    0u, 127u);
                const int step_diff = std::abs(static_cast<int>(v) - static_cast<int>(prev_pt));
                if (step_diff > max_actual_step) max_actual_step = step_diff;
                prev_pt = v;
                cand_ramp.push_back(Event{t, static_cast<uint8_t>(0xB0u | ch), 11u, v});
            }
            const int final_diff = std::abs(static_cast<int>(last.val) - static_cast<int>(prev_pt));
            if (final_diff > max_actual_step) max_actual_step = final_diff;
            if (!cand_ramp.empty() && max_actual_step < jump_thresh) {
                for (const auto& ev : cand_ramp) added.push_back(ev);
            }
        }
        if (!added.empty()) {
            for (const auto& ev : added) el.events.push_back(ev);
            canonicalSortElement(el);
            mutated = true;
        }
    }
    return mutated;
}

inline bool applyEndingCc11SnapbackProposal(const CorrectionProposal& prop, Style& candidate) {
    using namespace quality::style_enhancer_detail;
    bool mutated = false;
    for (auto& el : candidate.elements) {
        if (prop.section_marker != "STYLE" && el.marker != prop.section_marker) continue;
        if (!isEndingMarker(el.marker) || el.length < 2u) continue;
        std::set<size_t> remove_indices;
        for (uint8_t ch = kBassCh; ch <= 15u; ++ch) {
            if (prop.korg_ch != 0xFFu && ch != prop.korg_ch) continue;
            if (!hasEndingCc11SnapbackOn(el, ch)) continue;
            const auto seq = extractChannelCc11(el, ch);
            if (!seq.empty()) remove_indices.insert(seq.back().idx);
        }
        if (!remove_indices.empty()) {
            std::vector<Event> rebuilt;
            rebuilt.reserve(el.events.size());
            for (size_t idx = 0; idx < el.events.size(); ++idx) {
                if (remove_indices.count(idx) == 0u) rebuilt.push_back(el.events[idx]);
            }
            el.events.swap(rebuilt);
            canonicalSortElement(el);
            mutated = true;
        }
    }
    return mutated;
}

inline bool applyBassRegisterFloorProposal(const CorrectionProposal& prop, Style& candidate) {
    using namespace quality::style_enhancer_detail;
    constexpr uint8_t floor_midi = 28u;
    bool mutated = false;
    for (auto& el : candidate.elements) {
        if (prop.section_marker != "STYLE" && el.marker != prop.section_marker) continue;
        if (isIntroOrEndingMarker(el.marker)) continue;
        auto notes = extractChannelNotes(el, kBassCh);
        if (notes.empty()) continue;
        bool changed = false;
        for (size_t i = 0; i < notes.size(); ++i) {
            if (notes[i].pitch <= kChordEventNoteMax || notes[i].pitch >= floor_midi) continue;
            uint8_t folded = notes[i].pitch;
            while (folded < floor_midi && folded <= 115u) {
                folded = static_cast<uint8_t>(folded + 12u);
            }
            if (folded < floor_midi || folded == notes[i].pitch) continue;
            // Preserve exact note count: never fold onto an identical (on_tick, pitch).
            if (hasSimultaneousPitchIn(notes, i, notes[i].on_tick, 0u, folded)) continue;
            notes[i].pitch = folded;
            changed = true;
        }
        if (changed) {
            deoverlapChannelNotes(notes, el.length, true);
            replaceChannelNotes(el, kBassCh, notes);
            mutated = true;
        }
    }
    return mutated;
}

inline bool applyPianoMudClusterProposal(const CorrectionProposal& prop,
                                         Style& candidate,
                                         const Report* map_report) {
    using namespace quality::style_enhancer_detail;
    constexpr uint8_t ceil_midi = 48u;
    const uint32_t onset_win = (candidate.ppqn >= 16u) ? (candidate.ppqn / 16u) : 1u;
    bool mutated = false;
    for (auto& el : candidate.elements) {
        if (prop.section_marker != "STYLE" && el.marker != prop.section_marker) continue;
        if (isIntroOrEndingMarker(el.marker)) continue;
        for (uint8_t ch = kAcc1Ch; ch <= 15u; ++ch) {
            if (prop.korg_ch != 0xFFu && ch != prop.korg_ch) continue;
            if (isExemptLowRegisterAccompaniment(el, ch, map_report)) continue;
            auto notes = extractChannelNotes(el, ch);
            if (notes.size() < 2u) continue;
            bool ch_changed = false;
            size_t i = 0u;
            while (i < notes.size()) {
                const uint32_t t0 = notes[i].on_tick;
                size_t j = i;
                while (j < notes.size() && (notes[j].on_tick - t0) <= onset_win) ++j;
                for (int iter = 0; iter < 6; ++iter) {
                    std::vector<size_t> cur_low;
                    for (size_t idx = i; idx < j; ++idx) {
                        if (notes[idx].pitch < ceil_midi) cur_low.push_back(idx);
                    }
                    if (cur_low.size() < 2u) break;
                    std::sort(cur_low.begin(), cur_low.end(),
                              [&](size_t a, size_t b) { return notes[a].pitch < notes[b].pitch; });
                    bool has_mud = false;
                    for (size_t k = 1u; k < cur_low.size(); ++k) {
                        const uint8_t p_prev = notes[cur_low[k - 1u]].pitch;
                        const uint8_t p_curr = notes[cur_low[k]].pitch;
                        if (p_curr > p_prev && (p_curr - p_prev) <= 4u) {
                            has_mud = true;
                            break;
                        }
                    }
                    if (!has_mud) break;
                    uint32_t moved = 0u;
                    uint8_t prev_kept = notes[cur_low[0]].pitch;
                    for (size_t k = 1u; k < cur_low.size(); ++k) {
                        const size_t idx = cur_low[k];
                        const uint8_t p = notes[idx].pitch;
                        if (p > prev_kept && (p - prev_kept) <= 4u) {
                            const int lifted_i = static_cast<int>(p) + 12;
                            if (lifted_i <= 84 &&
                                !hasSimultaneousPitchIn(notes, idx, t0, onset_win, static_cast<uint8_t>(lifted_i))) {
                                notes[idx].pitch = static_cast<uint8_t>(lifted_i);
                                ++moved;
                                ch_changed = true;
                                continue;
                            }
                        }
                        prev_kept = p;
                    }
                    if (moved == 0u) break;
                }
                i = j;
            }
            if (ch_changed) {
                deoverlapChannelNotes(notes, el.length, true);
                replaceChannelNotes(el, ch, notes);
                mutated = true;
            }
        }
    }
    return mutated;
}

inline bool applyBassKeysLowOverlapProposal(const CorrectionProposal& prop,
                                            Style& candidate,
                                            const Report* map_report) {
    using namespace quality::style_enhancer_detail;
    constexpr uint8_t ceil_midi = 48u;
    constexpr uint8_t kMaxLiftablePitch = 115u;
    static_assert(ceil_midi <= kMaxLiftablePitch, "+12st lift must stay within 7-bit MIDI pitch <= 127");
    bool mutated = false;
    for (auto& el : candidate.elements) {
        if (prop.section_marker != "STYLE" && el.marker != prop.section_marker) continue;
        if (isIntroOrEndingMarker(el.marker)) continue;
        const auto bass_notes = extractChannelNotes(el, kBassCh);
        if (bass_notes.empty()) continue;
        uint8_t bass_max = 0u;
        for (const auto& bn : bass_notes) {
            if (bn.pitch > bass_max) bass_max = bn.pitch;
        }
        for (uint8_t ch = kAcc1Ch; ch <= 15u; ++ch) {
            if (prop.korg_ch != 0xFFu && ch != prop.korg_ch) continue;
            if (isExemptLowRegisterAccompaniment(el, ch, map_report)) continue;
            auto notes = extractChannelNotes(el, ch);
            if (notes.empty()) continue;
            bool ch_changed = false;
            for (size_t i = 0; i < notes.size(); ++i) {
                if (notes[i].pitch <= kChordEventNoteMax || notes[i].pitch >= ceil_midi ||
                    notes[i].pitch >= bass_max) {
                    continue;
                }
                bool overlaps_bass = false;
                for (const auto& bn : bass_notes) {
                    if (notes[i].on_tick < bn.off_tick && bn.on_tick < notes[i].off_tick) {
                        overlaps_bass = true;
                        break;
                    }
                }
                if (!overlaps_bass) continue;
                const uint8_t lifted = static_cast<uint8_t>(notes[i].pitch + 12u);
                // Strictly preserve note count (no merge onto an existing note at same on_tick).
                if (hasSimultaneousPitchIn(notes, i, notes[i].on_tick, 0u, lifted)) continue;
                notes[i].pitch = lifted;
                ch_changed = true;
            }
            if (ch_changed) {
                deoverlapChannelNotes(notes, el.length, true);
                replaceChannelNotes(el, ch, notes);
                mutated = true;
            }
        }
    }
    return mutated;
}

inline bool applyFillTurnaroundCrescendoProposal(const CorrectionProposal& prop, Style& candidate) {
    using namespace quality::style_enhancer_detail;
    constexpr int kMaxAdd = 6;
    bool mutated = false;
    for (auto& el : candidate.elements) {
        if (prop.section_marker != "STYLE" && el.marker != prop.section_marker) continue;
        if (!isFillMarker(el.marker) || el.length < 2u) continue;
        const auto st = measureFillDrumTurnaround(el);
        if (!st.needs_crescendo) continue;

        auto notes = extractChannelNotes(el, kDrumCh);
        const uint32_t half = el.length / 2u;
        const double span = static_cast<double>(el.length - half);
        std::vector<size_t> h2_idx;
        for (size_t i = 0; i < notes.size(); ++i) {
            if (notes[i].on_tick >= half) h2_idx.push_back(i);
        }
        if (h2_idx.empty()) continue;

        const double deficit = st.m1 - st.m2;
        int lo_add = 1;
        int hi_add = kMaxAdd;
        if (deficit <= 4.5) {
            lo_add = std::clamp(static_cast<int>(std::floor(deficit)), 1, kMaxAdd - 1);
            hi_add = std::clamp(lo_add + 3, lo_add + 1, kMaxAdd);
        } else {
            lo_add = 3;
            hi_add = kMaxAdd;
        }

        bool changed = false;
        for (size_t k = 0; k < h2_idx.size(); ++k) {
            const size_t idx = h2_idx[k];
            const double frac = (span > 0.0)
                ? std::clamp(static_cast<double>(notes[idx].on_tick - half) / span, 0.0, 1.0)
                : 1.0;
            const int add = std::clamp(
                static_cast<int>(std::lround(static_cast<double>(lo_add) +
                                             frac * static_cast<double>(hi_add - lo_add))),
                1, kMaxAdd);
            const uint8_t nv = clampMidi7(static_cast<int>(notes[idx].vel) + add, 1u, 127u);
            if (nv != notes[idx].vel) {
                notes[idx].vel = nv;
                changed = true;
            }
        }
        if (changed) {
            replaceChannelNotes(el, kDrumCh, notes);
            mutated = true;
        }
    }
    return mutated;
}

inline bool applyFlatDrumDynamicsProposal(const CorrectionProposal& prop, Style& candidate) {
    using namespace quality;
    using namespace quality::style_enhancer_detail;
    (void)prop;
    EnhanceOptions eo;
    eo.mode = ConversionMode::IntelligentEnhance;
    eo.enhance_drum_ghost_dynamics = true;
    eo.enhance_fill_crescendo = false; // Fill crescendo handled by dedicated FIX_FILL_TURNAROUND_CRESCENDO
    EnhanceStats stats{};
    std::vector<EnhancementAction> acts;
    applyDrumGhostDynamics(candidate, eo, stats, acts);
    return !acts.empty();
}

inline bool applyVariationEnergyArcProposal(const CorrectionProposal& prop,
                                            Style& candidate,
                                            const std::set<uint8_t>& locked_channels) {
    using namespace quality;
    using namespace quality::style_enhancer_detail;
    (void)prop;
    // Preserve locked channels by snapshotting and restoring them if needed,
    // or refusing if all variation channels are locked.
    Style work = candidate;
    EnhanceOptions eo;
    eo.mode = ConversionMode::IntelligentEnhance;
    eo.enhance_variation_energy_curve = true;
    EnhanceStats stats{};
    std::vector<EnhancementAction> acts;
    applyVariationEnergyCurve(work, eo, stats, acts);
    if (acts.empty()) return false;
    if (!locked_channels.empty()) {
        for (size_t ei = 0; ei < work.elements.size() && ei < candidate.elements.size(); ++ei) {
            auto& wel = work.elements[ei];
            const auto& cel = candidate.elements[ei];
            std::vector<Event> merged;
            merged.reserve(wel.events.size());
            for (const auto& ev : wel.events) {
                const uint8_t ch = ev.status & 0x0Fu;
                if (locked_channels.count(ch) == 0u) merged.push_back(ev);
            }
            for (const auto& ev : cel.events) {
                const uint8_t ch = ev.status & 0x0Fu;
                if (locked_channels.count(ch) != 0u) merged.push_back(ev);
            }
            wel.events.swap(merged);
            canonicalSortElement(wel);
        }
    }
    // Check whether work actually differs from candidate.
    bool any_diff = false;
    for (size_t ei = 0; ei < work.elements.size() && !any_diff; ++ei) {
        const auto& a = candidate.elements[ei].events;
        const auto& b = work.elements[ei].events;
        if (a.size() != b.size()) { any_diff = true; break; }
        for (size_t k = 0; k < a.size(); ++k) {
            if (a[k].tick != b[k].tick || a[k].status != b[k].status ||
                a[k].d1 != b[k].d1 || a[k].d2 != b[k].d2) {
                any_diff = true;
                break;
            }
        }
    }
    if (!any_diff) return false;
    candidate = std::move(work);
    return true;
}

// =========================================================================
// Defense-in-Depth Verification Snapshots & State Evaluation
// =========================================================================

using IntroEndingPitchMap = std::map<std::pair<std::string, uint8_t>, std::vector<std::pair<uint32_t, uint8_t>>>;

inline IntroEndingPitchMap captureIntroEndingChordPitches(const Style& s) {
    IntroEndingPitchMap m;
    for (const auto& el : s.elements) {
        if (!isIntroOrEndingMarker(el.marker)) continue;
        for (const auto& ev : el.events) {
            const uint8_t hi = ev.status & 0xF0u;
            const uint8_t ch = ev.status & 0x0Fu;
            if (hi == 0x90u && ev.d2 > 0u && isChordDriven(ch)) {
                m[{el.marker, ch}].emplace_back(ev.tick, ev.d1);
            }
        }
    }
    for (auto& [k, v] : m) {
        (void)k;
        std::sort(v.begin(), v.end());
    }
    return m;
}

using LockedEventsMap = std::map<std::pair<std::string, uint8_t>, std::vector<std::tuple<uint32_t, uint8_t, uint8_t, uint8_t>>>;

inline LockedEventsMap captureLockedChannelEvents(const Style& s, const std::set<uint8_t>& locked) {
    LockedEventsMap m;
    if (locked.empty()) return m;
    for (const auto& el : s.elements) {
        for (const auto& ev : el.events) {
            const uint8_t ch = ev.status & 0x0Fu;
            if (locked.count(ch) != 0u) {
                m[{el.marker, ch}].emplace_back(ev.tick, ev.status, ev.d1, ev.d2);
            }
        }
    }
    return m;
}

struct EvaluatedStyleState {
    bool                          valid = false;
    std::string                   invalid_reason;
    std::vector<std::string>      validate_errors;
    bool                          no_same_pitch_overlap = false;
    bool                          write_ok = false;
    bool                          parse_ok = false;
    uint64_t                      note_on_count = 0;
    validator::Result             smf;
    bool                          gate_evaluated = false;
    quality::GateReport           gate;
    quality::MusicalQualityReport mq;
    uint32_t                      abrupt_loop_cc11_jumps = 0;
    uint32_t                      ending_cc11_snapbacks = 0;
    uint32_t                      bass_below_e1_notes = 0;
    uint32_t                      piano_mud_clusters = 0;
    uint32_t                      bass_keys_overlap_count = 0;
    uint32_t                      fill_decrescendo_count = 0;
    double                        worst_fill_turnaround_delta = 0.0;
    uint32_t                      flat_drum_elements = 0;
    IntroEndingPitchMap           intro_ending_pitches;
    LockedEventsMap               locked_events;
};

inline EvaluatedStyleState evaluateStyleState(const Style& style,
                                              const CorrectionAnalysisContext& ctx) {
    EvaluatedStyleState st{};
    st.validate_errors = validate(style);
    st.no_same_pitch_overlap = quality::style_enhancer_detail::verifyNoSamePitchOverlap(style);
    st.note_on_count = countStyleNoteOns(style);
    st.intro_ending_pitches = captureIntroEndingChordPitches(style);
    st.locked_events = captureLockedChannelEvents(style, ctx.locked_channels);

    const Style* style_for_analysis = &style;
    ParseResult parsed_back{};

    if (!st.validate_errors.empty()) {
        st.invalid_reason = "korg::validate failed: " + st.validate_errors.front();
    } else if (!st.no_same_pitch_overlap) {
        st.invalid_reason = "same-pitch overlap detected";
    } else {
        const auto written = write(style);
        st.write_ok = written.ok;
        if (!written.ok) {
            st.invalid_reason = "SMF write failed: " + written.error;
        } else {
            parsed_back = parse(written.bytes);
            st.parse_ok = parsed_back.ok;
            if (!parsed_back.ok) {
                st.invalid_reason = "SMF re-parse failed: " + parsed_back.error;
            } else {
                const auto back_errs = validate(parsed_back.style);
                if (!back_errs.empty()) {
                    st.validate_errors = back_errs;
                    st.invalid_reason = "post-parse korg::validate failed: " + back_errs.front();
                } else {
                    st.valid = true;
                    style_for_analysis = &parsed_back.style;
                    st.smf = validator::validateBytes(written.bytes, validator::Options{});
                    if (ctx.source != nullptr && ctx.map_report != nullptr) {
                        quality::GateInputs gi{};
                        gi.source = ctx.source;
                        gi.final_style = style_for_analysis;
                        gi.report = ctx.map_report;
                        gi.smf = &st.smf;
                        gi.requested_mode = ctx.requested_mode;
                        gi.effective_mode = ctx.effective_mode;
                        gi.genre_evidence = ctx.genre_evidence;
                        gi.break_withheld_by_policy = ctx.break_withheld_by_policy;
                        gi.sound_matching_disabled = ctx.sound_matching_disabled;
                        gi.sidecars_match_final_style = true;
                        gi.hardware_verified = false;
                        gi.l3_status = "NOT_TESTED";
                        st.gate = quality::evaluateIndependentAcceptance(gi);
                        st.gate_evaluated = true;
                    }
                }
            }
        }
    }

    st.mq = quality::analyzeMusicalQuality(*style_for_analysis, ctx.map_report, ctx.source);
    st.abrupt_loop_cc11_jumps = countAbruptLoopCc11Jumps(*style_for_analysis, 48);
    st.ending_cc11_snapbacks = countEndingCc11Snapbacks(*style_for_analysis);
    st.bass_below_e1_notes = countBassBelowE1(*style_for_analysis, 28u);
    st.piano_mud_clusters = countPianoMudClusters(*style_for_analysis, ctx.map_report, 48u);
    st.bass_keys_overlap_count = countBassKeysOverlaps(*style_for_analysis, ctx.map_report, 48u);
    st.flat_drum_elements = countFlatDrumMainElements(*style_for_analysis);

    bool any_fill = false;
    double worst_delta = 0.0;
    for (const auto& el : style_for_analysis->elements) {
        const auto f = measureFillDrumTurnaround(el);
        if (!f.applicable) continue;
        if (!any_fill || f.delta < worst_delta) worst_delta = f.delta;
        any_fill = true;
        if (f.delta < -1.5) ++st.fill_decrescendo_count;
    }
    st.worst_fill_turnaround_delta = any_fill ? worst_delta : 0.0;
    return st;
}

inline CorrectionStyleSummary makeSummary(const Style& style, const EvaluatedStyleState& st) {
    CorrectionStyleSummary s{};
    s.element_count = static_cast<uint32_t>(style.elements.size());
    s.note_on_count = st.note_on_count;
    s.ksv_fails = st.smf.summary.fail_count;
    s.ksv_warns = st.smf.summary.warn_count;
    s.ksv_verdict = st.valid ? st.smf.verdict : "FAIL";
    s.gate_verdict = st.gate_evaluated ? st.gate.verdict : "NOT_EVALUATED";
    s.source_identity = st.gate_evaluated ? safeFinite(st.gate.source_identity) : 0.0;
    s.dim7_collapsed_common_reference = st.gate_evaluated ? st.gate.dim7_collapsed_common_reference : 0u;
    if (st.gate_evaluated && st.gate.dimensions.size() >= 11u) {
        s.dim11_verdict = st.gate.dimensions[10].verdict;
    } else {
        s.dim11_verdict = "NOT_EVALUATED";
    }
    s.mq_overall_score = safeFinite(st.mq.overall_musical_score);
    s.abrupt_loop_cc11_jumps = st.abrupt_loop_cc11_jumps;
    s.ending_cc11_snapbacks = st.ending_cc11_snapbacks;
    s.bass_below_e1_notes = st.bass_below_e1_notes;
    s.piano_mud_clusters = st.piano_mud_clusters;
    s.bass_keys_overlap_count = st.bass_keys_overlap_count;
    s.fill_decrescendo_count = st.fill_decrescendo_count;
    s.worst_fill_turnaround_delta = safeFinite(st.worst_fill_turnaround_delta);
    return s;
}

inline uint32_t ksvCheckViolations(const validator::Result& r, const char* id) noexcept {
    const auto* c = r.find(id);
    return c ? c->violation_count : 0u;
}

inline uint32_t countSourceDrumNotesInSection(const UasfStyle& source, uasf::SectionType sec_type) noexcept {
    uint32_t total = 0u;
    for (const auto& sec : source.sections) {
        if (sec.type != sec_type) continue;
        for (const auto& tr : sec.tracks) {
            const uint8_t dest = (tr.articulation.has_casm_meta && tr.articulation.dest_channel <= 15u)
                                     ? tr.articulation.dest_channel
                                     : tr.midi_channel;
            const bool is_drum_track = tr.is_drum || tr.role == uasf::TrackRole::Drum || dest == 9u;
            if (!is_drum_track) continue;
            for (const auto& ev : tr.events) {
                if (ev.type == uasf::MidiEventType::NoteOn && ev.data2 > 0u) ++total;
            }
        }
    }
    return total;
}

inline bool sectionTypeForVariationMarker(std::string_view marker, uasf::SectionType& out_type) noexcept {
    if (!isVariationMarker(marker)) return false;
    switch (marker[1]) {
        case '1': out_type = uasf::SectionType::Main1; return true;
        case '2': out_type = uasf::SectionType::Main2; return true;
        case '3': out_type = uasf::SectionType::Main3; return true;
        case '4': out_type = uasf::SectionType::Main4; return true;
        default: return false;
    }
}

inline std::string mdEscapeCell(std::string_view s) {
    return manifest_detail::mdCellEscape(s);
}

} // namespace correction_proposer_detail

// =========================================================================
// Public API 1: proposeCorrections(...)
// =========================================================================
inline std::vector<CorrectionProposal> proposeCorrections(const CorrectionAnalysisContext& ctx) {
    using namespace correction_proposer_detail;
    std::vector<CorrectionProposal> out;
    if (ctx.baseline == nullptr || ctx.baseline->elements.empty()) {
        return out;
    }
    const Style& style = *ctx.baseline;

    // Optional read-only Musical Quality report (compute locally if caller didn't pass one).
    quality::MusicalQualityReport local_mq;
    const quality::MusicalQualityReport* mq = ctx.mq_report;
    if (mq == nullptr) {
        local_mq = quality::analyzeMusicalQuality(style, ctx.map_report, ctx.source);
        mq = &local_mq;
    }

    auto addProposal = [&](ProposalActionType act,
                           ProposalRiskTier tier,
                           int rank,
                           std::string trigger,
                           std::string marker,
                           uint8_t ch,
                           std::string params,
                           std::string rationale,
                           bool auto_app) {
        CorrectionProposal p{};
        p.action_enum = act;
        p.action_type = proposalActionTypeName(act);
        p.risk_tier = tier;
        p.priority_rank = rank;
        p.trigger_diagnostic = std::move(trigger);
        p.section_marker = marker.empty() ? std::string("STYLE") : std::move(marker);
        p.korg_ch = ch;
        p.parameter_summary = std::move(params);
        p.rationale = std::move(rationale);
        const bool locked = (ch != 0xFFu && ctx.locked_channels.count(ch) != 0u);
        p.auto_applicable = auto_app && !locked && (tier != ProposalRiskTier::Tier0_DiagnosticOnly);
        p.reversible = (tier != ProposalRiskTier::Tier0_DiagnosticOnly);
        p.proposal_id = makeProposalId(act, p.section_marker, p.korg_ch);
        if (locked && auto_app) {
            p.rationale += " [held: channel locked by user]";
        }
        out.push_back(std::move(p));
    };

    // ── 1. Tier 1: FIX_ENDING_CC11_SNAPBACK & FIX_LOOP_CC11_DECLICK ──────
    for (const auto& el : style.elements) {
        for (uint8_t ch = kBassCh; ch <= 15u; ++ch) {
            uint8_t pv = 0, lv = 0;
            uint32_t lt = 0;
            if (hasEndingCc11SnapbackOn(el, ch, &pv, &lv, &lt)) {
                addProposal(
                    ProposalActionType::FIX_ENDING_CC11_SNAPBACK,
                    ProposalRiskTier::Tier1_SafeHygiene,
                    10,
                    "MQ_D06_ENDING_CC11_SNAPBACK",
                    el.marker,
                    ch,
                    "remove_trailing_cc11_tick=" + std::to_string(lt) +
                        ", fade_val=" + std::to_string(pv) + ", snap_val=" + std::to_string(lv),
                    "Removes final-tick CC11 snap-back after one-shot Ending fade (<32) following last NoteOn to prevent release-tail pop.",
                    true);
            } else if (hasAbruptLoopCc11JumpOn(el, ch, 48, &pv, &lv, &lt)) {
                std::string rat =
                    "Inserts a bounded multi-step CC11 de-click ramp before loop-boundary reset while preserving target CC11 and exempting periodic EDM sidechain pumps.";
                if (ctx.acoustic_metrics.present && ctx.acoustic_metrics.loop_wrap_jump_db >= 6.0) {
                    rat += " Corroborated by external acoustic loop_wrap_jump_db=" +
                           fmtFixed(ctx.acoustic_metrics.loop_wrap_jump_db) + ".";
                }
                addProposal(
                    ProposalActionType::FIX_LOOP_CC11_DECLICK,
                    ProposalRiskTier::Tier1_SafeHygiene,
                    15,
                    "MQ_D06_ABRUPT_LOOP_CC11_JUMP",
                    el.marker,
                    ch,
                    "cc11_jump=" + std::to_string(pv) + "->" + std::to_string(lv) +
                        ", tick=" + std::to_string(lt) + ", ramp_steps=4",
                    std::move(rat),
                    true);
            }
        }
    }

    // ── 2. Tier 2: FIX_BASS_REGISTER_FLOOR ───────────────────────────────
    for (const auto& el : style.elements) {
        const uint32_t sub_e1 = countBassBelowE1InElement(el, 28u);
        if (sub_e1 > 0u) {
            addProposal(
                ProposalActionType::FIX_BASS_REGISTER_FLOOR,
                ProposalRiskTier::Tier2_BoundedMusical,
                20,
                "MQ_D02_BASS_BELOW_E1",
                el.marker,
                kBassCh,
                "octave_lift=+12st, floor_midi=28(E1), notes=" + std::to_string(sub_e1),
                "Octave-folds sub-E1 (<MIDI 28) Bass notes up by +12 semitones with same-pitch de-overlap for clear low-end articulation.",
                true);
        }
    }

    // ── 3. Tier 2: FIX_PIANO_MUD_CLUSTER & FIX_BASS_KEYS_LOW_OVERLAP ────
    for (const auto& el : style.elements) {
        if (isIntroOrEndingMarker(el.marker)) continue;
        for (uint8_t ch = kAcc1Ch; ch <= 15u; ++ch) {
            const uint32_t mud = countPianoMudClustersOn(el, style.ppqn, ch, ctx.map_report, 48u);
            if (mud > 0u) {
                std::string rat =
                    "Opens dense simultaneous <C3 close-position chord clusters by +12 semitones on non-exempt keyboard/chord track while preserving lowest anchor.";
                if (ctx.acoustic_metrics.present && ctx.acoustic_metrics.low_mud_ratio >= 0.45) {
                    rat += " Corroborated by external acoustic low_mud_ratio=" +
                           fmtFixed(ctx.acoustic_metrics.low_mud_ratio) + ".";
                }
                addProposal(
                    ProposalActionType::FIX_PIANO_MUD_CLUSTER,
                    ProposalRiskTier::Tier2_BoundedMusical,
                    25,
                    "MQ_D04_LOW_REGISTER_MUD_CLUSTER",
                    el.marker,
                    ch,
                    "octave_lift=+12st, clusters=" + std::to_string(mud) + ", ceiling_midi=48(C3)",
                    std::move(rat),
                    true);
            }

            const auto ov = measureBassKeysOverlapOn(el, ch, ctx.map_report, 48u);
            if (ov.colliding_notes > 0u) {
                std::string rat =
                    "Lifts single-note <C3 accompaniment notes falling below active Bass max pitch during overlapping Bass spans by +12 semitones (exempts Bass/Drum/Perc/Timpani/Contrabass/Tuba and Intro/Ending).";
                if (ctx.acoustic_metrics.present && ctx.acoustic_metrics.low_mud_ratio >= 0.45) {
                    rat += " Corroborated by external acoustic low_mud_ratio=" +
                           fmtFixed(ctx.acoustic_metrics.low_mud_ratio) + ".";
                }
                addProposal(
                    ProposalActionType::FIX_BASS_KEYS_LOW_OVERLAP,
                    ProposalRiskTier::Tier2_BoundedMusical,
                    30,
                    "DEF-P4-012_BASS_KEYS_LOW_OVERLAP",
                    el.marker,
                    ch,
                    "octave_lift=+12st, notes=" + std::to_string(ov.colliding_notes) +
                        ", bass_max_pitch=" + std::to_string(ov.bass_max_pitch) +
                        ", min_acc_pitch=" + std::to_string(ov.min_acc_pitch),
                    std::move(rat),
                    true);
            }
        }
    }

    // ── 4. Tier 2: FIX_FILL_TURNAROUND_CRESCENDO ─────────────────────────
    for (const auto& el : style.elements) {
        const auto f = measureFillDrumTurnaround(el);
        if (f.needs_crescendo) {
            addProposal(
                ProposalActionType::FIX_FILL_TURNAROUND_CRESCENDO,
                ProposalRiskTier::Tier2_BoundedMusical,
                35,
                "DEF-P4-012_FILL_DECRESCENDO",
                el.marker,
                kDrumCh,
                "max_vel_add=+6, clamp=[1..127], h1_mean=" + fmtFixed(f.m1) +
                    ", h2_mean=" + fmtFixed(f.m2) + ", delta=" + fmtFixed(f.delta) +
                    ", h2_hits=" + std::to_string(f.h2_count),
                "Applies a strictly bounded <=+6 MIDI velocity turnaround ramp to 2nd-half Fill Drum hits independently of main-groove dynamic detection (zero invented notes, Pass-2 idempotent).",
                true);
        }
    }

    // ── 5. Tier 2: FIX_FLAT_DRUM_DYNAMICS (parsimony guarded) ───────────
    {
        const uint32_t flat_drums = countFlatDrumMainElements(style);
        if (flat_drums > 0u) {
            Style probe = style;
            CorrectionProposal dummy{};
            dummy.action_enum = ProposalActionType::FIX_FLAT_DRUM_DYNAMICS;
            if (applyFlatDrumDynamicsProposal(dummy, probe)) {
                addProposal(
                    ProposalActionType::FIX_FLAT_DRUM_DYNAMICS,
                    ProposalRiskTier::Tier2_BoundedMusical,
                    40,
                    "MQ_D01_FLAT_SNARE_DYNAMICS",
                    "STYLE",
                    kDrumCh,
                    "max_drum_vel_delta=6, flat_main_elements=" + std::to_string(flat_drums),
                    "Adds bounded +/-6 MIDI backbeat/ghost nuance to flat main-groove Drum snare/hi-hat hits (skips already-dynamic grooves).",
                    true);
            }
        }
    }

    // ── 6. Tier 2: FIX_VARIATION_ENERGY_ARC (parsimony guarded) ─────────
    {
        bool has_d09_defect = false;
        std::string d09_code = "MQ_D09_FLAT_VARIATION_CURVE";
        for (const auto& f : mq->all_findings) {
            if (f.code == "MQ_D09_FLAT_VARIATION_CURVE" || f.code == "MQ_D09_VARIATION_VEL_INVERSION") {
                has_d09_defect = true;
                d09_code = f.code;
                break;
            }
        }
        if (has_d09_defect) {
            Style probe = style;
            CorrectionProposal dummy{};
            dummy.action_enum = ProposalActionType::FIX_VARIATION_ENERGY_ARC;
            if (applyVariationEnergyArcProposal(dummy, probe, ctx.locked_channels)) {
                addProposal(
                    ProposalActionType::FIX_VARIATION_ENERGY_ARC,
                    ProposalRiskTier::Tier2_BoundedMusical,
                    45,
                    d09_code,
                    "STYLE",
                    0xFFu,
                    "max_vel_scale_pct=6.0, max_abs_delta=12, anti_compression_guard=0.95",
                    "Applies bounded Variation V1..V4 velocity energy progression without clipping or dynamic compression (blocked on clean styles).",
                    true);
            }
        }
    }

    // ── 7. Tier 0 Advisories (NEVER mutates) ─────────────────────────────
    // 7a. ADVISORY_SOUNDMAP_CONFLICT_OR_FALLBACK
    if (ctx.map_report != nullptr) {
        std::set<uint8_t> emitted_ch;
        for (const auto& tr : ctx.map_report->tracks) {
            if (tr.korg_ch == 0xFFu) continue;
            if (emitted_ch.count(tr.korg_ch) != 0u) continue;
            const bool is_unresolved = (tr.match_status.rfind("UNRESOLVED", 0) == 0 ||
                                        tr.match_status == "UNSUPPORTED");
            const bool is_fallback = (tr.match_status == "GM2_FAMILY_FALLBACK");
            const bool is_conflict = tr.family_conflict;
            const bool is_unknown = (tr.match_class == quality::MatchClass::UnknownUnverified &&
                                     tr.match_status != "USER_OVERRIDE" &&
                                     tr.match_status != "EXACT");
            if (!is_unresolved && !is_fallback && !is_conflict && !is_unknown) continue;
            emitted_ch.insert(tr.korg_ch);

            const char* tk = soundMapKey(tr.korg_ch);
            const std::string tkey = tk ? std::string(tk) : ("ch" + std::to_string(tr.korg_ch));
            std::string trig = is_conflict ? "SOUNDMAP_SIGNAL_CONFLICT"
                                           : (is_fallback ? "SOUNDMAP_GM2_FAMILY_FALLBACK"
                                                          : "SOUNDMAP_UNRESOLVED_OR_UNSUPPORTED");
            std::ostringstream ps;
            ps.imbue(std::locale::classic());
            ps << "track=" << tkey
               << ", src=" << tr.msb << "/" << tr.lsb << "/" << tr.pc
               << ", status=" << (tr.match_status.empty() ? "UNRESOLVED" : tr.match_status)
               << ", target=" << tr.target_msb << "/" << tr.target_lsb << "/" << tr.target_pc
               << ", caveat=DOCUMENTED_NOT_HW_VERIFIED, auto_substitute=false";
            std::ostringstream rat;
            rat.imbue(std::locale::classic());
            rat << "Track '" << manifest_detail::sanitizeOneLine(tr.name) << "' (" << tkey << ") has "
                << (is_conflict ? "a voice-family signal conflict" : "fallback/unresolved sound mapping")
                << " (status=" << (tr.match_status.empty() ? "UNRESOLVED" : tr.match_status)
                << "). Supply an explicit --sound-map override line after auditing on hardware; "
                << "never auto-substitutes unknown proprietary or User banks (DOCUMENTED_NOT_HW_VERIFIED, NATIVE_SOUND_WRITE_HOLD=ACTIVE).";
            addProposal(
                ProposalActionType::ADVISORY_SOUNDMAP_CONFLICT_OR_FALLBACK,
                ProposalRiskTier::Tier0_DiagnosticOnly,
                80,
                trig,
                "STYLE",
                tr.korg_ch,
                ps.str(),
                rat.str(),
                false);
        }
    }

    // 7b. ADVISORY_SOURCE_ABSENT_DRUM
    for (const auto& el : style.elements) {
        if (!isVariationMarker(el.marker) || el.marker[4] != '1') continue;
        uint32_t out_drum_notes = 0u;
        for (const auto& ev : el.events) {
            if ((ev.status & 0xF0u) == 0x90u && (ev.status & 0x0Fu) == kDrumCh && ev.d2 > 0u) {
                ++out_drum_notes;
            }
        }
        if (out_drum_notes > 0u) continue;
        uasf::SectionType sec_type = uasf::SectionType::Main1;
        uint32_t src_drum_notes = 0u;
        bool source_checked = false;
        if (ctx.source != nullptr && sectionTypeForVariationMarker(el.marker, sec_type)) {
            src_drum_notes = countSourceDrumNotesInSection(*ctx.source, sec_type);
            source_checked = true;
        }
        const bool source_authored_sparsity = (!source_checked || src_drum_notes == 0u);
        addProposal(
            ProposalActionType::ADVISORY_SOURCE_ABSENT_DRUM,
            ProposalRiskTier::Tier0_DiagnosticOnly,
            85,
            source_authored_sparsity ? "KSV-019_SOURCE_AUTHORED_SPARSITY" : "KSV-019_CONVERSION_DROPPED_DRUM",
            el.marker,
            kDrumCh,
            std::string("classification=") +
                (source_authored_sparsity ? "SOURCE_AUTHORED_SPARSITY" : "CONVERSION_DROPPED_DRUM") +
                ", source_drum_notes=" + std::to_string(src_drum_notes) +
                ", output_drum_notes=0, notes_added=0",
            source_authored_sparsity
                ? "Variation has 0 Drum notes in both parsed source and converted output (intentional sparse arrangement); preserved verbatim without hallucinating synthetic drums."
                : "Variation has Drum notes in parsed source but 0 in output; inspect CASM routing/masking manually (never hallucinates synthetic drums).",
            false);
    }

    // 7c. ADVISORY_MEGAVOICE_DNC_GUIDANCE
    if (ctx.map_report != nullptr) {
        const auto& ledger = ctx.map_report->fidelity_ledger;
        uint64_t mv_fx_drops = 0u;
        uint64_t gtr_cap_drops = 0u;
        for (const auto& [reason, cnt] : ledger.suppression_reasons) {
            if (reason.find("megavoice") != std::string::npos ||
                reason.find("keyswitch") != std::string::npos) {
                mv_fx_drops += cnt;
            }
            if (reason.find("guitar_polyphony_cap") != std::string::npos) {
                gtr_cap_drops += cnt;
            }
        }
        std::vector<uint8_t> mv_channels;
        for (const auto& tr : ctx.map_report->tracks) {
            if (tr.megavoice && tr.korg_ch != 0xFFu) {
                if (std::find(mv_channels.begin(), mv_channels.end(), tr.korg_ch) == mv_channels.end()) {
                    mv_channels.push_back(tr.korg_ch);
                }
            }
        }
        const bool has_mv = !mv_channels.empty() || mv_fx_drops > 0u || gtr_cap_drops > 0u ||
                            ctx.map_report->megavoice_tracks_sanitized > 0u ||
                            ctx.map_report->megavoice_fx_notes_stripped > 0u;
        if (has_mv) {
            const uint8_t target_ch = (mv_channels.size() == 1u) ? mv_channels.front() : 0xFFu;
            std::ostringstream ps;
            ps.imbue(std::locale::classic());
            ps << "megavoice_tracks=" << mv_channels.size()
               << ", fx_notes_stripped=" << std::max<uint64_t>(mv_fx_drops, ctx.map_report->megavoice_fx_notes_stripped)
               << ", guitar_polyphony_cap=" << gtr_cap_drops
               << ", vel_reshaped=" << ctx.map_report->megavoice_vel_reshaped;
            addProposal(
                ProposalActionType::ADVISORY_MEGAVOICE_DNC_GUIDANCE,
                ProposalRiskTier::Tier0_DiagnosticOnly,
                90,
                "MEGAVOICE_DNC_ARTICULATION",
                "STYLE",
                target_ch,
                ps.str(),
                "Yamaha MegaVoice FX/key-switch articulations have no 1:1 SMF equivalent on Pa5X; review stripped FX/cap counts and audition Pa5X DNC Guitar/Bass articulation settings in Style Edit (zero invented DNC CC sequences).",
                false);
        }
    }

    // 7d. ADVISORY_SINGLE_CV_SHADOWED
    if (ctx.map_report != nullptr) {
        const auto& ledger = ctx.map_report->fidelity_ledger;
        uint64_t cv_shadowed_notes = 0u;
        for (const auto& [reason, cnt] : ledger.suppression_reasons) {
            if (reason == "cv_shadowed_track") cv_shadowed_notes += cnt;
        }
        const size_t compromises = ledger.compromises.size();
        if (cv_shadowed_notes > 0u || ctx.map_report->shadowed_tracks_dropped > 0u || compromises > 0u) {
            std::ostringstream ps;
            ps.imbue(std::locale::classic());
            ps << "cv_shadowed_notes=" << cv_shadowed_notes
               << ", shadowed_tracks_dropped=" << ctx.map_report->shadowed_tracks_dropped
               << ", allocation_compromises=" << compromises
               << ", native_stg_multi_cv=HOLD_NF12A";
            addProposal(
                ProposalActionType::ADVISORY_SINGLE_CV_SHADOWED,
                ProposalRiskTier::Tier0_DiagnosticOnly,
                95,
                "SINGLE_CV_SHADOWED_LAYERS",
                "STYLE",
                0xFFu,
                ps.str(),
                "Mutually exclusive non-Major chord-variant tracks were withheld in single-CV mode to prevent harmonic clashes. Use --cv-split on for multi-CV MIDI SMF export; native .stg multi-CV encoding remains held pending NF-12A.1..12A.2.",
                false);
        }
    }

    // Deterministic ranking: lower priority_rank & risk_tier first, deterministic tie-break.
    std::sort(out.begin(), out.end(), [](const CorrectionProposal& a, const CorrectionProposal& b) {
        return std::tie(a.priority_rank, a.risk_tier, a.section_marker, a.korg_ch, a.action_type, a.proposal_id) <
               std::tie(b.priority_rank, b.risk_tier, b.section_marker, b.korg_ch, b.action_type, b.proposal_id);
    });

    // Guarantee unique deterministic proposal_ids if any collision occurred.
    std::map<std::string, uint32_t> id_counts;
    for (auto& p : out) {
        const uint32_t c = ++id_counts[p.proposal_id];
        if (c > 1u) p.proposal_id += "_" + std::to_string(c);
    }

    return out;
}

// =========================================================================
// Public API 2: evaluateAndApplyProposals(...)
// =========================================================================
inline CorrectionEvalResult evaluateAndApplyProposals(
    const CorrectionAnalysisContext& ctx,
    const std::vector<CorrectionProposal>& proposals,
    const CorrectionEvalOptions& eval_opt = {}) {
    using namespace correction_proposer_detail;

    CorrectionEvalResult res{};
    res.report.schema = kCorrectionProposalsSchema;
    res.report.style_name = sanitizeStyleBasename(ctx.style_name);
    res.report.applied = false;
    res.report.hardware_verified = false;
    res.report.l3_status = "NOT_TESTED";
    res.report.epistemic_notice = kCorrectionEpistemicNotice;
    res.report.proposals = proposals;

    if (ctx.baseline == nullptr) {
        res.ok = false;
        res.error = "baseline style is null";
        return res;
    }

    const Style baseline_style = *ctx.baseline;
    Style current_style = baseline_style;
    EvaluatedStyleState baseline_state = evaluateStyleState(baseline_style, ctx);
    EvaluatedStyleState current_state = baseline_state;
    res.report.baseline_summary = makeSummary(baseline_style, baseline_state);

    if (baseline_style.elements.empty()) {
        res.final_style = baseline_style;
        res.report.final_summary = res.report.baseline_summary;
        for (const auto& p : proposals) {
            ProposalVerificationRecord rec{};
            rec.proposal_id = p.proposal_id;
            rec.action_type = p.action_type;
            rec.status = p.auto_applicable ? ProposalOutcomeStatus::RejectedValidationFailed
                                           : ProposalOutcomeStatus::SkippedDiagnosticOnly;
            rec.reason = p.auto_applicable ? "Empty style cannot be modified" : "Tier-0 diagnostic advisory only";
            res.report.verifications.push_back(std::move(rec));
            if (p.auto_applicable) ++res.report.rejected_count;
            else ++res.report.advisory_count;
        }
        return res;
    }

    auto measureTargetMetric = [&](const Style& s,
                                   const EvaluatedStyleState& st,
                                   const CorrectionProposal& p) -> double {
        switch (p.action_enum) {
            case ProposalActionType::FIX_LOOP_CC11_DECLICK:
                return static_cast<double>(st.abrupt_loop_cc11_jumps);
            case ProposalActionType::FIX_ENDING_CC11_SNAPBACK:
                return static_cast<double>(st.ending_cc11_snapbacks);
            case ProposalActionType::FIX_BASS_REGISTER_FLOOR:
                return static_cast<double>(st.bass_below_e1_notes);
            case ProposalActionType::FIX_PIANO_MUD_CLUSTER:
                return static_cast<double>(st.piano_mud_clusters);
            case ProposalActionType::FIX_BASS_KEYS_LOW_OVERLAP:
                return static_cast<double>(st.bass_keys_overlap_count);
            case ProposalActionType::FIX_FILL_TURNAROUND_CRESCENDO:
                return fillTurnaroundDeltaForMarker(s, p.section_marker);
            case ProposalActionType::FIX_FLAT_DRUM_DYNAMICS:
                return static_cast<double>(st.flat_drum_elements);
            case ProposalActionType::FIX_VARIATION_ENERGY_ARC:
                return safeFinite(st.mq.dimensions[8].score);
            case ProposalActionType::ADVISORY_SOUNDMAP_CONFLICT_OR_FALLBACK:
            case ProposalActionType::ADVISORY_SOURCE_ABSENT_DRUM:
            case ProposalActionType::ADVISORY_MEGAVOICE_DNC_GUIDANCE:
            case ProposalActionType::ADVISORY_SINGLE_CV_SHADOWED:
                return 0.0;
        }
        return 0.0;
    };

    auto targetMetricImproved = [&](const CorrectionProposal& p,
                                    double before_m,
                                    double after_m) -> bool {
        if (!std::isfinite(before_m) || !std::isfinite(after_m)) return false;
        switch (p.action_enum) {
            case ProposalActionType::FIX_LOOP_CC11_DECLICK:
            case ProposalActionType::FIX_ENDING_CC11_SNAPBACK:
            case ProposalActionType::FIX_BASS_REGISTER_FLOOR:
            case ProposalActionType::FIX_PIANO_MUD_CLUSTER:
            case ProposalActionType::FIX_BASS_KEYS_LOW_OVERLAP:
            case ProposalActionType::FIX_FLAT_DRUM_DYNAMICS:
                return after_m < before_m;
            case ProposalActionType::FIX_FILL_TURNAROUND_CRESCENDO:
                return (before_m < 0.0 && after_m >= 0.0) || ((after_m - before_m) >= 1.5);
            case ProposalActionType::FIX_VARIATION_ENERGY_ARC:
                return (after_m > before_m + 0.01);
            case ProposalActionType::ADVISORY_SOUNDMAP_CONFLICT_OR_FALLBACK:
            case ProposalActionType::ADVISORY_SOURCE_ABSENT_DRUM:
            case ProposalActionType::ADVISORY_MEGAVOICE_DNC_GUIDANCE:
            case ProposalActionType::ADVISORY_SINGLE_CV_SHADOWED:
                return false;
        }
        return false;
    };

    auto runProposalTransform = [&](const CorrectionProposal& p, Style& candidate) -> bool {
        if (eval_opt.custom_transform) {
            return eval_opt.custom_transform(p, candidate);
        }
        switch (p.action_enum) {
            case ProposalActionType::FIX_LOOP_CC11_DECLICK:
                return applyLoopCc11DeclickProposal(p, candidate);
            case ProposalActionType::FIX_ENDING_CC11_SNAPBACK:
                return applyEndingCc11SnapbackProposal(p, candidate);
            case ProposalActionType::FIX_BASS_REGISTER_FLOOR:
                return applyBassRegisterFloorProposal(p, candidate);
            case ProposalActionType::FIX_PIANO_MUD_CLUSTER:
                return applyPianoMudClusterProposal(p, candidate, ctx.map_report);
            case ProposalActionType::FIX_BASS_KEYS_LOW_OVERLAP:
                return applyBassKeysLowOverlapProposal(p, candidate, ctx.map_report);
            case ProposalActionType::FIX_FILL_TURNAROUND_CRESCENDO:
                return applyFillTurnaroundCrescendoProposal(p, candidate);
            case ProposalActionType::FIX_FLAT_DRUM_DYNAMICS:
                return applyFlatDrumDynamicsProposal(p, candidate);
            case ProposalActionType::FIX_VARIATION_ENERGY_ARC:
                return applyVariationEnergyArcProposal(p, candidate, ctx.locked_channels);
            case ProposalActionType::ADVISORY_SOUNDMAP_CONFLICT_OR_FALLBACK:
            case ProposalActionType::ADVISORY_SOURCE_ABSENT_DRUM:
            case ProposalActionType::ADVISORY_MEGAVOICE_DNC_GUIDANCE:
            case ProposalActionType::ADVISORY_SINGLE_CV_SHADOWED:
                return false;
        }
        return false;
    };

    uint32_t simulated_pass_count = 0u;

    for (const auto& prop : proposals) {
        ProposalVerificationRecord rec{};
        rec.proposal_id = prop.proposal_id;
        rec.action_type = prop.action_type;
        rec.before_ksv_fails = current_state.smf.summary.fail_count;
        rec.after_ksv_fails = current_state.smf.summary.fail_count;
        rec.before_ksv_warns = current_state.smf.summary.warn_count;
        rec.after_ksv_warns = current_state.smf.summary.warn_count;
        rec.before_gate_verdict = current_state.gate_evaluated ? current_state.gate.verdict : "NOT_EVALUATED";
        rec.after_gate_verdict = rec.before_gate_verdict;
        rec.before_source_identity = current_state.gate_evaluated ? safeFinite(current_state.gate.source_identity) : 0.0;
        rec.after_source_identity = rec.before_source_identity;
        rec.before_mq_score = safeFinite(current_state.mq.overall_musical_score);
        rec.after_mq_score = rec.before_mq_score;
        rec.before_target_metric = measureTargetMetric(current_style, current_state, prop);
        rec.after_target_metric = rec.before_target_metric;

        if (!prop.auto_applicable || prop.risk_tier == ProposalRiskTier::Tier0_DiagnosticOnly) {
            rec.status = ProposalOutcomeStatus::SkippedDiagnosticOnly;
            rec.reason = (prop.risk_tier == ProposalRiskTier::Tier0_DiagnosticOnly)
                             ? "Tier-0 diagnostic advisory only (never mutates style)"
                             : "Skipped: proposal is not auto-applicable (e.g., locked channel)";
            ++res.report.advisory_count;
            res.report.verifications.push_back(std::move(rec));
            continue;
        }

        // Fail closed when the independent 13-Dim acceptance gate cannot run (source or map_report missing).
        if (ctx.source == nullptr || ctx.map_report == nullptr || !current_state.gate_evaluated) {
            rec.status = ProposalOutcomeStatus::RejectedValidationFailed;
            rec.reason = "13-Dim acceptance gate unavailable: source and map_report are required for verified apply";
            ++res.report.rejected_count;
            res.report.verifications.push_back(std::move(rec));
            continue;
        }

        // 1. Deep-copy current_style into candidate (ZERO mutation to baseline/current_style on failure).
        Style candidate = current_style;
        const bool transformed = runProposalTransform(prop, candidate);
        if (!transformed) {
            rec.status = ProposalOutcomeStatus::RejectedNoGain;
            rec.reason = "Transform produced no changes (already clean or no-op); rolled back";
            ++res.report.rejected_count;
            res.report.verifications.push_back(std::move(rec));
            continue;
        }

        // 2. Re-run full independent verification suite on candidate.
        EvaluatedStyleState cand_state = evaluateStyleState(candidate, ctx);
        rec.after_ksv_fails = cand_state.smf.summary.fail_count;
        rec.after_ksv_warns = cand_state.smf.summary.warn_count;
        rec.after_gate_verdict = cand_state.gate_evaluated ? cand_state.gate.verdict : "NOT_EVALUATED";
        rec.after_source_identity = cand_state.gate_evaluated ? safeFinite(cand_state.gate.source_identity) : 0.0;
        rec.after_mq_score = safeFinite(cand_state.mq.overall_musical_score);
        rec.after_target_metric = measureTargetMetric(candidate, cand_state, prop);

        // 3. Clause A: Structural / SMF / Same-Pitch Overlap / Locked-Channel / Note-Conservation checks.
        if (!cand_state.valid) {
            rec.status = ProposalOutcomeStatus::RejectedValidationFailed;
            rec.reason = "Validation failed (" + cand_state.invalid_reason + "); fail-closed rollback";
            ++res.report.rejected_count;
            res.report.verifications.push_back(std::move(rec));
            continue;
        }
        if (cand_state.locked_events != current_state.locked_events) {
            rec.status = ProposalOutcomeStatus::RejectedRegression;
            rec.reason = "Locked channel mutation detected; fail-closed rollback";
            ++res.report.rejected_count;
            res.report.verifications.push_back(std::move(rec));
            continue;
        }
        if (cand_state.note_on_count != current_state.note_on_count) {
            rec.status = ProposalOutcomeStatus::RejectedRegression;
            rec.reason = "NoteOn conservation mismatch (" + std::to_string(current_state.note_on_count) +
                         " -> " + std::to_string(cand_state.note_on_count) + "); fail-closed rollback";
            ++res.report.rejected_count;
            res.report.verifications.push_back(std::move(rec));
            continue;
        }
        if (cand_state.intro_ending_pitches != current_state.intro_ending_pitches) {
            rec.status = ProposalOutcomeStatus::RejectedRegression;
            rec.reason = "Dim #11 violation: Intro/Ending chord-driven pitch rewrite detected; fail-closed rollback";
            ++res.report.rejected_count;
            res.report.verifications.push_back(std::move(rec));
            continue;
        }

        // KSV non-regression (overall + specific KSV-010/011/013/014/015/016 invariants).
        bool ksv_regressed = (cand_state.smf.summary.fail_count > current_state.smf.summary.fail_count) ||
                             (cand_state.smf.summary.warn_count > current_state.smf.summary.warn_count);
        std::string ksv_reg_detail;
        static constexpr const char* kProtectedKsv[] = {
            "KSV-010", "KSV-011", "KSV-013", "KSV-014", "KSV-015", "KSV-016"
        };
        for (const char* kid : kProtectedKsv) {
            const uint32_t b_v = ksvCheckViolations(current_state.smf, kid);
            const uint32_t a_v = ksvCheckViolations(cand_state.smf, kid);
            if (a_v > b_v) {
                ksv_regressed = true;
                ksv_reg_detail = std::string(kid) + " violations " + std::to_string(b_v) + " -> " + std::to_string(a_v);
                break;
            }
        }
        if (ksv_regressed) {
            rec.status = ProposalOutcomeStatus::RejectedRegression;
            rec.reason = "KSV regression (" +
                         (ksv_reg_detail.empty()
                              ? ("fails " + std::to_string(rec.before_ksv_fails) + "->" +
                                 std::to_string(rec.after_ksv_fails) + ", warns " +
                                 std::to_string(rec.before_ksv_warns) + "->" +
                                 std::to_string(rec.after_ksv_warns))
                              : ksv_reg_detail) +
                         "); fail-closed rollback";
            ++res.report.rejected_count;
            res.report.verifications.push_back(std::move(rec));
            continue;
        }

        // 4. Clause B: 13-Dim Independent Acceptance Gate Non-Regression (fail-closed if unavailable).
        if (!current_state.gate_evaluated || !cand_state.gate_evaluated) {
            rec.status = ProposalOutcomeStatus::RejectedValidationFailed;
            rec.reason = "13-Dim acceptance gate unavailable: source and map_report are required for verified apply";
            ++res.report.rejected_count;
            res.report.verifications.push_back(std::move(rec));
            continue;
        }
        {
            std::string gate_reg;
            if (gateVerdictRank(cand_state.gate.verdict) < gateVerdictRank(current_state.gate.verdict)) {
                gate_reg = "13-Dim verdict regressed " + current_state.gate.verdict + " -> " + cand_state.gate.verdict;
            }
            if (gate_reg.empty()) {
                const size_t nd = std::min(current_state.gate.dimensions.size(), cand_state.gate.dimensions.size());
                for (size_t d = 0; d < nd; ++d) {
                    const auto& bd = current_state.gate.dimensions[d];
                    const auto& ad = cand_state.gate.dimensions[d];
                    if (dimVerdictRank(ad.verdict) < dimVerdictRank(bd.verdict)) {
                        gate_reg = "Dim #" + std::to_string(bd.index) + " (" + bd.id + ") regressed " +
                                   bd.verdict + " -> " + ad.verdict;
                        break;
                    }
                }
            }
            if (gate_reg.empty() &&
                (!std::isfinite(current_state.gate.source_identity) ||
                 !std::isfinite(cand_state.gate.source_identity) ||
                 !(cand_state.gate.source_identity >= current_state.gate.source_identity - 0.005))) {
                gate_reg = "source_identity invalid or dropped " + fmtFixed(current_state.gate.source_identity, 4) +
                           " -> " + fmtFixed(cand_state.gate.source_identity, 4);
            }
            if (gate_reg.empty() &&
                cand_state.gate.dim7_collapsed_common_reference > current_state.gate.dim7_collapsed_common_reference) {
                gate_reg = "Dim #7 collapsedCommonReference increased " +
                           std::to_string(current_state.gate.dim7_collapsed_common_reference) + " -> " +
                           std::to_string(cand_state.gate.dim7_collapsed_common_reference);
            }
            if (gate_reg.empty() &&
                current_state.gate.dimensions.size() >= 11u &&
                cand_state.gate.dimensions.size() >= 11u &&
                current_state.gate.dimensions[10].verdict == "PASS" &&
                cand_state.gate.dimensions[10].verdict != "PASS") {
                gate_reg = "Dim #11 melodic_intro_ending_preservation regressed to " +
                           cand_state.gate.dimensions[10].verdict;
            }
            if (!gate_reg.empty()) {
                rec.status = ProposalOutcomeStatus::RejectedRegression;
                rec.reason = "13-Dim Gate regression (" + gate_reg + "); fail-closed rollback";
                ++res.report.rejected_count;
                res.report.verifications.push_back(std::move(rec));
                continue;
            }
        }

        // 5. Clause C: Optional Native .stg NF-07 Validation Callback.
        if (eval_opt.native_stg_validate) {
            rec.native_stg_checked = true;
            std::string stg_err;
            rec.native_stg_ok = eval_opt.native_stg_validate(candidate, stg_err);
            if (!rec.native_stg_ok) {
                rec.status = ProposalOutcomeStatus::RejectedValidationFailed;
                rec.reason = "Native .stg NF-07 validation failed" +
                             (stg_err.empty() ? std::string() : (": " + stg_err)) +
                             "; fail-closed rollback";
                ++res.report.rejected_count;
                res.report.verifications.push_back(std::move(rec));
                continue;
            }
        }

        // 6. Clause D: Musical Quality Anti-Regression (NaN/Inf fail closed).
        const auto mq_delta = quality::compareMusicalQuality(current_state.mq, cand_state.mq);
        if (!std::isfinite(current_state.mq.overall_musical_score) ||
            !std::isfinite(cand_state.mq.overall_musical_score) ||
            !std::isfinite(mq_delta.overall_delta)) {
            rec.status = ProposalOutcomeStatus::RejectedRegression;
            rec.reason = "Non-finite musical quality score detected; fail-closed rollback";
            ++res.report.rejected_count;
            res.report.verifications.push_back(std::move(rec));
            continue;
        }
        if (mq_delta.any_critical_regression || !mq_delta.newly_introduced_warnings.empty()) {
            rec.status = ProposalOutcomeStatus::RejectedRegression;
            rec.reason = mq_delta.any_critical_regression
                             ? "Musical quality critical regression introduced; fail-closed rollback"
                             : ("Newly introduced MQ warning (" + mq_delta.newly_introduced_warnings.front() +
                                "); fail-closed rollback");
            ++res.report.rejected_count;
            res.report.verifications.push_back(std::move(rec));
            continue;
        }

        // 7. Clause E: Strictly Positive Verified Delta.
        const bool target_ok = targetMetricImproved(prop, rec.before_target_metric, rec.after_target_metric);
        const bool mq_resolved = !mq_delta.resolved_finding_codes.empty();
        const bool mq_score_gain = (mq_delta.overall_delta >= 0.25);
        const bool strictly_positive = target_ok || mq_resolved || mq_score_gain;
        if (eval_opt.require_strict_gain && !strictly_positive) {
            rec.status = ProposalOutcomeStatus::RejectedNoGain;
            rec.reason = "No strictly positive verified delta (target " +
                         fmtFixed(rec.before_target_metric) + " -> " +
                         fmtFixed(rec.after_target_metric) + ", MQ delta " +
                         fmtFixed(mq_delta.overall_delta) + "); rolled back";
            ++res.report.rejected_count;
            res.report.verifications.push_back(std::move(rec));
            continue;
        }

        // 8. ALL invariants satisfied! Commit into working simulation state.
        current_style = std::move(candidate);
        current_state = std::move(cand_state);
        ++simulated_pass_count;

        std::ostringstream ok_reason;
        ok_reason.imbue(std::locale::classic());
        ok_reason << (eval_opt.dry_run ? "Dry-run verified PASS (not applied): " : "Verified ACCEPT: ")
                  << "target " << fmtFixed(rec.before_target_metric) << " -> " << fmtFixed(rec.after_target_metric)
                  << ", MQ " << fmtFixed(rec.before_mq_score) << " -> " << fmtFixed(rec.after_mq_score)
                  << ", 0 KSV/13-Dim regressions";
        if (rec.native_stg_checked) ok_reason << ", NF-07 .stg PASS";

        rec.status = eval_opt.dry_run ? ProposalOutcomeStatus::ProposedOnly : ProposalOutcomeStatus::Accepted;
        rec.reason = ok_reason.str();
        if (!eval_opt.dry_run) ++res.report.accepted_count;
        res.report.verifications.push_back(std::move(rec));
    }

    if (eval_opt.dry_run) {
        // Dry-run never mutates the returned style; final_summary reflects simulated post-verification state.
        res.final_style = baseline_style;
        res.report.applied = false;
        res.report.final_summary = (simulated_pass_count > 0u)
                                       ? makeSummary(current_style, current_state)
                                       : res.report.baseline_summary;
    } else {
        res.final_style = std::move(current_style);
        res.report.applied = (res.report.accepted_count > 0u);
        res.report.final_summary = makeSummary(res.final_style, current_state);
    }
    return res;
}

// =========================================================================
// Public API 3: Classic-Locale Deterministic JSON & Markdown Serialization
// =========================================================================
inline std::string toJson(const CorrectionRunReport& r) {
    using namespace correction_proposer_detail;
    using manifest_detail::jsonString;

    auto writeSummary = [](std::ostringstream& o, const CorrectionStyleSummary& s, const char* indent) {
        o << "{\n";
        o << indent << "  \"elementCount\": " << s.element_count << ",\n";
        o << indent << "  \"noteOnCount\": " << s.note_on_count << ",\n";
        o << indent << "  \"ksvVerdict\": " << jsonString(s.ksv_verdict) << ",\n";
        o << indent << "  \"ksvFails\": " << s.ksv_fails << ",\n";
        o << indent << "  \"ksvWarns\": " << s.ksv_warns << ",\n";
        o << indent << "  \"gateVerdict\": " << jsonString(s.gate_verdict) << ",\n";
        o << indent << "  \"sourceIdentity\": " << fmtFixed(s.source_identity, 4) << ",\n";
        o << indent << "  \"dim7CollapsedCommonReference\": " << s.dim7_collapsed_common_reference << ",\n";
        o << indent << "  \"dim11Verdict\": " << jsonString(s.dim11_verdict) << ",\n";
        o << indent << "  \"mqOverallScore\": " << fmtFixed(s.mq_overall_score, 2) << ",\n";
        o << indent << "  \"abruptLoopCc11Jumps\": " << s.abrupt_loop_cc11_jumps << ",\n";
        o << indent << "  \"endingCc11Snapbacks\": " << s.ending_cc11_snapbacks << ",\n";
        o << indent << "  \"bassBelowE1Notes\": " << s.bass_below_e1_notes << ",\n";
        o << indent << "  \"pianoMudClusters\": " << s.piano_mud_clusters << ",\n";
        o << indent << "  \"bassKeysOverlapCount\": " << s.bass_keys_overlap_count << ",\n";
        o << indent << "  \"fillDecrescendoCount\": " << s.fill_decrescendo_count << ",\n";
        o << indent << "  \"worstFillTurnaroundDelta\": " << fmtFixed(s.worst_fill_turnaround_delta, 2) << "\n";
        o << indent << "}";
    };

    std::ostringstream o;
    o.imbue(std::locale::classic());
    o << "{\n";
    o << "  \"schema\": " << jsonString(r.schema) << ",\n";
    o << "  \"styleName\": " << jsonString(sanitizeStyleBasename(r.style_name)) << ",\n";
    o << "  \"applied\": " << (r.applied ? "true" : "false") << ",\n";
    o << "  \"hardwareVerified\": false,\n";
    o << "  \"l3Status\": \"NOT_TESTED\",\n";
    o << "  \"epistemicNotice\": " << jsonString(r.epistemic_notice) << ",\n";
    o << "  \"counts\": {\n";
    o << "    \"totalProposals\": " << r.proposals.size() << ",\n";
    o << "    \"accepted\": " << r.accepted_count << ",\n";
    o << "    \"rejected\": " << r.rejected_count << ",\n";
    o << "    \"advisories\": " << r.advisory_count << "\n";
    o << "  },\n";
    o << "  \"baselineSummary\": ";
    writeSummary(o, r.baseline_summary, "  ");
    o << ",\n";
    o << "  \"finalSummary\": ";
    writeSummary(o, r.final_summary, "  ");
    o << ",\n";

    o << "  \"proposals\": [";
    for (size_t i = 0; i < r.proposals.size(); ++i) {
        const auto& p = r.proposals[i];
        o << (i == 0u ? "\n" : ",\n");
        o << "    {\n";
        o << "      \"proposalId\": " << jsonString(p.proposal_id) << ",\n";
        o << "      \"actionType\": " << jsonString(p.action_type) << ",\n";
        o << "      \"riskTier\": " << static_cast<unsigned>(p.risk_tier) << ",\n";
        o << "      \"riskTierName\": " << jsonString(proposalRiskTierName(p.risk_tier)) << ",\n";
        o << "      \"priorityRank\": " << p.priority_rank << ",\n";
        o << "      \"triggerDiagnostic\": " << jsonString(p.trigger_diagnostic) << ",\n";
        o << "      \"sectionMarker\": " << jsonString(p.section_marker) << ",\n";
        o << "      \"korgCh\": " << static_cast<unsigned>(p.korg_ch) << ",\n";
        o << "      \"parameterSummary\": " << jsonString(p.parameter_summary) << ",\n";
        o << "      \"rationale\": " << jsonString(p.rationale) << ",\n";
        o << "      \"autoApplicable\": " << (p.auto_applicable ? "true" : "false") << ",\n";
        o << "      \"reversible\": " << (p.reversible ? "true" : "false") << "\n";
        o << "    }";
    }
    o << (r.proposals.empty() ? "],\n" : "\n  ],\n");

    o << "  \"verifications\": [";
    for (size_t i = 0; i < r.verifications.size(); ++i) {
        const auto& v = r.verifications[i];
        o << (i == 0u ? "\n" : ",\n");
        o << "    {\n";
        o << "      \"proposalId\": " << jsonString(v.proposal_id) << ",\n";
        o << "      \"actionType\": " << jsonString(v.action_type) << ",\n";
        o << "      \"status\": " << jsonString(proposalOutcomeStatusName(v.status)) << ",\n";
        o << "      \"reason\": " << jsonString(v.reason) << ",\n";
        o << "      \"beforeKsvFails\": " << v.before_ksv_fails << ",\n";
        o << "      \"afterKsvFails\": " << v.after_ksv_fails << ",\n";
        o << "      \"beforeKsvWarns\": " << v.before_ksv_warns << ",\n";
        o << "      \"afterKsvWarns\": " << v.after_ksv_warns << ",\n";
        o << "      \"beforeGateVerdict\": " << jsonString(v.before_gate_verdict) << ",\n";
        o << "      \"afterGateVerdict\": " << jsonString(v.after_gate_verdict) << ",\n";
        o << "      \"beforeSourceIdentity\": " << fmtFixed(v.before_source_identity, 4) << ",\n";
        o << "      \"afterSourceIdentity\": " << fmtFixed(v.after_source_identity, 4) << ",\n";
        o << "      \"beforeMqScore\": " << fmtFixed(v.before_mq_score, 2) << ",\n";
        o << "      \"afterMqScore\": " << fmtFixed(v.after_mq_score, 2) << ",\n";
        o << "      \"beforeTargetMetric\": " << fmtFixed(v.before_target_metric, 2) << ",\n";
        o << "      \"afterTargetMetric\": " << fmtFixed(v.after_target_metric, 2) << ",\n";
        o << "      \"nativeStgChecked\": " << (v.native_stg_checked ? "true" : "false") << ",\n";
        o << "      \"nativeStgOk\": " << (v.native_stg_ok ? "true" : "false") << "\n";
        o << "    }";
    }
    o << (r.verifications.empty() ? "]\n" : "\n  ]\n");
    o << "}\n";
    return o.str();
}

inline std::string toMarkdown(const CorrectionRunReport& r) {
    using namespace correction_proposer_detail;
    std::ostringstream o;
    o.imbue(std::locale::classic());
    o << "# Verifiable Auto-Correction Proposals: " << mdEscapeCell(sanitizeStyleBasename(r.style_name)) << "\n\n";
    o << "- **Schema:** `" << r.schema << "`\n";
    o << "- **Mode:** `" << (r.applied ? "APPLIED_VERIFIED_FIXES" : "DRY_RUN_PROPOSE_ONLY") << "`\n";
    o << "- **Epistemic Notice:** `" << r.epistemic_notice << "`\n";
    o << "- **Summary Counts:** total=`" << r.proposals.size()
      << "`, accepted=`" << r.accepted_count
      << "`, rejected=`" << r.rejected_count
      << "`, advisories=`" << r.advisory_count << "`\n\n";

    o << "## Baseline vs. " << (r.applied ? "Applied Final" : "Simulated Post-Verification") << " Metrics\n\n";
    o << "| Metric | Baseline | " << (r.applied ? "Final" : "Simulated") << " |\n";
    o << "|---|---:|---:|\n";
    o << "| Elements / NoteOns | `" << r.baseline_summary.element_count << "` / `" << r.baseline_summary.note_on_count
      << "` | `" << r.final_summary.element_count << "` / `" << r.final_summary.note_on_count << "` |\n";
    o << "| KSV Verdict (fails/warns) | `" << r.baseline_summary.ksv_verdict << "` (`"
      << r.baseline_summary.ksv_fails << "`/`" << r.baseline_summary.ksv_warns << "`) | `"
      << r.final_summary.ksv_verdict << "` (`" << r.final_summary.ksv_fails << "`/`"
      << r.final_summary.ksv_warns << "`) |\n";
    o << "| 13-Dim Gate Verdict | `" << r.baseline_summary.gate_verdict << "` | `"
      << r.final_summary.gate_verdict << "` |\n";
    o << "| Source Identity (CV1-matched) | `" << fmtFixed(r.baseline_summary.source_identity, 4) << "` | `"
      << fmtFixed(r.final_summary.source_identity, 4) << "` |\n";
    o << "| Dim #7 Collapsed (Common Ref) | `" << r.baseline_summary.dim7_collapsed_common_reference << "` | `"
      << r.final_summary.dim7_collapsed_common_reference << "` |\n";
    o << "| Dim #11 Intro/Ending Preservation | `" << r.baseline_summary.dim11_verdict << "` | `"
      << r.final_summary.dim11_verdict << "` |\n";
    o << "| Musical Quality Score (D01..D12) | `" << fmtFixed(r.baseline_summary.mq_overall_score, 2) << "` | `"
      << fmtFixed(r.final_summary.mq_overall_score, 2) << "` |\n";
    o << "| Abrupt Loop CC11 Jumps | `" << r.baseline_summary.abrupt_loop_cc11_jumps << "` | `"
      << r.final_summary.abrupt_loop_cc11_jumps << "` |\n";
    o << "| Ending CC11 Snap-backs | `" << r.baseline_summary.ending_cc11_snapbacks << "` | `"
      << r.final_summary.ending_cc11_snapbacks << "` |\n";
    o << "| Bass Sub-E1 (<28) Notes | `" << r.baseline_summary.bass_below_e1_notes << "` | `"
      << r.final_summary.bass_below_e1_notes << "` |\n";
    o << "| Piano <C3 Mud Clusters | `" << r.baseline_summary.piano_mud_clusters << "` | `"
      << r.final_summary.piano_mud_clusters << "` |\n";
    o << "| Bass/Keys Low Overlap Notes | `" << r.baseline_summary.bass_keys_overlap_count << "` | `"
      << r.final_summary.bass_keys_overlap_count << "` |\n";
    o << "| Fill Turnaround Decrescendos (worst delta) | `" << r.baseline_summary.fill_decrescendo_count
      << "` (`" << fmtFixed(r.baseline_summary.worst_fill_turnaround_delta, 2) << "`) | `"
      << r.final_summary.fill_decrescendo_count << "` (`"
      << fmtFixed(r.final_summary.worst_fill_turnaround_delta, 2) << "`) |\n";

    if (!r.verifications.empty()) {
        o << "\n## Verification Outcomes\n\n";
        o << "| Proposal ID | Action | Status | Target (Before -> After) | MQ (Before -> After) | Native .stg | Reason |\n";
        o << "|---|---|---|---:|---:|---|---|\n";
        for (const auto& v : r.verifications) {
            o << "| `" << mdEscapeCell(v.proposal_id) << "`"
              << " | `" << mdEscapeCell(v.action_type) << "`"
              << " | `" << proposalOutcomeStatusName(v.status) << "`"
              << " | `" << fmtFixed(v.before_target_metric, 2) << " -> " << fmtFixed(v.after_target_metric, 2) << "`"
              << " | `" << fmtFixed(v.before_mq_score, 2) << " -> " << fmtFixed(v.after_mq_score, 2) << "`"
              << " | `" << (v.native_stg_checked ? (v.native_stg_ok ? "PASS" : "FAIL") : "N/A") << "`"
              << " | " << mdEscapeCell(v.reason) << " |\n";
        }
    }

    if (!r.proposals.empty()) {
        o << "\n## Ranked Proposal & Tier-0 Advisory Catalog\n\n";
        o << "| Rank | Tier | Action | Section | Ch | Trigger | Parameters | Rationale |\n";
        o << "|---:|---|---|---|---|---|---|---|\n";
        for (const auto& p : r.proposals) {
            o << "| " << p.priority_rank
              << " | `" << proposalRiskTierName(p.risk_tier) << "`"
              << " | `" << mdEscapeCell(p.action_type) << "`"
              << " | `" << mdEscapeCell(p.section_marker) << "`"
              << " | `" << channelLabel(p.korg_ch) << "`"
              << " | `" << mdEscapeCell(p.trigger_diagnostic) << "`"
              << " | `" << mdEscapeCell(p.parameter_summary) << "`"
              << " | " << mdEscapeCell(p.rationale) << " |\n";
        }
    } else {
        o << "\n_No correction proposals or advisories emitted; baseline style satisfies all offline checks._\n";
    }

    return o.str();
}

} // namespace ai_arranger::exporters::korg

#endif // AI_ARRANGER_EXPORTERS_KORG_STYLE_CORRECTION_PROPOSER_H
