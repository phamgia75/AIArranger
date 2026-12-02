// AIMT-M2 deterministic, no-I/O ingest: AimtTranscription -> uasf::StyleDefinition + korg::Style.
// Phase 7.1 semantics: fixed CMajor7 reference, ZERO chord events, whole-bar clamps, Synthesized provenance.
#pragma once
#include <string>
#include <vector>

#include "engine/uasf/types.h"
#include "exporters/korg/korg_style_smf.h"
#include "ingest/transcription_parser.h"

namespace ai_arranger::aimt::ingest {

inline constexpr uint8_t kMelodicMinPitch = 12;   // above kChordEventNoteMax (11)

struct ExcludedTrack { std::string role, section_id, reason; };

struct IngestResult {
    bool ok = false;
    std::string error;
    uasf::StyleDefinition style;
    exporters::korg::Style korg_style;
    std::vector<std::string> validate_errors;     // korg::validate(korg_style); must be empty to export
    std::vector<ExcludedTrack> excluded_tracks;   // gated out; never silently dropped
    uint32_t included_tracks = 0;
    uint32_t emitted_notes = 0;
    uint32_t dropped_notes = 0;                   // notes starting on the last tick of a bar (no room for a 1-tick note)
    uint32_t overlap_trimmed = 0;                 // earlier same-(channel,pitch) note shortened to the next note-on
    uint32_t overlap_dropped = 0;                 // same-tick same-(channel,pitch) duplicate coalesced (later note wins)
    bool hardware_verified = false;               // honesty fields: AIMT never sets these
    std::string l3_status = "NOT_TESTED";
};

IngestResult ingest(const AimtTranscription& tr, double min_reliability);

}  // namespace ai_arranger::aimt::ingest
