// AIMT-M4 clean-room groove extraction: instrument-specific octave-ghost filter + 1/2/4/8-bar loopable window selection.
// Everything is delegated to ingest() last, so every Phase 7.1 invariant (fixed CMajor7 reference, zero chord events,
// no notes 0..11 on chord-driven tracks, whole-bar clamps, korg::validate() empty) is enforced unconditionally.
#pragma once
#include <string>
#include <vector>

#include "ingest/style_ingester.h"
#include "ingest/transcription_parser.h"

namespace ai_arranger::aimt::ingest {

struct GhostFilterOptions {
    bool enabled = false;               // OFF by default; piano/keys must never be filtered (genuine octave doublings)
    double window_ms = 25.0;            // onset window, (0, 100]
    double vel_ratio = 0.7;             // upper note is a ghost when vel_upper <= vel_lower * vel_ratio, (0, 1]
};

// Removes notes at +12 semitones that start within the window of a stronger note 12 semitones below.
// Decisions use the input snapshot; returns the removed count. Invalid options remove nothing (returns 0).
std::size_t filterOctaveGhosts(std::vector<AimtNote>& notes, uint32_t ppqn, double tempo_bpm, const GhostFilterOptions& opt);

struct GrooveOptions {
    uint32_t target_bars = 4;                    // 1, 2, 4 or 8
    double min_reliability = 0.5;                // [0,1]
    bool apply_guitar_ghost_filter = false;      // applies only to tracks whose role is listed in guitar_roles
    std::vector<std::string> guitar_roles;       // e.g. {"ACC2"}; every other role is treated as keys/piano/other (filter OFF)
    double ghost_window_ms = 25.0;
    double ghost_vel_ratio = 0.7;
};

struct SectionWindow { std::string section_id; uint32_t source_bars = 0, start_bar = 0, bars = 0; double score = 0; };

struct GrooveExtractResult {
    bool ok = false;
    std::string error;
    AimtTranscription extracted;                 // sliced + gated transcription handed to ingest()
    IngestResult ingest;                         // the candidate korg::Style (validate_errors must be empty)
    std::vector<ExcludedTrack> excluded_tracks;  // fail-closed: every gated-out track with its reason
    std::vector<SectionWindow> windows;
    std::size_t ghosts_removed = 0;
    // Loopability at the wrap point (last onset -> first onset of each included track), averaged per (section, track).
    uint32_t dropped_boundary_notes = 0;         // notes starting at tick >= loop length - 1 (no room for dur>=1 before the loop end); counted before stats
    uint32_t wrap_clamped_notes = 0;             // note-offs shortened to fit inside the loop
    double wrap_pitch_jump_mean = 0;             // semitones; chord-driven tracks only
    double wrap_velocity_delta_mean = 0;
};

GrooveExtractResult extractGroove(const AimtTranscription& tr, const GrooveOptions& opt);

}  // namespace ai_arranger::aimt::ingest
