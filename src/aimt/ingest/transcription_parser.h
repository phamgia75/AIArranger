// AIMT-M2 strict, fail-closed reader for `aimt_transcription_v1` (Zone B -> Zone A seam, off-RT only).
// Unknown/duplicate keys, wrong types, out-of-range values and unbounded input are all rejected.
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace ai_arranger::aimt::ingest {

inline constexpr std::size_t kMaxJsonBytes = 16u * 1024u * 1024u;
inline constexpr int kMaxJsonDepth = 32;
inline constexpr std::size_t kMaxNotesPerTrack = 65536;
inline constexpr std::size_t kMaxTracks = 256;
inline constexpr std::size_t kMaxSections = 64;
inline constexpr uint32_t kMaxSectionBars = 64;
inline constexpr uint32_t kMinPpqn = 96;
inline constexpr uint32_t kMaxPpqn = 1920;

struct AimtNote { uint32_t tick = 0, dur = 0; uint8_t pitch = 0, vel = 0; float conf = 0; };

struct AimtTrack {
    std::string role;                 // DRUM|PERC|BASS|ACC1..ACC5
    uint8_t korg_channel = 0;         // kBassCh, kDrumCh, kPercCh, kAcc1Ch..+4
    std::string section_id;
    double reliability = 0;       // double: a 0.499999999 must never round up to 0.5 before the gate
    bool excluded = false;
    std::string exclude_reason;
    std::vector<AimtNote> notes;
};

struct AimtSection {
    std::string id;
    uint32_t start_bar = 0, bars = 0;
    int8_t transpose_to_cmajor7 = 0;
    std::string role_guess;           // main|fill|intro|ending
};

struct AimtTranscription {
    uint32_t ppqn = 0;
    double tempo_bpm = 0;
    uint8_t num = 4, den = 4;
    std::vector<AimtSection> sections;
    std::vector<AimtTrack> tracks;
    std::string producer, source_stem, source_sha256;
};

// Section length in ticks (bars * num * ppqn * 4 / den) == korg::Element::length.
inline uint64_t sectionLengthTicks(uint32_t bars, uint32_t ppqn, uint32_t num, uint32_t den) {
    return uint64_t{bars} * num * ppqn * 4 / den;
}

// Every cross-field and range invariant of a transcription (also run by ingest() on directly built input).
// Returns an empty string when valid, otherwise the first violation. Never divides before ranges are checked.
std::string validateTranscription(const AimtTranscription& t);

// String fields: JSON escapes are decoded in full (RFC 8259, incl. \\uXXXX and surrogate pairs) to strict UTF-8.
// Schema rule: aimt_transcription_v1 string fields (producer, source.stem/sha256, section id/role_guess, track
// role/section_id/exclude_reason, object keys) must NOT contain U+0000, for safe C-string, SMF and path interop.
// The parser and validateTranscription() both refuse it with a schema error.

// Never throws; the string alternative is the rejection reason.
std::variant<AimtTranscription, std::string> parseAimtTranscriptionV1(std::string_view json);

}  // namespace ai_arranger::aimt::ingest
