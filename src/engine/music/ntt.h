#ifndef AI_ARRANGER_MUSIC_NTT_H
#define AI_ARRANGER_MUSIC_NTT_H

#include "engine/arranger/chord_input.h"  // Chord, ChordType
#include "engine/uasf/types.h"            // uasf::TrackRole
#include <cstddef>
#include <cstdint>

// ── Note Transposition (NTR + NTT) ───────────────────────────────────
//
// Vendor-agnostic implementation of the chord transform described in
// arranger-engine-spec-v0.9.md §6. A recorded note (relative to the style's
// source reference chord — C major/maj7 by convention) is transposed into the
// chord the user is currently playing:
//
//   1. NTR (Note Transposition Rule) handles the root: shift the whole pattern
//      by the root interval (RootTransposition) or keep it in place (RootFixed).
//   2. NTT (Note Transposition Table) remaps each pitch class to fit the target
//      chord *quality* (major/minor/dom7/…) and, for scale modes, the target
//      scale (melodic/harmonic/natural minor, dorian).
//
// The transform is PURE and REALTIME-SAFE: it computes on stack-only fixed-size
// buffers, performs no allocation, takes no locks, and makes no syscalls, so it
// is safe to call from the dispatch / audio path.

namespace ai_arranger::music {

using arranger::Chord;
using arranger::ChordType;

// Note Transposition Rule — how the root is handled (UASF-neutral).
enum class NtrRule : uint8_t {
    RootTransposition = 0,  // shift up by the root pitch-class interval (0..11); keep contour
    RootFixed         = 1,  // no root shift; only the NTT remap applies
    Guitar            = 2,  // SFF2; v1 falls back to RootTransposition
    Fifth             = 3,  // root+5th rule; v1 falls back to RootTransposition
    Bypass            = 4,  // no transposition at all (drums / SFX)
};

// Note Transposition Table — how chord quality / scale is remapped.
enum class NttMode : uint8_t {
    Bypass = 0,     // map[i] = i (identity, NTR only)
    Melody,         // chord tone -> chord tone; scale tone kept; else nearest
    Chord,          // force every note onto a target chord tone
    Bass,           // bass-optimised: root->root, fifth->fifth, snap to chord
    Guitar,         // SFF2 guitar comping: voice onto target chord tones
    MelodicMinor,
    HarmonicMinor,
    NaturalMinor,
    Dorian,
};

// Register limits (CASM High Key / Note Limit). Defaults change nothing.
struct RegisterLimits {
    uint8_t highKey  = 11;    // RootTransposition: a root pitch class above it shifts down an octave
    uint8_t noteLow  = 0;     // after transposition, fold up by octaves into [noteLow, noteHigh]
    uint8_t noteHigh = 127;   // (only when the range spans >= 12 notes)
};

// True iff `target` specifies an explicit On-Bass slash note distinct from its root.
constexpr bool hasSlashBass(Chord target) noexcept {
    return target.bass != 0 && (target.bass % 12) != (target.root % 12);
}

// Options for stack-only batch voicing transposition (`transposeVoicing`).
struct VoicingOptions {
    bool   avoid_unison_collapse = true; // shifts colliding degree to nearest unused target chord tone
    bool   enforce_lil_mud_guard = true; // prevents intervals < 7 st below C2 (36) on Chord/Pad tracks
    int8_t prev_centroid_midi    = -1;   // >= 0 enables smooth RootFixed voice-leading inversion
};

// Transpose one recorded note into `target`. `srcRootMidi` is the MIDI root of
// the style's source reference chord (60 = C by convention), and `srcChordType`
// is its recorded chord quality (defaults to Maj7 for legacy callers; StylePlayer
// passes each track's actual CASM source_chord_type, e.g. Major {0,4,7} vs Maj7).
// Returns a clamped MIDI note (0..127).
uint8_t transpose(uint8_t note, Chord target,
                  NtrRule ntr, NttMode ntt,
                  uint8_t srcRootMidi = 60, RegisterLimits limits = {},
                  ChordType srcChordType = ChordType::Maj7) noexcept;

// Realtime-safe stack-only batch voicing transform (max 16 simultaneous notes,
// zero heap allocations). Returns number of output notes written into `outNotes`.
size_t transposeVoicing(const uint8_t* inNotes, size_t count,
                        uint8_t* outNotes,
                        Chord target, NtrRule ntr, NttMode ntt,
                        uint8_t srcRootMidi = 60,
                        RegisterLimits limits = {},
                        VoicingOptions vopt = {}) noexcept;

// Map persisted Yamaha CASM (Ctb2/Ctab) NTR, NTT (low 7 bits) and NTT-bass bit
// into engine-neutral (NtrRule, NttMode).
void fromCasmRule(uint8_t casmNtr, uint8_t casmNtt, bool nttBass,
                  NtrRule& outNtr, NttMode& outNtt) noexcept;

// Default (NTR, NTT) pair for a track role, used when a track carries no
// explicit CASM transposition metadata. Vendor-agnostic mapping.
void defaultRuleForRole(uasf::TrackRole role,
                        NtrRule& ntr, NttMode& ntt) noexcept;

} // namespace ai_arranger::music

#endif // AI_ARRANGER_MUSIC_NTT_H
