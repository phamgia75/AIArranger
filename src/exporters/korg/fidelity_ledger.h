#ifndef AI_ARRANGER_EXPORTERS_KORG_FIDELITY_LEDGER_H
#define AI_ARRANGER_EXPORTERS_KORG_FIDELITY_LEDGER_H

#include "engine/uasf/types.h"
#include "exporters/korg/korg_style_smf.h"
#include "exporters/korg/yamaha_voice_catalog.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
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
//                        + notes_voice_remapped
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
    // P7.1-M5: why no partner was accepted (strongest rejected candidate) and what the user may do by hand.
    std::string       blocking_reason;                  // e.g. "korg_5_acc_capacity_exhausted_plus_ntt_incompatible"
    uint8_t           blocking_src_ch = 0xFF;           // occupant that blocked the strongest candidate merge (0xFF = none)
    uint8_t           blocking_korg_ch = 0xFF;
    std::string       blocking_detail;                  // (ntr,ntt,bass,note_low,note_high,rtr) of both tracks
    bool              review_decision_required = true;  // never auto-accepted: the owner decides in Style Edit
    std::string       manual_style_edit_note;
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
    uint64_t          notes_voice_remapped = 0;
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
    uint64_t actual_output_note_count = 0;
    int64_t  output_note_delta = 0; // actual_output - ledger.output_note_count (MUST be 0 when verified)
    uint64_t unaccounted_silent_drops = 0;
    uint64_t unreasoned_suppressions = 0;
    std::string summary;
};

struct FidelityLedger {
    std::string schema_version = "p7.fidelity_ledger.v1";
    std::string style_name;
    std::string conversion_mode = "faithful"; // "reference" | "faithful" | "adapt" | "enhance"

    // Total source event accounting (NoteOn + CC + PC + PitchBend + Pressure).
    // Populated ONCE independently from the input StyleDefinition (never auto-incremented by add* mutators!).
    uint64_t source_total_events      = 0;
    uint64_t preserved_unchanged      = 0;
    uint64_t mandatory_target_adapted = 0;
    uint64_t voice_remapped           = 0;
    uint64_t merged_track             = 0;
    uint64_t suppressed_or_dropped    = 0;
    uint64_t newly_synthesized        = 0;

    // Note-level accounting (NoteOn with vel > 0).
    uint64_t source_note_count        = 0;
    uint64_t output_note_count        = 0;
    uint64_t actual_output_note_count = 0;
    bool     output_note_count_verified = false;
    uint64_t notes_preserved          = 0;
    uint64_t notes_adapted            = 0;
    uint64_t notes_voice_remapped     = 0;
    uint64_t notes_merged             = 0;
    uint64_t notes_suppressed         = 0;
    uint64_t notes_synthesized        = 0;

    // Explicit reason histograms (no silent adaptations or drops).
    std::map<std::string, uint64_t> adaptation_reasons;
    std::map<std::string, uint64_t> suppression_reasons;
    std::map<std::string, uint64_t> synthesis_reasons;

    // P7.1-M2: immutable raw-SOURCE diagnostics, captured from the parsed source BEFORE any target adaptation.
    // converted.mid is a target-compatible conversion, never raw lossless source bytes.
    uint64_t raw_source_note_count          = 0;
    uint64_t raw_source_section_count       = 0;
    uint64_t raw_source_track_count         = 0;
    uint64_t raw_source_casm_track_count    = 0;
    uint64_t raw_source_same_pitch_overlaps = 0;   // NoteOn while the same (section, channel, pitch) is still sounding
    // NoteOns whose same-tick CC7/CC11 follows them in source order; the target always orders controllers before NoteOns
    // on a tick (recorded as an adaptation, never silently "unchanged").
    uint64_t raw_source_same_tick_cc_after_noteon_notes = 0;
    // P7.1-M2: target-side lifecycle accounting.
    uint64_t same_pitch_retrigger_closures  = 0;   // reason same_pitch_lifecycle_retrigger_close
    uint64_t unrepresentable_same_tick_overlaps = 0;

    std::vector<VoiceRemapRecord>          voice_remaps;
    std::vector<MergeLedgerRecord>         merges;
    std::vector<TrackAllocationCompromise> compromises;
    std::vector<SectionFidelitySummary>    sections;

    // Set independent source totals ONCE from raw input StyleDefinition.
    void setSourceTotals(uint64_t total_events, uint64_t total_notes) noexcept {
        source_total_events = total_events;
        source_note_count = total_notes;
    }

    // Set independent emitted NoteOn count scanned directly from output Style elements.
    void setActualOutputNotes(uint64_t actual_notes) noexcept {
        actual_output_note_count = actual_notes;
        output_note_count_verified = true;
    }

    // Convenience recorders keeping aggregate counters & reason histograms synchronized.
    // NOTE: These NEVER mutate source_total_events or source_note_count, so any silent
    // drop or double-count causes validateSourceRoundTrip() to FAIL!
    void addPreservedEvents(uint64_t count, bool is_note = false) noexcept {
        if (count == 0) return;
        preserved_unchanged += count;
        if (is_note) {
            notes_preserved += count;
            output_note_count += count;
        }
    }

    void addAdaptedEvents(uint64_t count, const std::string& reason, bool is_note = false) {
        if (count == 0) return;
        mandatory_target_adapted += count;
        adaptation_reasons[reason.empty() ? "unspecified_adaptation" : reason] += count;
        if (is_note) {
            notes_adapted += count;
            output_note_count += count;
        }
    }

    void addVoiceRemappedEvents(uint64_t count, bool is_note = false) noexcept {
        if (count == 0) return;
        voice_remapped += count;
        if (is_note) {
            notes_voice_remapped += count;
            output_note_count += count;
        }
    }

    void addMergedEvents(uint64_t count, bool is_note = false) noexcept {
        if (count == 0) return;
        merged_track += count;
        if (is_note) {
            notes_merged += count;
            output_note_count += count;
        }
    }

    void addSuppressedEvents(uint64_t count, const std::string& reason, bool is_note = false) {
        if (count == 0) return;
        suppressed_or_dropped += count;
        suppression_reasons[reason.empty() ? "unspecified_suppression" : reason] += count;
        if (is_note) {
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

    // Reclassify already-counted source events/notes that were removed downstream
    // (e.g., Stage 6b proprietary CC strip, same-tick CC dedup, post-groove last-tick drop,
    // or Mode B/C note pruning) from preserved/adapted/merged into suppressed_or_dropped.
    void reclassifySourceEventsToSuppressed(uint64_t count, const std::string& reason, bool is_note = false) {
        if (count == 0) return;
        const std::string rkey = reason.empty() ? "unspecified_suppression" : reason;
        if (is_note) {
            uint64_t rem = count;
            auto takeFrom = [&](uint64_t& noteBucket, uint64_t& evBucket) {
                const uint64_t take = (rem < noteBucket) ? rem : noteBucket;
                noteBucket -= take;
                if (evBucket >= take) evBucket -= take;
                else evBucket = 0;
                rem -= take;
            };
            takeFrom(notes_preserved, preserved_unchanged);
            takeFrom(notes_adapted, mandatory_target_adapted);
            takeFrom(notes_voice_remapped, voice_remapped);
            takeFrom(notes_merged, merged_track);
            const uint64_t moved = count - rem;
            if (moved > 0) {
                notes_suppressed += moved;
                suppressed_or_dropped += moved;
                suppression_reasons[rkey] += moved;
                if (output_note_count >= moved) output_note_count -= moved;
                else output_note_count = 0;
            }
            if (rem > 0) {
                // Remaining notes came from synthesized CV clones rather than original source notes.
                removeSynthesizedEvents(rem, "cv_clone_bar", true);
            }
        } else {
            uint64_t rem = count;
            // Only take from non-note portion of preserved/adapted/merged so note accounting stays intact.
            const uint64_t availPres = (preserved_unchanged > notes_preserved) ? (preserved_unchanged - notes_preserved) : 0ULL;
            const uint64_t tPres = (rem < availPres) ? rem : availPres;
            preserved_unchanged -= tPres;
            rem -= tPres;
            const uint64_t availAdapt = (mandatory_target_adapted > notes_adapted) ? (mandatory_target_adapted - notes_adapted) : 0ULL;
            const uint64_t tAdapt = (rem < availAdapt) ? rem : availAdapt;
            mandatory_target_adapted -= tAdapt;
            rem -= tAdapt;
            const uint64_t availMerg = (merged_track > notes_merged) ? (merged_track - notes_merged) : 0ULL;
            const uint64_t tMerg = (rem < availMerg) ? rem : availMerg;
            merged_track -= tMerg;
            rem -= tMerg;
            const uint64_t moved = count - rem;
            if (moved > 0) {
                suppressed_or_dropped += moved;
                suppression_reasons[rkey] += moved;
            }
            if (rem > 0) {
                // Any excess CC removed came from synthesized events (e.g. loop resets or CV-cloned CCs).
                removeSynthesizedEvents(rem, "", false);
            }
        }
    }

    void removeSynthesizedEvents(uint64_t count, const std::string& reason, bool is_note = false) {
        if (count == 0) return;
        const uint64_t takeEv = (count < newly_synthesized) ? count : newly_synthesized;
        newly_synthesized -= takeEv;
        if (!reason.empty()) {
            auto it = synthesis_reasons.find(reason);
            if (it != synthesis_reasons.end()) {
                if (it->second > takeEv) it->second -= takeEv;
                else synthesis_reasons.erase(it);
            }
        }
        uint64_t reasonTotal = 0;
        for (const auto& entry : synthesis_reasons) reasonTotal += entry.second;
        if (reasonTotal > newly_synthesized) {
            if (synthesis_reasons.size() == 1 && newly_synthesized > 0) {
                synthesis_reasons.begin()->second = newly_synthesized;
            } else {
                // With several possible origins, the removed event's reason is unknown.
                synthesis_reasons.clear();
                if (newly_synthesized > 0) synthesis_reasons["unspecified_synthesis"] = newly_synthesized;
            }
        }
        if (is_note) {
            const uint64_t takeNote = (count < notes_synthesized) ? count : notes_synthesized;
            notes_synthesized -= takeNote;
            if (output_note_count >= takeNote) output_note_count -= takeNote;
            else output_note_count = 0;
        }
    }
};

// Independently count NoteOn (vel > 0) events in a Korg Style SMF.
inline uint64_t countKorgStyleNoteOns(const Style& style) noexcept {
    uint64_t total = 0;
    for (const auto& el : style.elements) {
        for (const auto& ev : el.events) {
            if ((ev.status & 0xF0u) == 0x90u && ev.d2 > 0u) ++total;
        }
    }
    return total;
}

// Reconcile a Mode A FidelityLedger against an accepted Mode B / Mode C re-orchestrated Style
// so `fidelity_ledger.json` matches the actual emitted SMF NoteOn counts with ZERO discrepancy!
inline void reconcileLedgerForReorchestratedStyle(
    FidelityLedger& ledger,
    const Style& baselineStyle,
    const Style& candidateStyle,
    const std::string& effectiveModeName) {
    ledger.conversion_mode = effectiveModeName;

    auto markerToSectionPrefix = [](const std::string& marker) -> std::string {
        if (marker == "br") return "br";
        if (marker.size() >= 2 &&
            (marker[0] == 'i' || marker[0] == 'v' || marker[0] == 'f' || marker[0] == 'e') &&
            marker[1] >= '1' && marker[1] <= '4') {
            return marker.substr(0, 2);
        }
        return marker;
    };
    auto sectionTypeToPrefix = [](uasf::SectionType st) -> std::string {
        switch (st) {
            case uasf::SectionType::Intro1:  return "i1";
            case uasf::SectionType::Intro2:  return "i2";
            case uasf::SectionType::Intro3:  return "i3";
            case uasf::SectionType::Main1:   return "v1";
            case uasf::SectionType::Main2:   return "v2";
            case uasf::SectionType::Main3:   return "v3";
            case uasf::SectionType::Main4:   return "v4";
            case uasf::SectionType::Fill1:   return "f1";
            case uasf::SectionType::Fill2:   return "f2";
            case uasf::SectionType::Fill3:   return "f3";
            case uasf::SectionType::Fill4:   return "f4";
            case uasf::SectionType::Break:   return "br";
            case uasf::SectionType::Ending1: return "e1";
            case uasf::SectionType::Ending2: return "e2";
            case uasf::SectionType::Ending3: return "e3";
            default: return "";
        }
    };

    struct TrackedNote {
        std::string marker;
        uint8_t channel;
        uint32_t on;
        uint32_t off;
        uint8_t pitch;
        uint8_t velocity;
        uint64_t id;
        uint8_t bucket;
    };
    auto collect = [](const Style& style) {
        std::vector<TrackedNote> notes;
        for (const auto& el : style.elements) {
            std::map<std::pair<uint8_t, uint8_t>, std::vector<size_t>> pending;
            for (const auto& ev : el.events) {
                const auto type = ev.status & 0xf0u;
                const auto channel = static_cast<uint8_t>(ev.status & 0x0fu);
                auto& queue = pending[{channel, ev.d1}];
                if (type == 0x90u && ev.d2) {
                    queue.push_back(notes.size());
                    notes.push_back({el.marker, channel, ev.tick, UINT32_MAX, ev.d1, ev.d2,
                                     ev.provenance_id, ev.provenance_bucket});
                } else if ((type == 0x80u || (type == 0x90u && !ev.d2)) && !queue.empty()) {
                    auto match = ev.provenance_id ? std::find_if(queue.begin(), queue.end(), [&](size_t index) {
                        return notes[index].id == ev.provenance_id;
                    }) : queue.begin();
                    if (match == queue.end()) match = queue.begin();
                    notes[*match].off = ev.tick;
                    queue.erase(match);
                }
            }
        }
        return notes;
    };
    const auto baseline = collect(baselineStyle);
    const auto candidate = collect(candidateStyle);
    const bool identical = baseline.size() == candidate.size() &&
        std::equal(baseline.begin(), baseline.end(), candidate.begin(), [](const TrackedNote& a, const TrackedNote& b) {
            return std::tie(a.marker, a.channel, a.on, a.off, a.pitch, a.velocity, a.id, a.bucket) ==
                   std::tie(b.marker, b.channel, b.on, b.off, b.pitch, b.velocity, b.id, b.bucket);
        });
    if (identical) return;
    std::map<uint64_t, const TrackedNote*> original;
    for (const auto& n : baseline) if (n.id) original.try_emplace(n.id, &n);
    std::set<uint64_t> survived;
    std::set<std::string> baselinePrefixes;
    for (const auto& n : baseline) baselinePrefixes.insert(markerToSectionPrefix(n.marker));
    ledger.sections.reserve(ledger.sections.size() + candidateStyle.elements.size());
    std::map<std::string, SectionFidelitySummary*> sections;
    for (auto& sf : ledger.sections) {
        const auto prefix = sectionTypeToPrefix(sf.section);
        if (!prefix.empty()) sections[prefix] = &sf;
    }
    std::map<std::string, uint64_t> candidateOutput, candidateSynth;
    for (const auto& n : candidate) {
        const auto prefix = markerToSectionPrefix(n.marker);
        ++candidateOutput[prefix];
        const auto it = original.find(n.id);
        if (!n.id || it == original.end() || it->second->marker != n.marker || !survived.insert(n.id).second) {
            ++candidateSynth[prefix];
            continue;
        }
        const auto& b = *it->second;
        const bool changed = n.channel != b.channel || n.on != b.on || n.off != b.off ||
                             n.pitch != b.pitch || n.velocity != b.velocity;
        if (changed && b.bucket == static_cast<uint8_t>(NoteProvenance::SourcePreserved)) {
            if (ledger.notes_preserved && ledger.preserved_unchanged) {
                --ledger.notes_preserved;
                --ledger.preserved_unchanged;
                ++ledger.notes_adapted;
                ++ledger.mandatory_target_adapted;
                ++ledger.adaptation_reasons["mode_b_c_reorchestration"];
            }
            if (auto sec = sections.find(prefix); sec != sections.end() && sec->second->notes_preserved) {
                --sec->second->notes_preserved;
                ++sec->second->notes_adapted;
            }
        }
    }
    for (const auto& [id, note] : original) {
        if (survived.count(id)) continue;
        uint64_t* noteBucket = nullptr;
        uint64_t* eventBucket = nullptr;
        auto sec = sections.find(markerToSectionPrefix(note->marker));
        uint64_t* sectionBucket = nullptr;
        switch (static_cast<NoteProvenance>(note->bucket)) {
            case NoteProvenance::SourcePreserved:
                noteBucket = &ledger.notes_preserved; eventBucket = &ledger.preserved_unchanged;
                if (sec != sections.end()) sectionBucket = &sec->second->notes_preserved;
                break;
            case NoteProvenance::SourceAdapted:
                noteBucket = &ledger.notes_adapted; eventBucket = &ledger.mandatory_target_adapted;
                if (sec != sections.end()) sectionBucket = &sec->second->notes_adapted;
                break;
            case NoteProvenance::SourceVoiceRemapped:
                noteBucket = &ledger.notes_voice_remapped; eventBucket = &ledger.voice_remapped;
                if (sec != sections.end()) sectionBucket = &sec->second->notes_voice_remapped;
                break;
            case NoteProvenance::SourceMerged:
                noteBucket = &ledger.notes_merged; eventBucket = &ledger.merged_track;
                if (sec != sections.end()) sectionBucket = &sec->second->notes_merged;
                break;
            default: break;
        }
        if (noteBucket && *noteBucket && *eventBucket) {
            --*noteBucket; --*eventBucket;
            ++ledger.notes_suppressed; ++ledger.suppressed_or_dropped;
            ++ledger.suppression_reasons["mode_b_c_reorchestration"];
            if (sectionBucket && *sectionBucket) { --*sectionBucket; ++sec->second->notes_suppressed; }
        }
    }
    uint64_t synth = 0;
    for (const auto& [prefix, count] : candidateSynth) synth += count;
    if (synth > ledger.notes_synthesized)
        ledger.addSynthesizedEvents(synth - ledger.notes_synthesized, "mode_b_c_reorchestration", true);
    else if (synth < ledger.notes_synthesized)
        ledger.removeSynthesizedEvents(ledger.notes_synthesized - synth, "", true);
    for (const auto& [prefix, count] : candidateOutput) {
        (void)count;
        if (sections.count(prefix) || baselinePrefixes.count(prefix)) continue;
        for (const auto section : {uasf::SectionType::Intro1, uasf::SectionType::Intro2, uasf::SectionType::Intro3,
                                   uasf::SectionType::Main1, uasf::SectionType::Main2, uasf::SectionType::Main3,
                                   uasf::SectionType::Main4, uasf::SectionType::Fill1, uasf::SectionType::Fill2,
                                   uasf::SectionType::Fill3, uasf::SectionType::Fill4, uasf::SectionType::Break,
                                   uasf::SectionType::Ending1, uasf::SectionType::Ending2, uasf::SectionType::Ending3}) {
            if (sectionTypeToPrefix(section) == prefix) {
                SectionFidelitySummary summary{};
                summary.section = section;
                summary.section_name = prefix;
                ledger.sections.push_back(std::move(summary));
                sections[prefix] = &ledger.sections.back();
                break;
            }
        }
    }
    for (auto& [prefix, sf] : sections) {
        sf->output_notes = candidateOutput[prefix];
        sf->notes_synthesized = candidateSynth[prefix];
    }
    const uint64_t actualCandNotes = countKorgStyleNoteOns(candidateStyle);
    ledger.output_note_count = ledger.notes_preserved + ledger.notes_adapted + ledger.notes_voice_remapped + ledger.notes_merged + synth;
    ledger.setActualOutputNotes(actualCandNotes);
}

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
        ledger.notes_voice_remapped +
        ledger.notes_merged +
        ledger.notes_suppressed;
    r.note_delta = static_cast<int64_t>(r.accounted_source_notes) -
                   static_cast<int64_t>(r.source_note_count);

    r.actual_output_note_count = ledger.output_note_count_verified
                                     ? ledger.actual_output_note_count
                                     : ledger.output_note_count;
    r.output_note_delta = static_cast<int64_t>(r.actual_output_note_count) -
                          static_cast<int64_t>(ledger.output_note_count);

    const uint64_t missing_events =
        (r.source_total_events > r.accounted_source_events)
            ? (r.source_total_events - r.accounted_source_events)
            : 0ULL;
    const uint64_t missing_notes =
        (r.source_note_count > r.accounted_source_notes)
            ? (r.source_note_count - r.accounted_source_notes)
            : 0ULL;
    const uint64_t missing_output_notes =
        (ledger.output_note_count_verified && ledger.output_note_count > ledger.actual_output_note_count)
            ? (ledger.output_note_count - ledger.actual_output_note_count)
            : 0ULL;
    r.unaccounted_silent_drops = missing_events + missing_notes + missing_output_notes;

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
                        (!ledger.output_note_count_verified || r.output_note_delta == 0) &&
                        (r.unaccounted_silent_drops == 0) &&
                        (r.unreasoned_suppressions == 0);

    std::ostringstream oss;
    oss << (r.conservation_ok ? "PASS" : "FAIL")
        << " source_events=" << r.source_total_events
        << " accounted=" << r.accounted_source_events
        << " source_notes=" << r.source_note_count
        << " output_notes=" << ledger.output_note_count
        << " actual_output_notes=" << r.actual_output_note_count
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
    os << "    \"actual_output_note_count\": " << rt.actual_output_note_count << ",\n";
    os << "    \"output_note_delta\": " << rt.output_note_delta << ",\n";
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
    os << "    \"notes_voice_remapped\": " << ledger.notes_voice_remapped << ",\n";
    os << "    \"notes_merged\": " << ledger.notes_merged << ",\n";
    os << "    \"notes_suppressed\": " << ledger.notes_suppressed << ",\n";
    os << "    \"notes_synthesized\": " << ledger.notes_synthesized << "\n";
    os << "  },\n";

    os << "  \"raw_source_diagnostics\": {\n";
    os << "    \"scope\": \"parsed source before any target adaptation; converted.mid is a target-compatible conversion, not raw lossless source bytes\",\n";
    os << "    \"raw_source_note_count\": " << ledger.raw_source_note_count << ",\n";
    os << "    \"raw_source_section_count\": " << ledger.raw_source_section_count << ",\n";
    os << "    \"raw_source_track_count\": " << ledger.raw_source_track_count << ",\n";
    os << "    \"raw_source_casm_track_count\": " << ledger.raw_source_casm_track_count << ",\n";
    os << "    \"raw_source_same_pitch_overlaps\": " << ledger.raw_source_same_pitch_overlaps << ",\n";
    os << "    \"raw_source_same_tick_cc_after_noteon_notes\": " << ledger.raw_source_same_tick_cc_after_noteon_notes << ",\n";
    os << "    \"target_controller_before_noteon_order_applied\": true,\n";
    os << "    \"target_same_pitch_retrigger_closures\": " << ledger.same_pitch_retrigger_closures << ",\n";
    os << "    \"unrepresentable_same_tick_overlap\": " << ledger.unrepresentable_same_tick_overlaps << "\n";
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
           << ", \"blocking_reason\": \"" << ledger_detail::jsonEscape(c.blocking_reason) << "\""
           << ", \"blocking_src_ch\": " << int(c.blocking_src_ch)
           << ", \"blocking_korg_ch\": " << int(c.blocking_korg_ch)
           << ", \"blocking_detail\": \"" << ledger_detail::jsonEscape(c.blocking_detail) << "\""
           << ", \"review_decision_required\": " << (c.review_decision_required ? "true" : "false")
           << ", \"manual_style_edit_note\": \"" << ledger_detail::jsonEscape(c.manual_style_edit_note) << "\""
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
           << ", \"notes_voice_remapped\": " << s.notes_voice_remapped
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
