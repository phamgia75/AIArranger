#ifndef AI_ARRANGER_EXPORTERS_KORG_CASM_TRACK_ALLOCATOR_H
#define AI_ARRANGER_EXPORTERS_KORG_CASM_TRACK_ALLOCATOR_H

#include "engine/uasf/types.h"
#include "exporters/korg/fidelity_ledger.h"
#include "exporters/korg/korg_style_smf.h"
#include "exporters/korg/megavoice_sanitizer.h"
#include "exporters/korg/megavoice_translator.h"
#include "exporters/korg/timbre_profiler.h"
#include "exporters/korg/yamaha_voice_catalog.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

// Phase 7 (P7-M4): Section-Aware 8-Track Korg Pa5X CASM Track Allocator &
// Merge-Compatibility Validator.
//
// Solves RC-02 (CASM truncation/splitting, per-section dest_channel routing,
// silent kDropChannel drops for active dest < 8 tracks like SubLead, and
// destructive incompatible multi-track merging onto Acc1..Acc5).
//
// Invariants:
//   * Portable C++20 header-only; zero JUCE/GUI/src/media dependencies.
//   * 100% deterministic, offline, strictly read-only analysis producing an
//     explicit StyleAllocationPlan.
//   * NEVER silently drops an active track (zero unaccounted drops!).
//   * NEVER merges simultaneous incompatible voices (ForbiddenIncompatible
//     either reallocates to a free Acc1..Acc5 slot or emits an explicit
//     TrackAllocationCompromise).

namespace ai_arranger::exporters::korg::quality {

enum class ChannelPairRelation : uint8_t {
    SectionDisjoint   = 0, // Never active in the same section
    ChordMuteDisjoint = 1, // Same section, non-overlapping chord_mute_mask
    NoteMuteDisjoint  = 2, // Same section, non-overlapping note_mute_mask
    SameTimeOverlap   = 3  // Active simultaneously in the same section
};

inline constexpr const char* channelPairRelationName(ChannelPairRelation r) noexcept {
    switch (r) {
        case ChannelPairRelation::SectionDisjoint:   return "SectionDisjoint";
        case ChannelPairRelation::ChordMuteDisjoint: return "ChordMuteDisjoint";
        case ChannelPairRelation::NoteMuteDisjoint:  return "NoteMuteDisjoint";
        case ChannelPairRelation::SameTimeOverlap:   return "SameTimeOverlap";
    }
    return "SameTimeOverlap";
}

// MergeVerdict and TrackAllocationCompromise are defined in fidelity_ledger.h.

struct MergeCompatibilityReport {
    MergeVerdict        verdict = MergeVerdict::ForbiddenIncompatible;
    ChannelPairRelation relation = ChannelPairRelation::SameTimeOverlap;
    uint8_t             src_ch_a = 0;
    uint8_t             src_ch_b = 0;
    uint8_t             target_korg_ch = 0xFF;
    uint32_t            overlapping_sections = 0;
    uint32_t            overlapping_ticks = 0;
    bool                ntr_ntt_compatible = false;
    bool                voice_family_compatible = false;
    bool                compromise_required = false;
    std::string         reason;
};

enum class AllocationOutcome : uint8_t {
    DirectCanonicalSlot        = 0, // Mapped 1:1 to canonical Korg slot (8..15)
    SectionMultiplexedDisjoint = 1, // Shares Korg slot with a section-disjoint source channel
    ReallocatedToFreeAccSlot   = 2, // Reassigned (e.g., dest<8 or collision avoidance) to free Acc1..5
    SuppressedFxTrigger        = 3, // Dedicated MegaVoice FX trigger track suppressed cleanly
    MergedCompatible           = 4, // Compatible same-family/disjoint-mute merge
    DeferredCapacityExceeded   = 5  // >5 simultaneous incompatible melodic tracks -> explicit compromise
};

inline constexpr const char* allocationOutcomeName(AllocationOutcome o) noexcept {
    switch (o) {
        case AllocationOutcome::DirectCanonicalSlot:        return "DirectCanonicalSlot";
        case AllocationOutcome::SectionMultiplexedDisjoint: return "SectionMultiplexedDisjoint";
        case AllocationOutcome::ReallocatedToFreeAccSlot:   return "ReallocatedToFreeAccSlot";
        case AllocationOutcome::SuppressedFxTrigger:        return "SuppressedFxTrigger";
        case AllocationOutcome::MergedCompatible:           return "MergedCompatible";
        case AllocationOutcome::DeferredCapacityExceeded:   return "DeferredCapacityExceeded";
    }
    return "DeferredCapacityExceeded";
}

struct SectionTrackAssignment {
    uasf::SectionType section = uasf::SectionType::Main1;
    uint8_t           src_ch = 0;
    uint8_t           casm_dest_ch = 0xFF;
    uint8_t           korg_ch = 0xFF;
    AllocationOutcome outcome = AllocationOutcome::DirectCanonicalSlot;
    bool              compromise_flagged = false;
    uint32_t          note_count = 0;
    std::string       track_name;
    std::string       voice_summary;
    std::string       reason;
};

struct StyleAllocationPlan {
    std::vector<SectionTrackAssignment>    assignments;
    std::vector<MergeCompatibilityReport>  merge_reports;
    std::vector<TrackAllocationCompromise> compromises;

    // Fast lookup: (section_index, src_ch) -> assigned korg_ch (or kDropChannel if suppressed/deferred)
    std::map<std::pair<size_t, uint8_t>, SectionTrackAssignment> by_section_idx_and_src;

    uint32_t total_active_section_tracks = 0;
    uint32_t direct_assigned             = 0;
    uint32_t section_multiplexed         = 0;
    uint32_t reallocated_free_slot       = 0;
    uint32_t suppressed_fx_tracks        = 0;
    uint32_t merged_compatible           = 0;
    uint32_t deferred_capacity           = 0;
    uint32_t incompatible_merges_prevented = 0;
    uint32_t silent_drops                = 0; // Invariant: ALWAYS 0!
};

struct TrackAllocationOptions {
    bool reference_mode = false;          // Mode 0: prefer reallocating FX tracks over suppressing when free slot exists
    bool fx_suppression_requires_fx_range = false; // Mode A: an "FX"-named track is suppressed only if its notes are FX-range triggers
    bool suppress_dedicated_fx = true;    // Mode A/B: suppress pure MegaVoice FX trigger tracks cleanly
    std::map<uint8_t, uint8_t> flat_route_fallback; // Fallback route when track lacks CASM dest_channel
};

namespace allocator_detail {

inline uint32_t countTrackNoteOns(const uasf::TrackDefinition& tr) noexcept {
    uint32_t ct = 0;
    for (const auto& e : tr.events) {
        if (e.type == uasf::MidiEventType::NoteOn && e.data2 > 0) ++ct;
    }
    return ct;
}

inline CasmTrackView casmViewFromTrack(const uasf::TrackDefinition& tr) noexcept {
    CasmTrackView v{};
    v.src_ch = tr.midi_channel;
    v.dest_ch = tr.articulation.has_casm_meta ? tr.articulation.dest_channel : tr.midi_channel;
    v.ntr = tr.articulation.ntr;
    v.ntt = tr.articulation.ntt;
    v.ntt_bass = tr.articulation.ntt_bass;
    v.high_key = tr.articulation.high_key;
    v.note_low = tr.articulation.note_low;
    v.note_high = tr.articulation.note_high;
    v.rtr = tr.articulation.rtr;
    v.source_chord_root = tr.articulation.source_chord_root;
    v.source_chord_type = tr.articulation.source_chord_type;
    v.note_mute_mask = tr.articulation.note_mute_mask;
    v.chord_mute_mask = tr.articulation.chord_mute_mask;
    v.has_casm = tr.articulation.has_casm_meta;
    return v;
}

inline bool areNtrNttCompatible(const CasmTrackView& a, const CasmTrackView& b) noexcept {
    if (!a.has_casm || !b.has_casm) return true;
    // SFF2 Guitar (NTR=2) is never compatible with non-Guitar (NTR=0/1).
    if ((a.ntr == 2) != (b.ntr == 2)) return false;
    // Bypass (NTR=1, NTT=0) is never compatible with chord-transposed tracks.
    const bool a_bypass = (a.ntr == 1 && (a.ntt & 0x7Fu) == 0);
    const bool b_bypass = (b.ntr == 1 && (b.ntt & 0x7Fu) == 0);
    if (a_bypass != b_bypass) return false;
    // Bass-inversion tracks are incompatible with non-bass tracks.
    if (a.ntt_bass != b.ntt_bass) return false;
    // P7.1-M5: different NTT tables transpose the same chord differently; one Korg track holds one table.
    if ((a.ntt & 0x7Fu) != (b.ntt & 0x7Fu)) return false;
    return true;
}

inline uint32_t countOverlappingTicks(const std::vector<NoteSpan>& a,
                                      const std::vector<NoteSpan>& b) noexcept {
    if (a.empty() || b.empty()) return 0;
    uint32_t overlap = 0;
    for (const auto& na : a) {
        for (const auto& nb : b) {
            if (na.on_tick < nb.off_tick && nb.on_tick < na.off_tick) {
                ++overlap;
                break;
            }
        }
    }
    return overlap;
}

inline constexpr uint8_t kUnassignedKorgCh = 0xFFu;

inline uint8_t desiredDestinationForTrack(const uasf::TrackDefinition& tr,
                                          const std::map<uint8_t, uint8_t>& flat_fallback) noexcept {
    // Respect explicit user mute via flat_fallback[src] == 0xFF.
    if (const auto it = flat_fallback.find(tr.midi_channel);
        it != flat_fallback.end() && it->second == kUnassignedKorgCh) {
        return kUnassignedKorgCh;
    }
    // Phase 7 (P7-M4): Per-section CASM dest_channel takes precedence over flat route!
    if (tr.articulation.has_casm_meta && tr.articulation.dest_channel <= 15u) {
        return tr.articulation.dest_channel;
    }
    if (const auto it = flat_fallback.find(tr.midi_channel); it != flat_fallback.end()) {
        return it->second;
    }
    return tr.midi_channel;
}

inline bool isAccSlot(uint8_t kch) noexcept {
    return kch >= kAcc1Ch && kch <= 15u;
}

inline int channelPriorityScore(const uasf::TrackDefinition& tr,
                                uint8_t desired_dest,
                                uint32_t note_count,
                                bool is_dedicated_fx) noexcept {
    // Higher score = higher priority to keep its preferred slot.
    int score = 0;
    if (is_dedicated_fx) return -1000;
    // Direct canonical Korg slot (8..15) beats reallocated dest < 8.
    if (desired_dest >= 8u && desired_dest <= 15u) score += 500;
    // Canonical Bass/Drum/Perc get highest priority.
    if (desired_dest == kDrumCh || desired_dest == kPercCh || desired_dest == kBassCh) score += 400;
    // Unconditional full-chord foundation tracks beat conditional chord-muted overlays (e.g. OrchStr > CondPad).
    const bool unconditional = !tr.articulation.has_casm_meta ||
                               tr.articulation.chord_mute_mask == 0ULL ||
                               tr.articulation.chord_mute_mask == 0x3FFFFFFFFULL;
    if (unconditional) score += 80;
    // Primary canonical channel (src == dest) beats auxiliary channel on tie.
    if (tr.midi_channel == desired_dest) score += 40;
    // Melodic / Bypass tracks in Intro/Ending get strong priority over filler pads.
    if (tr.articulation.has_casm_meta && tr.articulation.ntr == 1 && (tr.articulation.ntt & 0x7Fu) == 0) {
        score += 150;
    }
    // More notes -> slightly higher priority on tie-break (capped for determinism).
    score += static_cast<int>(std::min<uint32_t>(note_count, 200u));
    return score;
}

// Phase 7.1: a track named "...FX" is a MegaVoice trigger track only if (nearly) all its notes are key-switch /
// FX-range triggers (>= C6). Pitched accompaniment that merely carries an FX label keeps its Acc slot.
inline bool mostlyFxRange(const std::vector<NoteSpan>& spans) noexcept {
    if (spans.empty()) return true;
    size_t fx = 0;
    for (const auto& n : spans) if (n.pitch >= 84) ++fx;
    return fx * 10 >= spans.size() * 9;
}

} // namespace allocator_detail

// Evaluates whether two tracks targeting the same Korg channel can be merged
// safely or must be separated (PHASE7_CASM_TRACK_ALLOCATION_REPORT.md §4.1).
inline MergeCompatibilityReport evaluateMergeCompatibility(
    uint8_t src_ch_a,
    TimbreFamily family_a,
    const CasmTrackView& casm_a,
    const std::vector<NoteSpan>& notes_a,
    uint8_t src_ch_b,
    TimbreFamily family_b,
    const CasmTrackView& casm_b,
    const std::vector<NoteSpan>& notes_b,
    uint8_t target_korg_ch,
    bool same_section = true,
    bool is_fx_a = false,
    bool is_fx_b = false) {
    MergeCompatibilityReport rep{};
    rep.src_ch_a = src_ch_a;
    rep.src_ch_b = src_ch_b;
    rep.target_korg_ch = target_korg_ch;
    rep.overlapping_sections = same_section ? 1u : 0u;
    rep.ntr_ntt_compatible = allocator_detail::areNtrNttCompatible(casm_a, casm_b);

    const bool isDrumSlot = (target_korg_ch == kDrumCh || target_korg_ch == kPercCh);
    const bool percA = isPercussiveTimbreFamily(family_a);
    const bool percB = isPercussiveTimbreFamily(family_b);
    const bool domainMismatch =
        (percA != percB) ||
        (isDrumSlot && (family_a == TimbreFamily::Unknown || family_b == TimbreFamily::Unknown));

    const FamilyCompatibility fcompat =
        domainMismatch
            ? FamilyCompatibility::ForbiddenCrossFamily
            : ((family_a == TimbreFamily::Unknown || family_b == TimbreFamily::Unknown)
                   ? FamilyCompatibility::ForbiddenCrossFamily
                   : evaluateFamilyCompatibility(family_a, family_b));
    rep.voice_family_compatible = (!domainMismatch && is_fx_a == is_fx_b && fcompat == FamilyCompatibility::SameFamily);

    // 1. Section-disjoint tracks are always safe to multiplex across sections.
    if (!same_section) {
        rep.relation = ChannelPairRelation::SectionDisjoint;
        rep.verdict = MergeVerdict::SafeDisjointMultiplex;
        rep.compromise_required = false;
        rep.reason = "section-disjoint tracks safely multiplexed on Korg ch " + std::to_string(target_korg_ch + 1);
        return rep;
    }

    // 3. Dedicated FX trigger vs non-FX melodic track -> STRICTLY FORBIDDEN (P1-2).
    if (is_fx_a != is_fx_b) {
        rep.verdict = MergeVerdict::ForbiddenIncompatible;
        rep.compromise_required = true;
        rep.reason = "dedicated MegaVoice FX trigger track cannot merge onto playable melodic track";
        return rep;
    }

    // 2. Same section: check Yamaha CASM chord_mute_mask & note_mute_mask exclusivity.
    if (casm_a.has_casm && casm_b.has_casm) {
        if ((casm_a.chord_mute_mask & casm_b.chord_mute_mask) == 0ULL) {
            rep.relation = ChannelPairRelation::ChordMuteDisjoint;
            rep.verdict = MergeVerdict::SafeDisjointMultiplex;
            rep.compromise_required = false;
            rep.reason = "chord-mute masks are mutually disjoint";
            return rep;
        }
        if ((casm_a.note_mute_mask & casm_b.note_mute_mask) == 0u) {
            rep.relation = ChannelPairRelation::NoteMuteDisjoint;
            rep.verdict = MergeVerdict::SafeDisjointMultiplex;
            rep.compromise_required = false;
            rep.reason = "note-mute masks are mutually disjoint";
            return rep;
        }
    }

    rep.relation = ChannelPairRelation::SameTimeOverlap;
    rep.overlapping_ticks = allocator_detail::countOverlappingTicks(notes_a, notes_b);

    // 4. Percussive vs melodic/unknown domain mismatch -> STRICTLY FORBIDDEN (P0-2).
    if (domainMismatch) {
        rep.verdict = MergeVerdict::ForbiddenIncompatible;
        rep.compromise_required = true;
        rep.reason = std::string("incompatible percussive/melodic domain: ") +
                     timbreFamilyName(family_a) + " vs " + timbreFamilyName(family_b);
        return rep;
    }

    // 5. Unknown/unidentified family cannot merge simultaneously (including Unknown + Unknown, P0-2).
    if (family_a == TimbreFamily::Unknown || family_b == TimbreFamily::Unknown) {
        rep.verdict = MergeVerdict::ForbiddenIncompatible;
        rep.compromise_required = true;
        rep.reason = "unidentified/unknown timbre family cannot be safely merged simultaneously";
        return rep;
    }

    // 6. Incompatible NTR/NTT or cross-family voices -> FORBIDDEN.
    if (!rep.ntr_ntt_compatible) {
        rep.verdict = MergeVerdict::ForbiddenIncompatible;
        rep.compromise_required = true;
        rep.reason = "incompatible CASM NTR/NTT modes (e.g. Guitar/Bypass vs Chord)";
        return rep;
    }
    if (fcompat == FamilyCompatibility::ForbiddenCrossFamily) {
        rep.verdict = MergeVerdict::ForbiddenIncompatible;
        rep.compromise_required = true;
        rep.reason = std::string("incompatible cross-family voices: ") +
                     timbreFamilyName(family_a) + " vs " + timbreFamilyName(family_b);
        return rep;
    }

    // 7. Same family (and compatible NTR/NTT): compatible merge.
    if (fcompat == FamilyCompatibility::SameFamily) {
        rep.verdict = MergeVerdict::CompatibleSameFamily;
        rep.compromise_required = false;
        rep.reason = std::string("same-family compatible merge (") + timbreFamilyName(family_a) + ")";
        return rep;
    }

    // 8. Permitted substitute (close family) -> risky, reject silent merge.
    rep.verdict = MergeVerdict::RiskyCloseFamily;
    rep.compromise_required = true;
    rep.reason = std::string("close-family merge requires review: ") +
                 timbreFamilyName(family_a) + " + " + timbreFamilyName(family_b);
    return rep;
}

// Plans section-aware 8-track Korg Pa5X allocation across the entire style.
// Guarantees:
//   * Per-section CASM dest_channel precedence over flat route.
//   * Section-disjoint sparsity multiplexing (Acc1..Acc5 reused freely across sections).
//   * Active dest < 8 channels (e.g. SubLead on ch 3) reallocated to a free Acc slot
//     rather than silently dropped under kDropChannel.
//   * Dedicated MegaVoice FX trigger tracks (e.g. StGt FX) suppressed cleanly in Mode A/B
//     (and never merged onto Acc1).
//   * Simultaneous incompatible voices NEVER merged: separated onto free Acc slots or
//     explicitly reported in `plan.compromises` with `STYLE_QUAL_TRACK_ALLOCATION_COMPROMISE`.
inline StyleAllocationPlan planStyleTrackAllocation(
    const uasf::StyleDefinition& style,
    const std::vector<TrackTimbreProfile>& profiles = {},
    const TrackAllocationOptions& opt = {}) {
    StyleAllocationPlan plan{};

    // Build profile lookup by src_ch.
    std::map<uint8_t, const TrackTimbreProfile*> profile_by_src;
    for (const auto& p : profiles) {
        profile_by_src[p.src_ch] = &p;
    }

    // Also compute global usage counts per Korg Acc slot (11..15) so when reallocating
    // dest < 8 or colliding tracks we prefer the least-occupied Acc slot (e.g. Acc5/Acc4)
    // consistently across sections!
    std::array<uint32_t, 16> global_slot_use{};
    for (const auto& sec : style.sections) {
        for (const auto& tr : sec.tracks) {
            if (allocator_detail::countTrackNoteOns(tr) == 0) continue;
            const uint8_t d = allocator_detail::desiredDestinationForTrack(tr, opt.flat_route_fallback);
            const uint8_t k = korgChannelFor(d);
            if (k < 16u) global_slot_use[k]++;
        }
    }

    // Track preferred persistent reallocated slot per src_ch so e.g. SubLead (ch 3)
    // stays on the SAME Acc slot across all sections where it plays!
    std::map<uint8_t, uint8_t> sticky_realloc_slot;
    // Track which src_ch previously used each Korg slot in earlier sections (for SectionMultiplexedDisjoint).
    std::map<uint8_t, std::set<uint8_t>> historical_slot_owners;

    for (size_t sec_idx = 0; sec_idx < style.sections.size(); ++sec_idx) {
        const auto& sec = style.sections[sec_idx];
        const uint32_t ppqn = sec.resolution ? sec.resolution : (style.resolution ? style.resolution : 480u);
        const uint32_t bar_ticks = std::max<uint32_t>(
            1u, (ppqn * 4u * (sec.beats_per_bar ? sec.beats_per_bar : 4u)) /
                (sec.beat_note ? sec.beat_note : 4u));
        const uint32_t sec_end = std::max<uint32_t>(1u, static_cast<uint32_t>(std::max<uint16_t>(1, sec.bars)) * bar_ticks);

        struct ActiveCand {
            size_t track_idx = 0;
            uint8_t src_ch = 0;
            uint8_t desired_dest = 0;
            uint8_t preferred_korg = allocator_detail::kUnassignedKorgCh;
            uint32_t note_count = 0;
            int priority = 0;
            bool is_dedicated_fx = false;
            TimbreFamily family = TimbreFamily::Unknown;
            std::string voice_summary;
            CasmTrackView casm{};
            std::vector<NoteSpan> spans;
        };

        std::vector<ActiveCand> active;
        for (size_t ti = 0; ti < sec.tracks.size(); ++ti) {
            const auto& tr = sec.tracks[ti];
            const uint32_t nct = allocator_detail::countTrackNoteOns(tr);
            if (nct == 0) continue;

            ActiveCand c{};
            c.track_idx = ti;
            c.src_ch = tr.midi_channel;
            c.desired_dest = allocator_detail::desiredDestinationForTrack(tr, opt.flat_route_fallback);
            c.preferred_korg = (c.desired_dest == allocator_detail::kUnassignedKorgCh)
                                   ? allocator_detail::kUnassignedKorgCh
                                   : korgChannelFor(c.desired_dest);
            c.note_count = nct;
            c.casm = allocator_detail::casmViewFromTrack(tr);
            c.spans = extractNoteSpansFromEvents(tr.events, sec_end);

            // Determine timbre family & FX-trigger classification.
            const auto [msb, lsb, pc] = extractSectionYamahaVoice(tr.events);
            int eff_msb = msb, eff_lsb = lsb, eff_pc = pc;
            const TrackTimbreProfile* prof = nullptr;
            if (auto pit = profile_by_src.find(tr.midi_channel); pit != profile_by_src.end()) {
                prof = pit->second;
                if (eff_msb < 0) eff_msb = prof->yamaha_msb;
                if (eff_lsb < 0) eff_lsb = prof->yamaha_lsb;
                if (eff_pc < 0)  eff_pc  = prof->yamaha_pc;
            }
            // Fallback to XG SysEx part if no CC0/CC32/PC in track events.
            if (eff_pc < 0) {
                if (const auto xgit = style.xg_sysex.parts.find(tr.midi_channel);
                    xgit != style.xg_sysex.parts.end()) {
                    const auto& xp = xgit->second;
                    if (eff_msb < 0 && xp.bank_msb.has_value()) eff_msb = static_cast<int>(*xp.bank_msb);
                    if (eff_lsb < 0 && xp.bank_lsb.has_value()) eff_lsb = static_cast<int>(*xp.bank_lsb);
                    if (xp.program.has_value()) eff_pc = static_cast<int>(*xp.program);
                }
            }

            TrackTimbreProfile localProf{};
            if (prof != nullptr && prof->inferred.family != TimbreFamily::Unknown) {
                localProf = *prof;
                c.family = prof->inferred.family;
                c.voice_summary = prof->inferred.sub_family.empty()
                                      ? timbreFamilyName(prof->inferred.family)
                                      : prof->inferred.sub_family;
                c.is_dedicated_fx = prof->evidence.is_fx_only_track;
            } else {
                localProf = profileTrackTimbre(eff_msb, eff_lsb, eff_pc, tr.name, tr.role,
                                               c.spans, {}, tr.midi_channel, c.preferred_korg);
                c.family = localProf.inferred.family;
                c.voice_summary = localProf.inferred.sub_family;
                if (localProf.evidence.is_fx_only_track) c.is_dedicated_fx = true;
            }

            // Also run multi-signal MegaVoice assessment to catch pure FX trigger tracks
            // (e.g., StGt FX where 100% of notes are in C6..B7 strum/fret FX range).
            if (c.preferred_korg != kDrumCh && c.preferred_korg != kPercCh &&
                tr.role != uasf::TrackRole::Drum && tr.role != uasf::TrackRole::Percussion) {
                const auto mv = assessTrackMegaVoice(c.spans, localProf, tr.name, tr.role, c.casm);
                if (mv.kind == ArticulationTrackKind::DedicatedFxTrigger) {
                    c.is_dedicated_fx = true;
                }
            }

            c.priority = allocator_detail::channelPriorityScore(tr, c.desired_dest, nct, c.is_dedicated_fx);
            active.push_back(std::move(c));
        }

        // Sort deterministically by priority desc, then desired_dest asc, then src_ch asc.
        std::stable_sort(active.begin(), active.end(), [](const ActiveCand& a, const ActiveCand& b) {
            if (a.priority != b.priority) return a.priority > b.priority;
            if (a.desired_dest != b.desired_dest) return a.desired_dest < b.desired_dest;
            return a.src_ch < b.src_ch;
        });

        // Slot occupants in THIS section: korg_ch -> list of indices into `active`
        std::map<uint8_t, std::vector<size_t>> section_slot_occupants;
        std::vector<size_t> deferred_for_realloc;

        auto recordAssignment = [&](const ActiveCand& c, uint8_t kch, AllocationOutcome outcome,
                                    bool compromise, std::string reason) {
            SectionTrackAssignment a{};
            a.section = sec.type;
            a.src_ch = c.src_ch;
            a.casm_dest_ch = c.desired_dest;
            a.korg_ch = kch;
            a.outcome = outcome;
            a.compromise_flagged = compromise;
            a.note_count = c.note_count;
            a.track_name = sec.tracks[c.track_idx].name;
            a.voice_summary = c.voice_summary;
            a.reason = std::move(reason);

            ++plan.total_active_section_tracks;
            switch (outcome) {
                case AllocationOutcome::DirectCanonicalSlot:        ++plan.direct_assigned; break;
                case AllocationOutcome::SectionMultiplexedDisjoint: ++plan.section_multiplexed; break;
                case AllocationOutcome::ReallocatedToFreeAccSlot:   ++plan.reallocated_free_slot; break;
                case AllocationOutcome::SuppressedFxTrigger:        ++plan.suppressed_fx_tracks; break;
                case AllocationOutcome::MergedCompatible:           ++plan.merged_compatible; break;
                case AllocationOutcome::DeferredCapacityExceeded:   ++plan.deferred_capacity; break;
            }
            if (kch < 16u) {
                historical_slot_owners[kch].insert(c.src_ch);
            }
            plan.by_section_idx_and_src[{sec_idx, c.src_ch}] = a;
            plan.assignments.push_back(std::move(a));
        };

        // Evaluate merge compatibility against EVERY existing occupant on `target_kch`
        // and return the worst verdict (ForbiddenIncompatible > RiskyCloseFamily >
        // CompatibleSameFamily > SafeDisjointMultiplex), eliminating the occ.front() blind spot (P0-2).
        auto verdictSeverity = [](MergeVerdict v) noexcept -> int {
            switch (v) {
                case MergeVerdict::SafeDisjointMultiplex: return 0;
                case MergeVerdict::CompatibleSameFamily:  return 1;
                case MergeVerdict::RiskyCloseFamily:      return 2;
                case MergeVerdict::ForbiddenIncompatible: return 3;
            }
            return 3;
        };
        auto evaluateAgainstAllOccupants = [&](const std::vector<size_t>& occ,
                                               const ActiveCand& cand,
                                               uint8_t target_kch) -> MergeCompatibilityReport {
            MergeCompatibilityReport worst{};
            int worstSev = -1;
            for (size_t occ_idx : occ) {
                const auto& existing = active[occ_idx];
                const auto mrep = evaluateMergeCompatibility(
                    existing.src_ch, existing.family, existing.casm, existing.spans,
                    cand.src_ch, cand.family, cand.casm, cand.spans,
                    target_kch, true, existing.is_dedicated_fx, cand.is_dedicated_fx);
                const int sev = verdictSeverity(mrep.verdict);
                if (sev > worstSev) {
                    worstSev = sev;
                    worst = mrep;
                }
            }
            return worst;
        };

        // Pass 1: Place dedicated FX suppression (Mode A/B), explicit canonical slots (8..15),
        // and queue dest < 8 or colliding tracks for Pass 2 free-slot reallocation!
        for (size_t i = 0; i < active.size(); ++i) {
            const auto& c = active[i];

            // Dedicated MegaVoice FX trigger track in Mode A/B: suppress cleanly, never consume Acc slot!
            if (c.is_dedicated_fx && opt.suppress_dedicated_fx && !opt.reference_mode &&
                (!opt.fx_suppression_requires_fx_range || allocator_detail::mostlyFxRange(c.spans))) {
                recordAssignment(c, allocator_detail::kUnassignedKorgCh, AllocationOutcome::SuppressedFxTrigger, false,
                                 "dedicated MegaVoice FX trigger track suppressed cleanly (not merged onto Acc)");
                continue;
            }

            // Explicit user mute (0xFF, distinct from Yamaha dest < 8!).
            if (c.desired_dest == allocator_detail::kUnassignedKorgCh) {
                recordAssignment(c, allocator_detail::kUnassignedKorgCh, AllocationOutcome::DeferredCapacityExceeded, true,
                                 "explicitly routed to unassigned/muted channel");
                TrackAllocationCompromise comp{};
                comp.section = sec.type;
                comp.src_ch = c.src_ch;
                comp.casm_dest_ch = c.desired_dest;
                comp.korg_ch = allocator_detail::kUnassignedKorgCh;
                comp.dropped_notes = c.note_count;
                comp.track_name = sec.tracks[c.track_idx].name;
                comp.reason = "explicit unassigned/muted route";
                comp.blocking_reason = "explicit_unassigned_route";
                comp.manual_style_edit_note = "Source ch " + std::to_string(c.src_ch + 1) +
                                              " is routed to a muted destination in the source style; it was not exported.";
                plan.compromises.push_back(std::move(comp));
                continue;
            }

            // Active Yamaha dest < 8 (channels 0..7, e.g. SubLead ch 3): queue for Pass 2 free Acc slot!
            if (c.desired_dest < 8u || c.preferred_korg == allocator_detail::kUnassignedKorgCh) {
                deferred_for_realloc.push_back(i);
                continue;
            }

            // Canonical slot 8..15: check if free in THIS section.
            auto& occ = section_slot_occupants[c.preferred_korg];
            if (occ.empty()) {
                occ.push_back(i);
                const bool prev_other =
                    historical_slot_owners.count(c.preferred_korg) &&
                    (historical_slot_owners[c.preferred_korg].size() > 1u ||
                     (historical_slot_owners[c.preferred_korg].size() == 1u &&
                      *historical_slot_owners[c.preferred_korg].begin() != c.src_ch));
                recordAssignment(
                    c, c.preferred_korg,
                    prev_other ? AllocationOutcome::SectionMultiplexedDisjoint
                               : AllocationOutcome::DirectCanonicalSlot,
                    false,
                    prev_other ? "section-disjoint multiplex on canonical Korg slot"
                               : "direct canonical Korg slot");
            } else {
                // Collision in the same section! Evaluate merge compatibility against EVERY occupant.
                const auto mrep = evaluateAgainstAllOccupants(occ, c, c.preferred_korg);
                const bool isPercOrDrumSlot = (c.preferred_korg == kDrumCh || c.preferred_korg == kPercCh);

                // Only share in Pass 1 when strictly disjoint against ALL occupants
                // (ChordMuteDisjoint / NoteMuteDisjoint -> CV splitter) OR compatible same-family on Drum/Perc.
                // NEVER allow simultaneous RiskyCloseFamily (e.g. OrchStr + CondPad) or ForbiddenIncompatible!
                if (mrep.verdict == MergeVerdict::SafeDisjointMultiplex ||
                    (isPercOrDrumSlot && mrep.verdict == MergeVerdict::CompatibleSameFamily)) {
                    occ.push_back(i);
                    plan.merge_reports.push_back(mrep);
                    recordAssignment(c, c.preferred_korg, AllocationOutcome::MergedCompatible, false, mrep.reason);
                } else {
                    // Prefer separating onto a free Acc slot in Pass 2 before merging or deferring!
                    if (mrep.verdict == MergeVerdict::ForbiddenIncompatible ||
                        mrep.verdict == MergeVerdict::RiskyCloseFamily) {
                        ++plan.incompatible_merges_prevented;
                    }
                    deferred_for_realloc.push_back(i);
                }
            }
        }

        // Helper: find best free Acc1..Acc5 slot (11..15) in THIS section.
        auto findFreeAccSlot = [&](uint8_t src_ch) -> uint8_t {
            // 1. Reuse sticky slot for this src_ch if free in this section (consistent track identity!).
            if (auto sit = sticky_realloc_slot.find(src_ch); sit != sticky_realloc_slot.end()) {
                if (section_slot_occupants[sit->second].empty()) {
                    return sit->second;
                }
            }
            // 2. Pick free Acc slot with minimum global usage (preferring Acc5..Acc1 on tie so Acc1..3 stay clean).
            uint8_t best_slot = allocator_detail::kUnassignedKorgCh;
            uint32_t best_use = UINT32_MAX;
            static constexpr std::array<uint8_t, 5> kAccOrder = {15, 14, 13, 12, 11};
            for (uint8_t slot : kAccOrder) {
                if (!section_slot_occupants[slot].empty()) continue;
                const uint32_t u = global_slot_use[slot];
                if (u < best_use) {
                    best_use = u;
                    best_slot = slot;
                }
            }
            if (best_slot != allocator_detail::kUnassignedKorgCh) {
                sticky_realloc_slot[src_ch] = best_slot;
            }
            return best_slot;
        };

        // Pass 2: Allocate deferred tracks (dest < 8 and same-section collisions).
        for (size_t idx : deferred_for_realloc) {
            const auto& c = active[idx];
            const bool isPercOrDrum = (c.preferred_korg == kDrumCh || c.preferred_korg == kPercCh ||
                                       isPercussiveTimbreFamily(c.family));

            // First try to assign a completely free Acc1..Acc5 slot in this section
            // (NEVER spill a Drum/Percussion kit onto a chord-transposed melodic Acc slot!).
            const uint8_t free_slot = isPercOrDrum ? allocator_detail::kUnassignedKorgCh : findFreeAccSlot(c.src_ch);
            if (free_slot != allocator_detail::kUnassignedKorgCh) {
                section_slot_occupants[free_slot].push_back(idx);
                const std::string why = (c.desired_dest < 8u)
                                            ? ("reallocated active Yamaha ch " + std::to_string(c.src_ch + 1) +
                                               " (dest=" + std::to_string(c.desired_dest + 1) +
                                               ") to free Korg ch " + std::to_string(free_slot + 1))
                                            : ("separated colliding ch " + std::to_string(c.src_ch + 1) +
                                               " from Korg ch " + std::to_string(c.preferred_korg + 1) +
                                               " to free Korg ch " + std::to_string(free_slot + 1));
                recordAssignment(c, free_slot, AllocationOutcome::ReallocatedToFreeAccSlot, false, why);
                continue;
            }

            // No free Acc slot in this section: search for a SAFE / COMPATIBLE merge slot ONLY
            // evaluated against EVERY existing occupant (NEVER ForbiddenIncompatible or RiskyCloseFamily!).
            uint8_t best_compat_slot = allocator_detail::kUnassignedKorgCh;
            MergeCompatibilityReport best_mrep{};
            if (!isPercOrDrum && !c.is_dedicated_fx) {
                const std::array<uint8_t, 5> kAccSlots = {11, 12, 13, 14, 15};
                for (uint8_t slot : kAccSlots) {
                    const auto& occ = section_slot_occupants[slot];
                    if (occ.empty()) continue;
                    const auto mrep = evaluateAgainstAllOccupants(occ, c, slot);
                    if (mrep.verdict == MergeVerdict::SafeDisjointMultiplex ||
                        mrep.verdict == MergeVerdict::CompatibleSameFamily) {
                        best_compat_slot = slot;
                        best_mrep = mrep;
                        break;
                    }
                }
            }

            // Also allow compatible drum/perc/bass merge if preferred_korg is 8/9/10 and compatible with ALL occupants.
            if (best_compat_slot == allocator_detail::kUnassignedKorgCh &&
                !c.is_dedicated_fx && c.preferred_korg >= 8u && c.preferred_korg <= 10u) {
                const auto& occ = section_slot_occupants[c.preferred_korg];
                if (!occ.empty()) {
                    const auto mrep = evaluateAgainstAllOccupants(occ, c, c.preferred_korg);
                    if (mrep.verdict == MergeVerdict::SafeDisjointMultiplex ||
                        mrep.verdict == MergeVerdict::CompatibleSameFamily) {
                        best_compat_slot = c.preferred_korg;
                        best_mrep = mrep;
                    }
                }
            }

            if (best_compat_slot != allocator_detail::kUnassignedKorgCh) {
                section_slot_occupants[best_compat_slot].push_back(idx);
                plan.merge_reports.push_back(best_mrep);
                recordAssignment(c, best_compat_slot, AllocationOutcome::MergedCompatible, false, best_mrep.reason);
                continue;
            }

            // True Pa5X 8-track capacity exceeded with NO compatible merge partner!
            // Record explicit machine-readable TrackAllocationCompromise (NEVER silent drop,
            // NEVER destructive incompatible merge!).
            const std::string comp_reason =
                "Korg Pa5X 5-Acc capacity exceeded in section; no compatible merge partner for ch " +
                std::to_string(c.src_ch + 1) + " (" +
                (c.voice_summary.empty() ? std::string(timbreFamilyName(c.family)) : c.voice_summary) + ")";
            recordAssignment(c, allocator_detail::kUnassignedKorgCh, AllocationOutcome::DeferredCapacityExceeded, true, comp_reason);

            TrackAllocationCompromise comp{};
            comp.section = sec.type;
            comp.src_ch = c.src_ch;
            comp.casm_dest_ch = c.desired_dest;
            comp.korg_ch = allocator_detail::kUnassignedKorgCh;
            comp.dropped_notes = c.note_count;
            comp.track_name = sec.tracks[c.track_idx].name;
            comp.code = "STYLE_QUAL_TRACK_ALLOCATION_COMPROMISE";
            comp.reason = comp_reason;

            // P7.1-M5: record the strongest rejected candidate (lowest verdict severity; ties prefer a family-compatible
            // occupant, the genuine near-miss) so the report can say WHY, and what to do by hand.
            {
                int bestKey = 1 << 30;
                MergeCompatibilityReport bestRep{};
                const ActiveCand* bestOcc = nullptr;
                uint8_t bestSlot = allocator_detail::kUnassignedKorgCh;
                for (uint8_t slot : std::array<uint8_t, 5>{11, 12, 13, 14, 15}) {
                    const auto& occ = section_slot_occupants[slot];
                    if (occ.empty() || c.is_dedicated_fx) continue;
                    const auto mrep = evaluateAgainstAllOccupants(occ, c, slot);
                    const ActiveCand* o = nullptr;
                    for (size_t oi : occ) if (active[oi].src_ch == mrep.src_ch_a) { o = &active[oi]; break; }
                    if (!o) o = &active[occ.front()];
                    const bool famOk = evaluateFamilyCompatibility(c.family, o->family) != FamilyCompatibility::ForbiddenCrossFamily &&
                                       c.family != TimbreFamily::Unknown && o->family != TimbreFamily::Unknown;
                    const int key = verdictSeverity(mrep.verdict) * 4 + (famOk ? 0 : 2) + (mrep.ntr_ntt_compatible ? 1 : 0);
                    if (key < bestKey) { bestKey = key; bestRep = mrep; bestOcc = o; bestSlot = slot; }
                }
                std::string why = "no_compatible_partner";
                if (c.is_dedicated_fx) {
                    why = "fx_trigger_vs_playable";
                } else if (bestOcc) {
                    const auto& oc = bestOcc->casm;
                    const auto& cc = c.casm;
                    if (c.family == TimbreFamily::Unknown || bestOcc->family == TimbreFamily::Unknown) why = "unknown_family";
                    else if (!bestRep.ntr_ntt_compatible) why = "ntt_incompatible";
                    else if (bestRep.verdict == MergeVerdict::RiskyCloseFamily) why = "close_family_review_required";
                    else why = "cross_family_incompatible";
                    auto tup = [](const CasmTrackView& v) {
                        return "(ntr=" + std::to_string(v.ntr) + ",ntt=" + std::to_string(v.ntt & 0x7Fu) + ",bass=" +
                               std::to_string(v.ntt_bass ? 1 : 0) + ",note_low=" + std::to_string(v.note_low) +
                               ",note_high=" + std::to_string(v.note_high) + ",rtr=" + std::to_string(v.rtr) + ")";
                    };
                    comp.blocking_src_ch = bestOcc->src_ch;
                    comp.blocking_korg_ch = bestSlot;
                    comp.blocking_detail = "dropped ch " + std::to_string(c.src_ch + 1) + " " + tup(cc) + " vs occupant ch " +
                                           std::to_string(bestOcc->src_ch + 1) + " " + tup(oc) + ": " + bestRep.reason;
                }
                comp.blocking_reason = "korg_5_acc_capacity_exhausted_plus_" + why;
                comp.manual_style_edit_note =
                    "Source ch " + std::to_string(c.src_ch + 1) + " (" + comp.track_name + ", " + std::to_string(c.note_count) +
                    " notes) was not exported in this element. To keep it, add it by hand to an Acc track in Pa5X Style Edit "
                    "and set NTR/NTT to the behaviour you prefer; nothing was merged automatically.";
            }
            plan.compromises.push_back(std::move(comp));
        }
    }

    plan.silent_drops = 0; // Every active track has an explicit SectionTrackAssignment.
    return plan;
}

} // namespace ai_arranger::exporters::korg::quality

#endif // AI_ARRANGER_EXPORTERS_KORG_CASM_TRACK_ALLOCATOR_H
