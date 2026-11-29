#ifndef AI_ARRANGER_EXPORTERS_KORG_FIDELITY_LEDGER_H
#define AI_ARRANGER_EXPORTERS_KORG_FIDELITY_LEDGER_H

#include "engine/uasf/types.h"
#include "exporters/korg/korg_style_smf.h"
#include "exporters/korg/yamaha_voice_catalog.h"

#include <cstdint>
#include <cstdio>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

// Phase 7 (P7-M2): Deterministic Machine-Readable Event Provenance Ledger
// (`fidelity_ledger.json`) & Source Round-Trip Accounting Validator.
//
// Conservation Law (verified by validateSourceRoundTrip()):
//   source_total_events == preserved_unchanged
//                        + mandatory_target_adapted
//                        + voice_remapped
//                        + merged_track
//                        + suppressed_or_dropped
//   source_note_count   == notes_preserved
//                        + notes_adapted
//                        + notes_merged
//                        + notes_suppressed
//   unaccounted_silent_drops == 0  (ZERO silent drops permitted!)
//
// Boundaries:
//   * Portable C++20 header-only; zero JUCE/GUI/src/media dependencies.
//   * 100% deterministic, offline, zero local paths or private owner identifiers.

namespace ai_arranger::exporters::korg::quality {

enum class MergeVerdict : uint8_t {
    SafeDisjointMultiplex = 0, // Section/chord/note disjoint -> lossless multiplex
    CompatibleSameFamily  = 1, // Same family + compatible NTR/NTT -> acceptable merge
    RiskyCloseFamily      = 2, // Permitted substitute family -> flag compromise
    ForbiddenIncompatible = 3  // Cross-family or incompatible NTR/NTT -> MUST NOT MERGE
};

inline constexpr const char* mergeVerdictName(MergeVerdict v) noexcept {
    switch (v) {
        case MergeVerdict::SafeDisjointMultiplex: return "SafeDisjointMultiplex";
        case MergeVerdict::CompatibleSameFamily:  return "CompatibleSameFamily";
        case MergeVerdict::RiskyCloseFamily:      return "RiskyCloseFamily";
        case MergeVerdict::ForbiddenIncompatible: return "ForbiddenIncompatible";
    }
    return "ForbiddenIncompatible";
}

struct TrackAllocationCompromise {
    uasf::SectionType section = uasf::SectionType::Main1;
    uint8_t           src_ch = 0;
    uint8_t           casm_dest_ch = 0xFF;
    uint8_t           korg_ch = 0xFF;
    uint32_t          dropped_notes = 0;
    std::string       track_name;
    std::string       code = "STYLE_QUAL_TRACK_ALLOCATION_COMPROMISE";
    std::string       reason;
};

enum class FidelityBucket : uint8_t {
    PreservedUnchanged      = 0,
    MandatoryTargetAdapted  = 1,
    VoiceRemapped           = 2,
    MergedTrack             = 3,
    SuppressedOrDropped     = 4,
    NewlySynthesized        = 5
};

inline constexpr const char* fidelityBucketName(FidelityBucket b) noexcept {
    switch (b) {
        case FidelityBucket::PreservedUnchanged:     return "preserved_unchanged";
        case FidelityBucket::MandatoryTargetAdapted: return "mandatory_target_adapted";
        case FidelityBucket::VoiceRemapped:          return "voice_remapped";
        case FidelityBucket::MergedTrack:            return "merged_track";
        case FidelityBucket::SuppressedOrDropped:    return "suppressed_or_dropped";
        case FidelityBucket::NewlySynthesized:       return "newly_synthesized";
    }
    return "suppressed_or_dropped";
}

struct VoiceRemapRecord {
    uint8_t     src_ch = 0;
    uint8_t     korg_ch = 0xFF;
    std::string track_name;
    int         src_msb = -1;
    int         src_lsb = -1;
    int         src_pc  = -1;
    int         target_msb = -1;
    int         target_lsb = -1;
    int         target_pc  = -1;
    std::string target_name;
    MatchClass  match_class = MatchClass::UnknownUnverified;
    std::string status = "UNRESOLVED";
    uint8_t     confidence = 0;
    bool        family_conflict = false;
    std::string family;
};

struct MergeLedgerRecord {
    uasf::SectionType section = uasf::SectionType::Main1;
    uint8_t           src_ch_a = 0;
    uint8_t           src_ch_b = 0;
    uint8_t           target_korg_ch = 0xFF;
    MergeVerdict      verdict = MergeVerdict::SafeDisjointMultiplex;
    bool              compromise_flagged = false;
    std::string       reason;
};

struct SectionFidelitySummary {
    uasf::SectionType section = uasf::SectionType::Main1;
    std::string       section_name;
    uint64_t          source_notes = 0;
    uint64_t          output_notes = 0;
    uint64_t          notes_preserved = 0;
    uint64_t          notes_adapted = 0;
    uint64_t          notes_merged = 0;
    uint64_t          notes_suppressed = 0;
    uint64_t          notes_synthesized = 0;
    bool              melodic_protection_applied = false;
};

struct RoundTripValidationResult {
    bool     conservation_ok = false;
    uint64_t source_total_events = 0;
    uint64_t accounted_source_events = 0;
    int64_t  event_delta = 0; // accounted - source (MUST be 0)
    uint64_t source_note_count = 0;
    uint64_t accounted_source_notes = 0;
    int64_t  note_delta = 0;  // accounted - source (MUST be 0)
    uint64_t unaccounted_silent_drops = 0;
    uint64_t unreasoned_suppressions = 0;
    std::string summary;
};

struct FidelityLedger {
    std::string schema_version = "p7.fidelity_ledger.v1";
    std::string style_name;
    std::string conversion_mode = "faithful"; // "reference" | "faithful" | "adapt" | "enhance"

    // Total source event accounting (NoteOn + CC + PC + PitchBend + Pressure).
    uint64_t source_total_events      = 0;
    uint64_t preserved_unchanged      = 0;
    uint64_t mandatory_target_adapted = 0;
    uint64_t voice_remapped           = 0;
    uint64_t merged_track             = 0;
    uint64_t suppressed_or_dropped    = 0;
    uint64_t newly_synthesized        = 0;

    // Note-level accounting (NoteOn with vel > 0).
    uint64_t source_note_count  = 0;
    uint64_t output_note_count  = 0;
    uint64_t notes_preserved    = 0;
    uint64_t notes_adapted      = 0;
    uint64_t notes_merged       = 0;
    uint64_t notes_suppressed   = 0;
    uint64_t notes_synthesized  = 0;

    // Explicit reason histograms (no silent adaptations or drops).
    std::map<std::string, uint64_t> adaptation_reasons;
    std::map<std::string, uint64_t> suppression_reasons;
    std::map<std::string, uint64_t> synthesis_reasons;

    std::vector<VoiceRemapRecord>          voice_remaps;
    std::vector<MergeLedgerRecord>         merges;
    std::vector<TrackAllocationCompromise> compromises;
    std::vector<SectionFidelitySummary>    sections;

    // Convenience recorders keeping aggregate counters & reason histograms synchronized.
    void addPreservedEvents(uint64_t count, bool is_note = false) noexcept {
        source_total_events += count;
        preserved_unchanged += count;
        if (is_note) {
            source_note_count += count;
            notes_preserved += count;
            output_note_count += count;
        }
    }

    void addAdaptedEvents(uint64_t count, const std::string& reason, bool is_note = false) {
        if (count == 0) return;
        source_total_events += count;
        mandatory_target_adapted += count;
        adaptation_reasons[reason.empty() ? "unspecified_adaptation" : reason] += count;
        if (is_note) {
            source_note_count += count;
            notes_adapted += count;
            output_note_count += count;
        }
    }

    void addVoiceRemappedEvents(uint64_t count) noexcept {
        source_total_events += count;
        voice_remapped += count;
    }

    void addMergedEvents(uint64_t count, bool is_note = false) noexcept {
        source_total_events += count;
        merged_track += count;
        if (is_note) {
            source_note_count += count;
            notes_merged += count;
            output_note_count += count;
        }
    }

    void addSuppressedEvents(uint64_t count, const std::string& reason, bool is_note = false) {
        if (count == 0) return;
        source_total_events += count;
        suppressed_or_dropped += count;
        suppression_reasons[reason.empty() ? "unspecified_suppression" : reason] += count;
        if (is_note) {
            source_note_count += count;
            notes_suppressed += count;
        }
    }

    void addSynthesizedEvents(uint64_t count, const std::string& reason, bool is_note = false) {
        if (count == 0) return;
        newly_synthesized += count;
        synthesis_reasons[reason.empty() ? "unspecified_synthesis" : reason] += count;
        if (is_note) {
            notes_synthesized += count;
            output_note_count += count;
        }
    }
};

// Source Round-Trip Validator: verifies exact accounting conservation with zero silent drops.
inline RoundTripValidationResult validateSourceRoundTrip(const FidelityLedger& ledger) {
    RoundTripValidationResult r{};
    r.source_total_events = ledger.source_total_events;
    r.accounted_source_events =
        ledger.preserved_unchanged +
        ledger.mandatory_target_adapted +
        ledger.voice_remapped +
        ledger.merged_track +
        ledger.suppressed_or_dropped;
    r.event_delta = static_cast<int64_t>(r.accounted_source_events) -
                    static_cast<int64_t>(r.source_total_events);

    r.source_note_count = ledger.source_note_count;
    r.accounted_source_notes =
        ledger.notes_preserved +
        ledger.notes_adapted +
        ledger.notes_merged +
        ledger.notes_suppressed;
    r.note_delta = static_cast<int64_t>(r.accounted_source_notes) -
                   static_cast<int64_t>(r.source_note_count);

    const uint64_t missing_events =
        (r.source_total_events > r.accounted_source_events)
            ? (r.source_total_events - r.accounted_source_events)
            : 0ULL;
    const uint64_t missing_notes =
        (r.source_note_count > r.accounted_source_notes)
            ? (r.source_note_count - r.accounted_source_notes)
            : 0ULL;
    r.unaccounted_silent_drops = missing_events + missing_notes;

    uint64_t reasoned_suppressions = 0;
    for (const auto& [reason, ct] : ledger.suppression_reasons) {
        if (!reason.empty() && reason != "unspecified_suppression") {
            reasoned_suppressions += ct;
        }
    }
    r.unreasoned_suppressions =
        (ledger.suppressed_or_dropped > reasoned_suppressions)
            ? (ledger.suppressed_or_dropped - reasoned_suppressions)
            : 0ULL;

    r.conservation_ok = (r.event_delta == 0) &&
                        (r.note_delta == 0) &&
                        (r.unaccounted_silent_drops == 0) &&
                        (r.unreasoned_suppressions == 0);

    std::ostringstream oss;
    oss << (r.conservation_ok ? "PASS" : "FAIL")
        << " source_events=" << r.source_total_events
        << " accounted=" << r.accounted_source_events
        << " source_notes=" << r.source_note_count
        << " output_notes=" << ledger.output_note_count
        << " unaccounted_drops=" << r.unaccounted_silent_drops
        << " unreasoned_suppressions=" << r.unreasoned_suppressions;
    r.summary = oss.str();
    return r;
}

namespace ledger_detail {

inline std::string jsonEscape(std::string_view sv) {
    std::string out;
    out.reserve(sv.size() + 8);
    for (const char c : sv) {
        const unsigned char uc = static_cast<unsigned char>(c);
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b";  break;
            case '\f': out += "\\f";  break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (uc < 0x20u) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(uc));
                    out += buf;
                } else {
                    out.push_back(c);
                }
                break;
        }
    }
    return out;
}

inline void writeReasonMap(std::ostringstream& os,
                           const std::map<std::string, uint64_t>& m,
                           const char* indent) {
    os << "{";
    bool first = true;
    for (const auto& [k, v] : m) {
        if (!first) os << ",";
        first = false;
        os << "\n" << indent << "  \"" << jsonEscape(k) << "\": " << v;
    }
    if (!first) os << "\n" << indent;
    os << "}";
}

} // namespace ledger_detail

// Serializes FidelityLedger + round-trip validation verdict to deterministic JSON.
inline std::string formatFidelityLedgerJson(const FidelityLedger& ledger) {
    const auto rt = validateSourceRoundTrip(ledger);
    std::ostringstream os;
    os << "{\n";
    os << "  \"schema_version\": \"" << ledger_detail::jsonEscape(ledger.schema_version) << "\",\n";
    os << "  \"style_name\": \"" << ledger_detail::jsonEscape(ledger.style_name) << "\",\n";
    os << "  \"conversion_mode\": \"" << ledger_detail::jsonEscape(ledger.conversion_mode) << "\",\n";
    os << "  \"round_trip_validation\": {\n";
    os << "    \"conservation_ok\": " << (rt.conservation_ok ? "true" : "false") << ",\n";
    os << "    \"source_total_events\": " << rt.source_total_events << ",\n";
    os << "    \"accounted_source_events\": " << rt.accounted_source_events << ",\n";
    os << "    \"event_delta\": " << rt.event_delta << ",\n";
    os << "    \"source_note_count\": " << rt.source_note_count << ",\n";
    os << "    \"accounted_source_notes\": " << rt.accounted_source_notes << ",\n";
    os << "    \"note_delta\": " << rt.note_delta << ",\n";
    os << "    \"unaccounted_silent_drops\": " << rt.unaccounted_silent_drops << ",\n";
    os << "    \"unreasoned_suppressions\": " << rt.unreasoned_suppressions << ",\n";
    os << "    \"summary\": \"" << ledger_detail::jsonEscape(rt.summary) << "\"\n";
    os << "  },\n";

    os << "  \"event_counts\": {\n";
    os << "    \"source_total_events\": " << ledger.source_total_events << ",\n";
    os << "    \"preserved_unchanged\": " << ledger.preserved_unchanged << ",\n";
    os << "    \"mandatory_target_adapted\": " << ledger.mandatory_target_adapted << ",\n";
    os << "    \"voice_remapped\": " << ledger.voice_remapped << ",\n";
    os << "    \"merged_track\": " << ledger.merged_track << ",\n";
    os << "    \"suppressed_or_dropped\": " << ledger.suppressed_or_dropped << ",\n";
    os << "    \"newly_synthesized\": " << ledger.newly_synthesized << "\n";
    os << "  },\n";

    os << "  \"note_counts\": {\n";
    os << "    \"source_note_count\": " << ledger.source_note_count << ",\n";
    os << "    \"output_note_count\": " << ledger.output_note_count << ",\n";
    os << "    \"notes_preserved\": " << ledger.notes_preserved << ",\n";
    os << "    \"notes_adapted\": " << ledger.notes_adapted << ",\n";
    os << "    \"notes_merged\": " << ledger.notes_merged << ",\n";
    os << "    \"notes_suppressed\": " << ledger.notes_suppressed << ",\n";
    os << "    \"notes_synthesized\": " << ledger.notes_synthesized << "\n";
    os << "  },\n";

    os << "  \"adaptation_reasons\": ";
    ledger_detail::writeReasonMap(os, ledger.adaptation_reasons, "  ");
    os << ",\n";

    os << "  \"suppression_reasons\": ";
    ledger_detail::writeReasonMap(os, ledger.suppression_reasons, "  ");
    os << ",\n";

    os << "  \"synthesis_reasons\": ";
    ledger_detail::writeReasonMap(os, ledger.synthesis_reasons, "  ");
    os << ",\n";

    os << "  \"voice_remaps\": [";
    for (size_t i = 0; i < ledger.voice_remaps.size(); ++i) {
        const auto& v = ledger.voice_remaps[i];
        if (i > 0) os << ",";
        os << "\n    {"
           << "\"src_ch\": " << int(v.src_ch)
           << ", \"korg_ch\": " << int(v.korg_ch)
           << ", \"track_name\": \"" << ledger_detail::jsonEscape(v.track_name) << "\""
           << ", \"src_voice\": [" << v.src_msb << ", " << v.src_lsb << ", " << v.src_pc << "]"
           << ", \"target_voice\": [" << v.target_msb << ", " << v.target_lsb << ", " << v.target_pc << "]"
           << ", \"target_name\": \"" << ledger_detail::jsonEscape(v.target_name) << "\""
           << ", \"family\": \"" << ledger_detail::jsonEscape(v.family) << "\""
           << ", \"match_class\": \"" << matchClassStatusString(v.match_class) << "\""
           << ", \"status\": \"" << ledger_detail::jsonEscape(v.status) << "\""
           << ", \"confidence\": " << int(v.confidence)
           << ", \"family_conflict\": " << (v.family_conflict ? "true" : "false")
           << "}";
    }
    if (!ledger.voice_remaps.empty()) os << "\n  ";
    os << "],\n";

    os << "  \"merges\": [";
    for (size_t i = 0; i < ledger.merges.size(); ++i) {
        const auto& m = ledger.merges[i];
        if (i > 0) os << ",";
        os << "\n    {"
           << "\"src_ch_a\": " << int(m.src_ch_a)
           << ", \"src_ch_b\": " << int(m.src_ch_b)
           << ", \"target_korg_ch\": " << int(m.target_korg_ch)
           << ", \"verdict\": \"" << mergeVerdictName(m.verdict) << "\""
           << ", \"compromise_flagged\": " << (m.compromise_flagged ? "true" : "false")
           << ", \"reason\": \"" << ledger_detail::jsonEscape(m.reason) << "\""
           << "}";
    }
    if (!ledger.merges.empty()) os << "\n  ";
    os << "],\n";

    os << "  \"compromises\": [";
    for (size_t i = 0; i < ledger.compromises.size(); ++i) {
        const auto& c = ledger.compromises[i];
        if (i > 0) os << ",";
        os << "\n    {"
           << "\"src_ch\": " << int(c.src_ch)
           << ", \"casm_dest_ch\": " << int(c.casm_dest_ch)
           << ", \"korg_ch\": " << int(c.korg_ch)
           << ", \"dropped_notes\": " << c.dropped_notes
           << ", \"track_name\": \"" << ledger_detail::jsonEscape(c.track_name) << "\""
           << ", \"code\": \"" << ledger_detail::jsonEscape(c.code) << "\""
           << ", \"reason\": \"" << ledger_detail::jsonEscape(c.reason) << "\""
           << "}";
    }
    if (!ledger.compromises.empty()) os << "\n  ";
    os << "],\n";

    os << "  \"sections\": [";
    for (size_t i = 0; i < ledger.sections.size(); ++i) {
        const auto& s = ledger.sections[i];
        if (i > 0) os << ",";
        os << "\n    {"
           << "\"section_name\": \"" << ledger_detail::jsonEscape(s.section_name) << "\""
           << ", \"source_notes\": " << s.source_notes
           << ", \"output_notes\": " << s.output_notes
           << ", \"notes_preserved\": " << s.notes_preserved
           << ", \"notes_adapted\": " << s.notes_adapted
           << ", \"notes_merged\": " << s.notes_merged
           << ", \"notes_suppressed\": " << s.notes_suppressed
           << ", \"notes_synthesized\": " << s.notes_synthesized
           << ", \"melodic_protection_applied\": " << (s.melodic_protection_applied ? "true" : "false")
           << "}";
    }
    if (!ledger.sections.empty()) os << "\n  ";
    os << "]\n";
    os << "}\n";
    return os.str();
}

} // namespace ai_arranger::exporters::korg::quality

#endif // AI_ARRANGER_EXPORTERS_KORG_FIDELITY_LEDGER_H
