#ifndef AI_ARRANGER_EXPORTERS_KORG_TIMBRE_PROFILER_H
#define AI_ARRANGER_EXPORTERS_KORG_TIMBRE_PROFILER_H

#include "engine/uasf/types.h"
#include "exporters/korg/genos_to_korg.h"
#include "exporters/korg/korg_style_smf.h"
#include "exporters/korg/megavoice_sanitizer.h"
#include "exporters/korg/yamaha_voice_catalog.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

// Track B Milestone Q4a: Standalone, header-only multi-signal Yamaha Genos/XG
// timbre profiler & per-element voice-change extractor.
//
// Boundaries & Invariants:
//   * Portable C++20 core only: zero JUCE/GUI dependency, zero src/media/ dependency.
//   * 100% deterministic, offline, strictly read-only analysis.
//   * Zero private owner names, bytes, or local file paths.
//   * Safe word/token-boundary keyword matching (no mid-word substring traps).

namespace ai_arranger::exporters::korg::quality {

// TimbreFamily, kTimbreFamilyCount, timbreFamilyName, isPercussiveTimbreFamily,
// timbreFamilyBit, TimbreSubFamily, and VoiceIdentityEvidence are defined in
// yamaha_voice_catalog.h (single source of truth across profiler, matcher,
// MegaVoice translator, and CASM track allocator).

struct TrackTimbreProfile {
    uint8_t               src_ch = 0;
    uint8_t               korg_ch = 0xFF;
    int                   yamaha_msb = -1;
    int                   yamaha_lsb = -1;
    int                   yamaha_pc  = -1;
    TimbreSubFamily       inferred;
    uint8_t               confidence = 0;          // 0..100
    VoiceIdentityEvidence evidence;                // Phase 7 (P7-M3) structured evidence & conflict flags
    // Signal features (computed deterministically over track notes):
    uint8_t               pitch_min    = 0;
    uint8_t               pitch_median = 60;
    uint8_t               pitch_max    = 127;
    uint8_t               max_polyphony = 0;       // 0=empty, 1=mono bass/lead, 3..6=chord/guitar/pad
    double                mean_duration_beats = 0.0; // <0.4 staccato/plucked, >1.5 pad/strings
    double                notes_per_bar       = 0.0;
    bool                  has_strum_offsets   = false;
    uint32_t              note_count          = 0;
    // Per-element mid-style voice changes (prevents first-wins drop across sections):
    std::map<uasf::SectionType, std::tuple<int, int, int>> element_yamaha_voices;
    std::string           rationale;
};

struct TimbreProfileOptions {
    uint32_t ppqn       = 480;    // ticks per quarter note (used for duration & strum timing)
    uint32_t tempo_mpqn = 500000; // microseconds per quarter note (120 BPM default)
    uint32_t bar_ticks  = 0;      // 0 -> default 4 * ppqn
    uint32_t bars       = 0;      // 0 -> inferred from note extent
};

// Canonical GM1/XG bell-attack synth pad programs:
//   PC 88: Pad 1 (New Age / Fantasia)
//   PC 98: FX 3 (Crystal)
//   PC 100: FX 5 (Brightness)
// These programs combine a bell/chime attack transient with a sustained synth pad;
// pairing them on MSB=0 with a MalletPerc track name (e.g. "BellMel", "Bell",
// "Chime", "CrystalBell") corroborates SynthPad rather than triggering
// ForbiddenCrossFamily (bare "Crystal" already avoids MalletPerc conflict directly).
inline constexpr bool isGmBellAttackPadProgram(int pc) noexcept {
    return pc == 88 || pc == 98 || pc == 100;
}

namespace timbre_detail {

inline bool isAsciiAlpha(char c) noexcept { return yamaha_lex_detail::isAsciiAlpha(c); }
inline bool isAsciiDigit(char c) noexcept { return yamaha_lex_detail::isAsciiDigit(c); }
inline bool isAsciiAlnum(char c) noexcept { return yamaha_lex_detail::isAsciiAlnum(c); }
inline char lowerAsciiChar(char c) noexcept { return yamaha_lex_detail::lowerAsciiChar(c); }
inline bool isAsciiUpper(char c) noexcept { return yamaha_lex_detail::isAsciiUpper(c); }
inline bool isAsciiLower(char c) noexcept { return yamaha_lex_detail::isAsciiLower(c); }

inline std::vector<std::string> tokenizeSafeWords(std::string_view input) {
    return yamaha_lex_detail::tokenizeSafeWords(input);
}

inline bool hasToken(const std::vector<std::string>& tokens, std::string_view exact) noexcept {
    return yamaha_lex_detail::hasToken(tokens, exact);
}

inline bool hasAnyToken(const std::vector<std::string>& tokens,
                        std::initializer_list<const char*> candidates) noexcept {
    return yamaha_lex_detail::hasAnyToken(tokens, candidates);
}

inline bool isGenericTrackName(const std::vector<std::string>& tokens) noexcept {
    return yamaha_lex_detail::isGenericTrackName(tokens);
}

inline bool nameSuggestsDncOrArticulation(const std::vector<std::string>& tokens) noexcept {
    return yamaha_lex_detail::nameSuggestsDncOrArticulation(tokens);
}

// Complete GM / XG Program Change (0..127) -> TimbreSubFamily mapping.
inline TimbreSubFamily classifyGmProgramChange(int pc) {
    if (pc < 0 || pc > 127) return {};
    switch (pc) {
        // 0..7 Piano / EP / Harpsichord / Clavinet
        case 0:  return {TimbreFamily::Piano, "Acoustic Grand Piano", false};
        case 1:  return {TimbreFamily::Piano, "Bright Acoustic Piano", false};
        case 2:  return {TimbreFamily::Piano, "Electric Grand Piano", false};
        case 3:  return {TimbreFamily::Piano, "Honky-Tonk Piano", false};
        case 4:  return {TimbreFamily::ElectricPiano, "Rhodes EP", false};
        case 5:  return {TimbreFamily::ElectricPiano, "DX / FM EP", false};
        case 6:  return {TimbreFamily::Piano, "Harpsichord", false};
        case 7:  return {TimbreFamily::ElectricPiano, "Clavinet", false};

        // 8..15 Chromatic Percussion / Mallet
        case 8:  return {TimbreFamily::MalletPerc, "Celesta", false};
        case 9:  return {TimbreFamily::MalletPerc, "Glockenspiel", false};
        case 10: return {TimbreFamily::MalletPerc, "Music Box", false};
        case 11: return {TimbreFamily::MalletPerc, "Vibraphone", false};
        case 12: return {TimbreFamily::MalletPerc, "Marimba", false};
        case 13: return {TimbreFamily::MalletPerc, "Xylophone", false};
        case 14: return {TimbreFamily::MalletPerc, "Tubular Bells", false};
        case 15: return {TimbreFamily::MalletPerc, "Dulcimer", false};

        // 16..20 Organ
        case 16: return {TimbreFamily::Organ, "Drawbar Organ", false};
        case 17: return {TimbreFamily::Organ, "Percussive Organ", false};
        case 18: return {TimbreFamily::Organ, "Rock Organ", false};
        case 19: return {TimbreFamily::Organ, "Church Organ", false};
        case 20: return {TimbreFamily::Organ, "Reed Organ", false};

        // 21..23 Accordion / Harmonica
        case 21: return {TimbreFamily::Accordion, "Accordion", false};
        case 22: return {TimbreFamily::Accordion, "Harmonica", false};
        case 23: return {TimbreFamily::Accordion, "Tango Accordion / Bandoneon", false};

        // 24..25 Acoustic Guitar
        case 24: return {TimbreFamily::AcousticGuitar, "Nylon Acoustic Guitar", false};
        case 25: return {TimbreFamily::AcousticGuitar, "Steel Acoustic Guitar", false};

        // 26..31 Electric Guitar
        case 26: return {TimbreFamily::ElectricGuitar, "Jazz Electric Guitar", false};
        case 27: return {TimbreFamily::ElectricGuitar, "Clean Electric Guitar", false};
        case 28: return {TimbreFamily::ElectricGuitar, "Muted Electric Guitar", false};
        case 29: return {TimbreFamily::ElectricGuitar, "Overdriven Electric Guitar", false};
        case 30: return {TimbreFamily::ElectricGuitar, "Distortion Electric Guitar", false};
        case 31: return {TimbreFamily::ElectricGuitar, "Guitar Harmonics", false};

        // 32..39 Bass
        case 32: return {TimbreFamily::AcousticBass, "Acoustic Upright Bass", false};
        case 33: return {TimbreFamily::ElectricBass, "Finger Electric Bass", false};
        case 34: return {TimbreFamily::ElectricBass, "Pick Electric Bass", false};
        case 35: return {TimbreFamily::ElectricBass, "Fretless Electric Bass", false};
        case 36: return {TimbreFamily::ElectricBass, "Slap Bass 1", false};
        case 37: return {TimbreFamily::ElectricBass, "Slap Bass 2", false};
        case 38: return {TimbreFamily::SynthBass, "Synth Bass 1", false};
        case 39: return {TimbreFamily::SynthBass, "Synth Bass 2", false};

        // 40..51 Strings / Harp / Timpani / Ensemble
        case 40: return {TimbreFamily::Strings, "Solo Violin", false};
        case 41: return {TimbreFamily::Strings, "Solo Viola", false};
        case 42: return {TimbreFamily::Strings, "Solo Cello", false};
        case 43: return {TimbreFamily::AcousticBass, "Contrabass", false};
        case 44: return {TimbreFamily::Strings, "Tremolo Strings", false};
        case 45: return {TimbreFamily::Strings, "Pizzicato Strings", false};
        case 46: return {TimbreFamily::PluckedStrings, "Orchestral Harp", false};
        case 47: return {TimbreFamily::MalletPerc, "Timpani", false};
        case 48: return {TimbreFamily::Strings, "String Ensemble 1", false};
        case 49: return {TimbreFamily::Strings, "String Ensemble 2", false};
        case 50: return {TimbreFamily::Strings, "Synth Strings 1", false};
        case 51: return {TimbreFamily::Strings, "Synth Strings 2", false};

        // 52..55 Choir / Voice
        case 52: return {TimbreFamily::ChoirPad, "Choir Aahs", false};
        case 53: return {TimbreFamily::ChoirPad, "Voice Oohs", false};
        case 54: return {TimbreFamily::ChoirPad, "Synth Choir", false};
        case 55: return {TimbreFamily::ChoirPad, "Orchestra Hit", false};

        // 56..63 Brass
        case 56: return {TimbreFamily::Brass, "Trumpet", false};
        case 57: return {TimbreFamily::Brass, "Trombone", false};
        case 58: return {TimbreFamily::Brass, "Tuba", false};
        case 59: return {TimbreFamily::Brass, "Muted Trumpet", false};
        case 60: return {TimbreFamily::Brass, "French Horn", false};
        case 61: return {TimbreFamily::Brass, "Brass Section", false};
        case 62: return {TimbreFamily::Brass, "Synth Brass 1", false};
        case 63: return {TimbreFamily::Brass, "Synth Brass 2", false};

        // 64..71 Sax / Reed
        case 64: return {TimbreFamily::SaxReed, "Soprano Sax", false};
        case 65: return {TimbreFamily::SaxReed, "Alto Sax", false};
        case 66: return {TimbreFamily::SaxReed, "Tenor Sax", false};
        case 67: return {TimbreFamily::SaxReed, "Baritone Sax", false};
        case 68: return {TimbreFamily::SaxReed, "Oboe", false};
        case 69: return {TimbreFamily::SaxReed, "English Horn", false};
        case 70: return {TimbreFamily::SaxReed, "Bassoon", false};
        case 71: return {TimbreFamily::SaxReed, "Clarinet", false};

        // 72..79 Flute / Pipe
        case 72: return {TimbreFamily::FlutePipe, "Piccolo", false};
        case 73: return {TimbreFamily::FlutePipe, "Flute", false};
        case 74: return {TimbreFamily::FlutePipe, "Recorder", false};
        case 75: return {TimbreFamily::FlutePipe, "Pan Flute", false};
        case 76: return {TimbreFamily::FlutePipe, "Blown Bottle", false};
        case 77: return {TimbreFamily::FlutePipe, "Shakuhachi", false};
        case 78: return {TimbreFamily::FlutePipe, "Whistle", false};
        case 79: return {TimbreFamily::FlutePipe, "Ocarina", false};

        // 80..87 Synth Lead
        case 80: return {TimbreFamily::SynthLead, "Square Lead", false};
        case 81: return {TimbreFamily::SynthLead, "Sawtooth Lead", false};
        case 82: return {TimbreFamily::SynthLead, "Calliope Lead", false};
        case 83: return {TimbreFamily::SynthLead, "Chiff Lead", false};
        case 84: return {TimbreFamily::SynthLead, "Charang Lead", false};
        case 85: return {TimbreFamily::SynthLead, "Voice Lead", false};
        case 86: return {TimbreFamily::SynthLead, "Fifths Lead", false};
        case 87: return {TimbreFamily::SynthLead, "Bass + Lead", false};

        // 88..95 Synth Pad
        case 88: return {TimbreFamily::SynthPad, "New Age Pad", false};
        case 89: return {TimbreFamily::SynthPad, "Warm Pad", false};
        case 90: return {TimbreFamily::SynthPad, "Polysynth Pad", false};
        case 91: return {TimbreFamily::ChoirPad, "Choir Pad", false};
        case 92: return {TimbreFamily::SynthPad, "Bowed Pad", false};
        case 93: return {TimbreFamily::SynthPad, "Metallic Pad", false};
        case 94: return {TimbreFamily::SynthPad, "Halo Pad", false};
        case 95: return {TimbreFamily::SynthPad, "Sweep Pad", false};

        // 96..103 Synth Effects / Atmospheric Pads
        case 96:  return {TimbreFamily::SynthPad, "Rain Pad", false};
        case 97:  return {TimbreFamily::SynthPad, "Soundtrack Pad", false};
        case 98:  return {TimbreFamily::SynthPad, "Crystal Pad", false};
        case 99:  return {TimbreFamily::SynthPad, "Atmosphere Pad", false};
        case 100: return {TimbreFamily::SynthPad, "Brightness Pad", false};
        case 101: return {TimbreFamily::SynthPad, "Goblins Pad", false};
        case 102: return {TimbreFamily::SynthPad, "Echoes Pad", false};
        case 103: return {TimbreFamily::SynthPad, "Sci-Fi Pad", false};

        // 104..111 Ethnic Melodic
        case 104: return {TimbreFamily::EthnicMelodic, "Sitar", false};
        case 105: return {TimbreFamily::EthnicMelodic, "Banjo", false};
        case 106: return {TimbreFamily::EthnicMelodic, "Shamisen", false};
        case 107: return {TimbreFamily::EthnicMelodic, "Koto", false};
        case 108: return {TimbreFamily::EthnicMelodic, "Kalimba", false};
        case 109: return {TimbreFamily::EthnicMelodic, "Bagpipe", false};
        case 110: return {TimbreFamily::EthnicMelodic, "Fiddle", false};
        case 111: return {TimbreFamily::EthnicMelodic, "Shanai", false};

        // 112..119 Melodic Percussion
        case 112: return {TimbreFamily::MalletPerc, "Tinkle Bell", false};
        case 113: return {TimbreFamily::MalletPerc, "Agogo", false};
        case 114: return {TimbreFamily::MalletPerc, "Steel Drums", false};
        case 115: return {TimbreFamily::PercussionKit, "Woodblock", false};
        case 116: return {TimbreFamily::PercussionKit, "Taiko Drum", false};
        case 117: return {TimbreFamily::PercussionKit, "Melodic Tom", false};
        case 118: return {TimbreFamily::PercussionKit, "Synth Drum", false};
        case 119: return {TimbreFamily::PercussionKit, "Reverse Cymbal", false};

        // 120..127 Sound Effects (intentionally Unidentified so SFX never mimics melodic voice)
        default:  return {TimbreFamily::Unknown, "Sound Effect", false};
    }
}

struct KeywordMatch {
    TimbreSubFamily sub;
    uint8_t         confidence = 0;
    std::string     matched_rule;
    bool            is_fx_candidate = false;
};

// Delegates directly to the single-source-of-truth unified Yamaha abbreviation lexicon
// in yamaha_voice_catalog.h (eliminates all duplicated keyword tables & "60sCl" -> Clarinet).
inline KeywordMatch classifyByKeywords(std::string_view name,
                                       uasf::TrackRole role,
                                       uint8_t korg_ch) {
    const auto m = classifyYamahaTrackName(name, role, korg_ch);
    return KeywordMatch{m.sub, m.confidence, m.matched_rule, m.is_fx_candidate};
}

inline bool isGenericKeywordRule(std::string_view rule) noexcept {
    return rule == "keyword:guitar-generic" ||
           rule == "keyword:bass-generic" ||
           rule == "keyword:drum-kit" ||
           rule == "keyword:perc" ||
           rule == "keyword:piano-generic";
}

struct SignalFeatures {
    uint8_t  pitch_min = 0;
    uint8_t  pitch_median = 60;
    uint8_t  pitch_max = 127;
    uint8_t  max_polyphony = 0;
    double   mean_duration_beats = 0.0;
    double   notes_per_bar = 0.0;
    bool     has_strum_offsets = false;
    uint32_t note_count = 0;
};

inline SignalFeatures computeSignalFeatures(const std::vector<NoteSpan>& notes,
                                            const TimbreProfileOptions& opt) {
    SignalFeatures f{};
    if (notes.empty()) return f;

    const uint32_t ppqn = opt.ppqn ? opt.ppqn : 480u;
    const uint32_t tempo_mpqn = opt.tempo_mpqn ? opt.tempo_mpqn : 500000u;
    const uint64_t bar_ticks = opt.bar_ticks
                                   ? uint64_t{opt.bar_ticks}
                                   : std::max<uint64_t>(1u, uint64_t{ppqn} * 4u);

    f.note_count = static_cast<uint32_t>(notes.size());

    std::vector<uint8_t> pitches;
    pitches.reserve(notes.size());

    struct SweepPoint {
        uint64_t tick;
        int8_t   delta; // -1 for NoteOff (ordered BEFORE +1 NoteOn at equal tick)
    };
    std::vector<SweepPoint> sweep;
    sweep.reserve(notes.size() * 2);

    std::vector<NoteSpan> sorted_notes;
    sorted_notes.reserve(notes.size());

    double sum_dur_beats = 0.0;
    uint64_t max_end_tick = 0;

    for (const auto& n : notes) {
        const uint8_t p = std::min<uint8_t>(n.pitch, 127u);
        const uint64_t on64  = uint64_t{n.on_tick};
        const uint64_t off64 = (n.off_tick > n.on_tick) ? uint64_t{n.off_tick} : (on64 + 1u);
        pitches.push_back(p);
        sweep.push_back({on64, +1});
        sweep.push_back({off64, -1});
        sum_dur_beats += static_cast<double>(off64 - on64) / static_cast<double>(ppqn);
        if (off64 > max_end_tick) max_end_tick = off64;
        NoteSpan clean = n;
        clean.pitch = p;
        clean.off_tick = static_cast<uint32_t>(std::min<uint64_t>(off64, UINT32_MAX));
        sorted_notes.push_back(clean);
    }

    std::sort(pitches.begin(), pitches.end());
    f.pitch_min = pitches.front();
    f.pitch_max = pitches.back();
    f.pitch_median = pitches[pitches.size() / 2];

    std::sort(sweep.begin(), sweep.end(), [](const SweepPoint& a, const SweepPoint& b) {
        if (a.tick != b.tick) return a.tick < b.tick;
        return a.delta < b.delta; // NoteOff (-1) before NoteOn (+1)
    });
    int cur_poly = 0;
    int max_poly = 0;
    for (const auto& sp : sweep) {
        cur_poly += sp.delta;
        if (cur_poly > max_poly) max_poly = cur_poly;
    }
    f.max_polyphony = static_cast<uint8_t>(std::clamp(max_poly, 0, 255));
    f.mean_duration_beats = sum_dur_beats / static_cast<double>(notes.size());

    const uint64_t bars = opt.bars
                              ? uint64_t{opt.bars}
                              : std::max<uint64_t>(1u, (max_end_tick / bar_ticks) +
                                                           ((max_end_tick % bar_ticks) ? 1u : 0u));
    f.notes_per_bar = static_cast<double>(notes.size()) / static_cast<double>(bars);

    // Detect guitar-like strum offsets: consecutive onset deltas in [5 ms, 60 ms]
    // forming >= 3-note clusters with consistent pitch direction.
    const double ticks_per_ms = (static_cast<double>(ppqn) * 1000.0) / static_cast<double>(tempo_mpqn);
    const double max_u32_d    = static_cast<double>(UINT32_MAX - 1u);
    const double min_strum_d  = std::clamp(std::floor(5.0 * ticks_per_ms), 1.0, max_u32_d);
    const double max_strum_d  = std::clamp(std::ceil(60.0 * ticks_per_ms), 1.0, max_u32_d);
    const uint32_t min_strum_ticks = static_cast<uint32_t>(min_strum_d);
    const uint32_t max_strum_ticks = std::max<uint32_t>(min_strum_ticks + 1u,
                                                        static_cast<uint32_t>(max_strum_d));

    std::sort(sorted_notes.begin(), sorted_notes.end(), [](const NoteSpan& a, const NoteSpan& b) {
        if (a.on_tick != b.on_tick) return a.on_tick < b.on_tick;
        return a.pitch < b.pitch;
    });

    uint32_t strum_clusters = 0;
    size_t idx = 0;
    while (idx < sorted_notes.size()) {
        size_t end = idx + 1;
        uint32_t staggered_steps = 0;
        bool all_up = true;
        bool all_down = true;
        while (end < sorted_notes.size()) {
            const uint32_t dt = sorted_notes[end].on_tick - sorted_notes[end - 1].on_tick;
            if (dt > max_strum_ticks) break;
            if (dt >= min_strum_ticks) ++staggered_steps;
            if (sorted_notes[end].pitch < sorted_notes[end - 1].pitch) all_up = false;
            if (sorted_notes[end].pitch > sorted_notes[end - 1].pitch) all_down = false;
            ++end;
        }
        const size_t cluster_size = end - idx;
        if (cluster_size >= 3 && staggered_steps >= 2 && (all_up || all_down)) {
            ++strum_clusters;
        }
        idx = end;
    }
    f.has_strum_offsets = (strum_clusters >= 1);
    return f;
}

} // namespace timbre_detail

// Extracts the initial Yamaha voice (MSB, LSB, PC) seen in a track's event list.
// Unset components remain -1 (matching genos_to_korg.h TrackRow convention).
inline std::tuple<int, int, int> extractSectionYamahaVoice(const std::vector<uasf::MidiEvent>& events) {
    std::vector<const uasf::MidiEvent*> ordered;
    ordered.reserve(events.size());
    for (const auto& e : events) ordered.push_back(&e);
    std::stable_sort(ordered.begin(), ordered.end(), [](const uasf::MidiEvent* a, const uasf::MidiEvent* b) {
        return a->tick < b->tick;
    });

    int cur_msb = -1;
    int cur_lsb = -1;
    for (const auto* e : ordered) {
        if (e->type == uasf::MidiEventType::ControlChange && e->data1 == 0) {
            cur_msb = static_cast<int>(e->data2);
        } else if (e->type == uasf::MidiEventType::ControlChange && e->data1 == 32) {
            cur_lsb = static_cast<int>(e->data2);
        } else if (e->type == uasf::MidiEventType::ProgramChange) {
            return {cur_msb, cur_lsb, static_cast<int>(e->data1)};
        }
    }
    return {cur_msb, cur_lsb, -1};
}

// Extracts paired NoteSpans from raw UASF MidiEvents.
inline std::vector<NoteSpan> extractNoteSpansFromEvents(const std::vector<uasf::MidiEvent>& events,
                                                        uint32_t default_end_tick = 0) {
    std::vector<const uasf::MidiEvent*> ordered;
    ordered.reserve(events.size());
    for (const auto& e : events) ordered.push_back(&e);
    std::stable_sort(ordered.begin(), ordered.end(), [](const uasf::MidiEvent* a, const uasf::MidiEvent* b) {
        return a->tick < b->tick;
    });

    std::vector<NoteSpan> spans;
    std::map<uint8_t, std::deque<size_t>> open;
    uint32_t max_tick = default_end_tick;
    for (const auto* e : ordered) {
        const uint32_t t = static_cast<uint32_t>(std::min<uint64_t>(e->tick, 0x0FFFFFFFu));
        if (t > max_tick) max_tick = t;
        const bool isOn  = (e->type == uasf::MidiEventType::NoteOn && e->data2 > 0);
        const bool isOff = (e->type == uasf::MidiEventType::NoteOff) ||
                           (e->type == uasf::MidiEventType::NoteOn && e->data2 == 0);
        if (isOn) {
            open[e->data1].push_back(spans.size());
            NoteSpan ns{};
            ns.on_tick = t;
            ns.off_tick = 0; // closed below
            ns.pitch = std::min<uint8_t>(e->data1, 127u);
            ns.vel = std::clamp<uint8_t>(e->data2, 1u, 127u);
            spans.push_back(ns);
        } else if (isOff) {
            auto it = open.find(e->data1);
            if (it != open.end() && !it->second.empty()) {
                const size_t idx = it->second.front();
                it->second.pop_front();
                spans[idx].off_tick = (t > spans[idx].on_tick) ? t : (spans[idx].on_tick + 1u);
            }
        }
    }
    const uint32_t fallback_end = max_tick + 1u;
    for (auto& ns : spans) {
        if (ns.off_tick <= ns.on_tick) {
            ns.off_tick = std::max<uint32_t>(fallback_end, ns.on_tick + 1u);
        }
    }
    return spans;
}

// Extracts per-section Yamaha voice selections for a given source MIDI channel across all sections.
inline std::map<uasf::SectionType, std::tuple<int, int, int>> extractElementYamahaVoices(
    const uasf::StyleDefinition& style,
    uint8_t src_ch) {
    std::map<uasf::SectionType, std::tuple<int, int, int>> out;
    for (const auto& sec : style.sections) {
        for (const auto& tr : sec.tracks) {
            if (tr.midi_channel != src_ch) continue;
            const auto voice = extractSectionYamahaVoice(tr.events);
            const auto [msb, lsb, pc] = voice;
            if (msb >= 0 || lsb >= 0 || pc >= 0) {
                out[sec.type] = voice;
            }
            break;
        }
    }
    return out;
}

// Deterministic multi-signal Yamaha track timbre profiler.
// Resolution priority:
//   1. Yamaha Bank/PC taxonomy (XG Drum 127/0, Revo! Drum 62/100, SFX/Perc 126/0,
//      MegaVoice Guitar 63/120, MegaVoice Bass 63/60, MegaVoice 8/60, GM/XG/Panel/S.Art 0/8/104)
//   2. Safe word-boundary multi-lingual / Yamaha abbreviation keyword matcher
//   3. Musical signal disambiguator (pitch median, polyphony, mean duration, strum offsets) + role fallback
inline TrackTimbreProfile profileTrackTimbre(
    int yamaha_msb,
    int yamaha_lsb,
    int yamaha_pc,
    const std::string& track_name,
    uasf::TrackRole role,
    const std::vector<NoteSpan>& notes,
    const std::map<uasf::SectionType, std::tuple<int, int, int>>& element_yamaha_voices = {},
    uint8_t src_ch = 0,
    uint8_t korg_ch = 0xFF,
    const TimbreProfileOptions& opt = {}) {
    TrackTimbreProfile prof{};
    prof.src_ch = src_ch;
    prof.korg_ch = korg_ch;
    prof.yamaha_msb = yamaha_msb;
    prof.yamaha_lsb = yamaha_lsb;
    prof.yamaha_pc  = yamaha_pc;
    prof.element_yamaha_voices = element_yamaha_voices;

    // Step 0: always compute deterministic musical signal features.
    const auto sig = timbre_detail::computeSignalFeatures(notes, opt);
    prof.pitch_min           = sig.pitch_min;
    prof.pitch_median        = sig.pitch_median;
    prof.pitch_max           = sig.pitch_max;
    prof.max_polyphony       = sig.max_polyphony;
    prof.mean_duration_beats = sig.mean_duration_beats;
    prof.notes_per_bar       = sig.notes_per_bar;
    prof.has_strum_offsets   = sig.has_strum_offsets;
    prof.note_count          = sig.note_count;

    const auto tokens = timbre_detail::tokenizeSafeWords(track_name);
    const auto kw = timbre_detail::classifyByKeywords(track_name, role, korg_ch);
    const bool nameDnc = timbre_detail::nameSuggestsDncOrArticulation(tokens);
    const bool validPc = (yamaha_pc >= 0 && yamaha_pc <= 127);
    const bool validBank = (yamaha_msb >= 0 && yamaha_msb <= 127 && yamaha_lsb >= 0 && yamaha_lsb <= 127);
    const bool isPercTarget = (korg_ch == kPercCh || role == uasf::TrackRole::Percussion);
    const bool isDrumTarget = (korg_ch == kDrumCh || role == uasf::TrackRole::Drum);

    // Populate structured Phase 7 voice-identity evidence.
    prof.evidence.bank_class = classifyYamahaBank(yamaha_msb, yamaha_lsb);
    prof.evidence.name_family = kw.sub.family;
    prof.evidence.is_fx_only_track = kw.is_fx_candidate;
    if (sig.note_count > 0) {
        if (sig.max_polyphony <= 1 && sig.pitch_median <= 48) {
            prof.evidence.signal_family = TimbreFamily::ElectricBass;
        } else if (sig.max_polyphony >= 3 && sig.mean_duration_beats >= 1.8) {
            prof.evidence.signal_family = (role == uasf::TrackRole::Pad) ? TimbreFamily::SynthPad : TimbreFamily::Strings;
        } else if (sig.max_polyphony >= 3 && sig.has_strum_offsets) {
            prof.evidence.signal_family = TimbreFamily::AcousticGuitar;
        } else if (sig.max_polyphony >= 3) {
            prof.evidence.signal_family = TimbreFamily::Piano;
        }
    }

    // ── Signal 1: Primary-Doc Verified Yamaha Voice Catalog + Bank Taxonomy ──
    // Phase 7 (P1-4): Handle MSB == 8 non-GM Yamaha Panel / MegaVoice / S.Art bank
    // REGARDLESS of whether CC32 (LSB) was present (`yamaha_lsb == -1`), so missing LSB
    // can NEVER bypass the non-GM guard and fall through to Signal-3 Piano polyphony guessing!
    if (yamaha_msb == 8 && (!validBank || !validPc)) {
        const int eff_lsb = (yamaha_lsb >= 0 && yamaha_lsb <= 127) ? yamaha_lsb : 0;
        const bool isSArt = (yamaha_lsb >= 64);
        const bool isMegaLsb = (yamaha_lsb == 0 || yamaha_lsb == 60);
        if (isDrumTarget || isPercTarget) {
            TimbreSubFamily sub{};
            sub.family = isPercTarget ? TimbreFamily::PercussionKit : TimbreFamily::DrumKit;
            sub.sub_family = (kw.confidence > 0 && kw.sub.family == sub.family)
                                 ? kw.sub.sub_family
                                 : (isPercTarget ? "Percussion Kit" : "Drum Kit");
            sub.prefers_dnc = nameDnc || isSArt;
            prof.inferred = std::move(sub);
            prof.evidence.verification = VerificationStatus::SemanticCorroborated;
            prof.confidence = 80;
            prof.rationale = "yamaha-bank:8-drum-role-guard";
            return prof;
        }
        if (kw.confidence > 0 && kw.sub.family != TimbreFamily::Unknown) {
            TimbreSubFamily sub = kw.sub;
            sub.prefers_dnc = sub.prefers_dnc || isSArt || isMegaLsb || nameDnc;
            prof.inferred = std::move(sub);
            prof.evidence.is_fx_only_track = kw.is_fx_candidate;
            prof.evidence.is_catalog_megavoice = isMegaLsb;
            prof.evidence.is_catalog_sart = isSArt;
            prof.evidence.verification = VerificationStatus::SemanticCorroborated;
            prof.confidence = std::min<uint8_t>(kw.confidence, uint8_t{84});
            prof.rationale = (eff_lsb == 0) ? "yamaha-bank:8-panel-semantic-missing-lsb"
                                            : "yamaha-bank:8-panel-semantic";
            return prof;
        }
        if (korg_ch == kBassCh || role == uasf::TrackRole::Bass) {
            prof.inferred = {TimbreFamily::ElectricBass, "Finger Electric Bass", isSArt || isMegaLsb || nameDnc};
            prof.evidence.verification = VerificationStatus::SemanticCorroborated;
            prof.confidence = 78;
            prof.rationale = "yamaha-bank:8-panel-bass-role";
            return prof;
        }
        prof.inferred = {TimbreFamily::Unknown, "Unverified Yamaha MSB=8 Voice", isSArt || isMegaLsb || nameDnc};
        prof.evidence.verification = VerificationStatus::UnknownUnverified;
        prof.confidence = 0;
        prof.rationale = "yamaha-bank:8-non-gm-unverified-missing-lsb";
        return prof;
    }

    if (validBank && validPc) {
        // 1.0 Primary-Doc Verified Yamaha Voice Catalog (handles MSB=8, MSB=104, MSB=127/8, MSB=126/8, MSB=0).
        if (const auto* cat = lookupVerifiedYamahaVoice(yamaha_msb, yamaha_lsb, yamaha_pc)) {
            prof.evidence.catalog_family = cat->family;
            prof.evidence.is_catalog_megavoice = cat->is_megavoice;
            prof.evidence.is_catalog_sart = cat->is_sart;

            if (isDrumTarget || isPercTarget) {
                TimbreSubFamily sub{};
                const bool isStandardXgDrumBank = (yamaha_msb == 127 && yamaha_lsb == 0 && cat->is_drum_kit);
                const bool dedicatedXgDrumKit =
                    isStandardXgDrumBank && cat->family == TimbreFamily::DrumKit &&
                    yamaha_pc >= 16 && yamaha_pc <= 47;
                sub.family = dedicatedXgDrumKit
                                 ? TimbreFamily::DrumKit
                                 : (isPercTarget ? TimbreFamily::PercussionKit : TimbreFamily::DrumKit);
                if (cat->is_drum_kit && cat->sub_family && cat->sub_family[0]) {
                    sub.sub_family = (isPercTarget && isStandardXgDrumBank && yamaha_pc <= 7)
                                         ? std::string("Standard Percussion Kit")
                                         : std::string(cat->sub_family);
                } else {
                    sub.sub_family = isPercTarget ? "Percussion Kit" : "Drum Kit";
                }
                // Restrict track-name sub-family refinement strictly to generic XG 127/0 kits
                // (Standard/Room PC <= 8); NEVER let a track name override verified Revo! 127/8
                // or 126/8 catalog kits or dedicated XG kits (Rock/Elec/Jazz/Brush/Symphony).
                if (isStandardXgDrumBank && yamaha_pc <= 8 &&
                    kw.confidence > 0 && kw.sub.family == sub.family &&
                    kw.matched_rule != "keyword:drum-kit" && kw.matched_rule != "keyword:perc") {
                    sub.sub_family = kw.sub.sub_family;
                }
                sub.prefers_dnc = cat->is_sart || cat->is_megavoice || nameDnc || (yamaha_msb == 127 && yamaha_lsb == 8);
                prof.inferred = std::move(sub);
                prof.evidence.verification = VerificationStatus::PrimaryDocVerified;
                prof.confidence = 95;
                prof.rationale = std::string("yamaha-catalog:") + cat->voice_name;
                return prof;
            }

            // Dedicated FX-only trigger track using a verified MegaVoice (e.g., "StGt FX" on 8/0/1 Mega SteelGuitar).
            if (kw.is_fx_candidate) {
                prof.inferred = {cat->family, "Guitar Articulation FX", true};
                prof.evidence.is_fx_only_track = true;
                prof.evidence.verification = VerificationStatus::PrimaryDocVerified;
                prof.confidence = 84;
                prof.rationale = std::string("yamaha-catalog-fx:") + cat->voice_name;
                return prof;
            }

            // Canonical GM1/XG bell-attack synth pad corroboration on MSB=0 (PC 88/98/100).
            if (yamaha_msb == 0 && isGmBellAttackPadProgram(yamaha_pc) &&
                cat->family == TimbreFamily::SynthPad &&
                kw.confidence > 0 && kw.sub.family == TimbreFamily::MalletPerc) {
                std::string bellPadSub = (yamaha_pc == 98) ? "Bell / Crystal Pad" : "Bell / New Age Pad";
                prof.inferred = {TimbreFamily::SynthPad, std::move(bellPadSub), cat->is_megavoice || cat->is_sart || nameDnc};
                prof.evidence.signal_conflict = false;
                prof.evidence.verification = VerificationStatus::PrimaryDocVerified;
                prof.confidence = 90;
                prof.rationale = "yamaha-bank:0-gm-bell-attack-pad";
                return prof;
            }

            // Conflict check: explicit track name contradicting verified catalog family -> flag conflict!
            if (kw.confidence > 0 && kw.sub.family != TimbreFamily::Unknown &&
                evaluateFamilyCompatibility(cat->family, kw.sub.family) == FamilyCompatibility::ForbiddenCrossFamily) {
                prof.inferred = {cat->family, cat->sub_family, cat->is_megavoice || cat->is_sart || nameDnc};
                prof.evidence.signal_conflict = true;
                prof.evidence.verification = VerificationStatus::UnknownUnverified;
                prof.evidence.conflict_detail = std::string("catalog ") + timbreFamilyName(cat->family) +
                                                " contradicts track name " + timbreFamilyName(kw.sub.family);
                prof.confidence = 32;
                prof.rationale = std::string("yamaha-catalog-conflict:") + cat->voice_name;
                return prof;
            }

            TimbreSubFamily sub{cat->family, cat->sub_family, cat->is_megavoice || cat->is_sart || nameDnc};
            if (kw.confidence > 0 && kw.sub.family == cat->family &&
                !timbre_detail::isGenericKeywordRule(kw.matched_rule)) {
                sub.sub_family = kw.sub.sub_family;
            }
            prof.inferred = std::move(sub);
            prof.evidence.verification = VerificationStatus::PrimaryDocVerified;
            prof.confidence = 94;
            prof.rationale = std::string("yamaha-catalog:") + cat->voice_name;
            return prof;
        }

        // 1a. XG Drum Kits (127/0) & Genos Revo! Drum Kits (127/8 unverified PC)
        if (yamaha_msb == 127 && (yamaha_lsb == 0 || yamaha_lsb == 8)) {
            const bool isRevo127 = (yamaha_lsb == 8);
            TimbreSubFamily sub{};
            sub.family = isPercTarget ? TimbreFamily::PercussionKit : TimbreFamily::DrumKit;
            sub.prefers_dnc = isRevo127 || nameDnc;
            if (isRevo127) {
                sub.sub_family = (kw.confidence > 0 && kw.sub.family == sub.family &&
                                  kw.matched_rule != "keyword:drum-kit" && kw.matched_rule != "keyword:perc")
                                     ? ("Revo! " + kw.sub.sub_family)
                                     : (isPercTarget ? "Revo! Percussion Kit" : "Revo! Standard Pop Drum Kit");
                prof.inferred = std::move(sub);
                prof.evidence.verification = (kw.confidence > 0) ? VerificationStatus::SemanticCorroborated
                                                                 : VerificationStatus::CorpusObservedUnverified;
                prof.confidence = 84;
                prof.rationale = "yamaha-bank:127/8-revo-drum";
                return prof;
            }
            if (yamaha_pc <= 7) {
                sub.sub_family = isPercTarget ? "Standard Percussion Kit" : "Standard Drum Kit";
            } else if (yamaha_pc <= 15) {
                sub.sub_family = "Room Drum Kit";
            } else if (yamaha_pc <= 23) {
                sub.family = TimbreFamily::DrumKit;
                sub.sub_family = "Rock / Power Drum Kit";
            } else if (yamaha_pc <= 31) {
                sub.family = TimbreFamily::DrumKit;
                sub.sub_family = "Electronic / Analog Drum Kit";
            } else if (yamaha_pc <= 39) {
                sub.family = TimbreFamily::DrumKit;
                sub.sub_family = "Jazz Drum Kit";
            } else if (yamaha_pc <= 47) {
                sub.family = TimbreFamily::DrumKit;
                sub.sub_family = "Brush Drum Kit";
            } else if (yamaha_pc <= 55) {
                sub.family = isDrumTarget ? TimbreFamily::DrumKit : TimbreFamily::PercussionKit;
                sub.sub_family = "Orchestra / Latin Kit";
            } else if (yamaha_pc >= 112) {
                sub.sub_family = "Ethnic / Oriental Drum Kit";
            } else {
                sub.sub_family = isPercTarget ? "Standard Percussion Kit" : "Pop / Studio Drum Kit";
            }
            if (kw.confidence > 0 && kw.sub.family == sub.family &&
                kw.matched_rule != "keyword:drum-kit" && kw.matched_rule != "keyword:perc") {
                sub.sub_family = kw.sub.sub_family;
            }
            prof.inferred = std::move(sub);
            prof.evidence.verification = VerificationStatus::PrimaryDocVerified;
            prof.confidence = 94;
            prof.rationale = "yamaha-bank:127/0-xg-drum";
            return prof;
        }

        // 1b. Corpus-Observed Genos Revo! Drums (62/100)
        if (yamaha_msb == 62 && yamaha_lsb == 100) {
            TimbreSubFamily sub{};
            sub.family = isPercTarget ? TimbreFamily::PercussionKit : TimbreFamily::DrumKit;
            sub.prefers_dnc = true;
            if (kw.confidence > 0 && kw.sub.family == sub.family &&
                kw.matched_rule != "keyword:drum-kit" && kw.matched_rule != "keyword:perc") {
                sub.sub_family = "Revo! " + kw.sub.sub_family;
            } else if (yamaha_pc >= 32 && yamaha_pc <= 39) {
                sub.sub_family = "Revo! Jazz Drum Kit";
            } else if (yamaha_pc >= 40 && yamaha_pc <= 47) {
                sub.sub_family = "Revo! Brush Drum Kit";
            } else if (yamaha_pc >= 16 && yamaha_pc <= 23) {
                sub.sub_family = "Revo! Rock Drum Kit";
            } else if (yamaha_pc >= 24 && yamaha_pc <= 31) {
                sub.sub_family = "Revo! Electronic Drum Kit";
            } else {
                sub.sub_family = isPercTarget ? "Revo! Percussion Kit" : "Revo! Standard Pop Drum Kit";
            }
            prof.inferred = std::move(sub);
            prof.evidence.verification = VerificationStatus::CorpusObservedUnverified;
            prof.confidence = 90;
            prof.rationale = "yamaha-bank:62/100-revo-drum";
            return prof;
        }

        // 1c. Yamaha SFX / Oriental / Percussion Kits (126/0 or 126/8)
        if (yamaha_msb == 126 && (yamaha_lsb == 0 || yamaha_lsb == 8)) {
            TimbreSubFamily sub{};
            sub.family = TimbreFamily::PercussionKit;
            sub.prefers_dnc = nameDnc || (yamaha_lsb == 8);
            if (kw.confidence > 0 && kw.sub.family == sub.family &&
                kw.matched_rule != "keyword:drum-kit" && kw.matched_rule != "keyword:perc") {
                sub.sub_family = kw.sub.sub_family;
            } else if (yamaha_pc <= 1) {
                sub.sub_family = "SFX Percussion Kit";
            } else if (yamaha_pc >= 16 && yamaha_pc <= 63) {
                sub.sub_family = "Ethnic / Oriental Percussion Kit";
            } else {
                sub.sub_family = "Yamaha Percussion Kit";
            }
            prof.inferred = std::move(sub);
            prof.evidence.verification = (yamaha_lsb == 0) ? VerificationStatus::PrimaryDocVerified
                                                           : VerificationStatus::CorpusObservedUnverified;
            prof.confidence = (yamaha_lsb == 0) ? 92 : 82;
            prof.rationale = (yamaha_lsb == 0) ? "yamaha-bank:126/0-sfx-perc" : "yamaha-bank:126/8-revo-sfx-perc";
            return prof;
        }

        // 1d. Corpus-Observed MegaVoice Guitars (63/120)
        if (yamaha_msb == 63 && yamaha_lsb == 120) {
            TimbreSubFamily sub{};
            sub.prefers_dnc = true;
            const bool kwGuitar = (kw.confidence > 0 && kw.matched_rule != "keyword:guitar-generic" &&
                                   isGuitarTimbreFamily(kw.sub.family));
            if (kwGuitar) {
                sub.family = kw.sub.family;
                sub.sub_family = "MegaVoice " + kw.sub.sub_family;
            } else if (yamaha_pc <= 7) {
                sub.family = TimbreFamily::AcousticGuitar;
                sub.sub_family = "MegaVoice Nylon Acoustic Guitar";
            } else if (yamaha_pc <= 23) {
                sub.family = TimbreFamily::AcousticGuitar;
                sub.sub_family = "MegaVoice Steel Acoustic Guitar";
            } else if (yamaha_pc <= 39) {
                sub.family = TimbreFamily::ElectricGuitar;
                sub.sub_family = "MegaVoice Clean Electric Guitar";
            } else if (yamaha_pc <= 63) {
                sub.family = TimbreFamily::ElectricGuitar;
                sub.sub_family = "MegaVoice Overdrive / Distortion Guitar";
            } else {
                sub.family = TimbreFamily::AcousticGuitar;
                sub.sub_family = "MegaVoice Guitar";
            }
            prof.inferred = std::move(sub);
            prof.evidence.is_catalog_megavoice = true;
            prof.evidence.verification = kwGuitar ? VerificationStatus::SemanticCorroborated
                                                  : VerificationStatus::CorpusObservedUnverified;
            prof.confidence = kwGuitar ? 84 : 78;
            prof.rationale = "yamaha-bank:63/120-megavoice-guitar";
            return prof;
        }

        // 1e. Corpus-Observed MegaVoice Basses (63/60)
        if (yamaha_msb == 63 && yamaha_lsb == 60) {
            TimbreSubFamily sub{};
            sub.prefers_dnc = true;
            const bool kwBass = (kw.confidence > 0 && kw.matched_rule != "keyword:bass-generic" &&
                                 isBassTimbreFamily(kw.sub.family));
            if (kwBass) {
                sub.family = kw.sub.family;
                sub.sub_family = "MegaVoice " + kw.sub.sub_family;
            } else if (yamaha_pc <= 1 || yamaha_pc == 32) {
                sub.family = TimbreFamily::AcousticBass;
                sub.sub_family = "MegaVoice Acoustic Upright Bass";
            } else if (yamaha_pc == 38 || yamaha_pc == 39) {
                sub.family = TimbreFamily::SynthBass;
                sub.sub_family = "MegaVoice Synth Bass";
            } else {
                sub.family = TimbreFamily::ElectricBass;
                sub.sub_family = "MegaVoice Finger Electric Bass";
            }
            prof.inferred = std::move(sub);
            prof.evidence.is_catalog_megavoice = true;
            prof.evidence.verification = kwBass ? VerificationStatus::SemanticCorroborated
                                                : VerificationStatus::CorpusObservedUnverified;
            prof.confidence = kwBass ? 84 : 78;
            prof.rationale = "yamaha-bank:63/60-megavoice-bass";
            return prof;
        }

        // 1f. STRICTLY NON-GM Yamaha Panel / MegaVoice / S.Art / S.Art2 Bank (MSB == 8)
        // HARD PROHIBITION (Phase 7 RC-01): NEVER call classifyGmProgramChange() on MSB=8!
        if (yamaha_msb == 8) {
            const bool isSArt = (yamaha_lsb >= 64);
            const bool isMegaLsb = (yamaha_lsb == 0 || yamaha_lsb == 60);
            if (isDrumTarget || isPercTarget) {
                TimbreSubFamily sub{};
                sub.family = isPercTarget ? TimbreFamily::PercussionKit : TimbreFamily::DrumKit;
                sub.sub_family = (kw.confidence > 0 && kw.sub.family == sub.family)
                                     ? kw.sub.sub_family
                                     : (isPercTarget ? "Percussion Kit" : "Drum Kit");
                sub.prefers_dnc = nameDnc || isSArt;
                prof.inferred = std::move(sub);
                prof.evidence.verification = VerificationStatus::SemanticCorroborated;
                prof.confidence = 80;
                prof.rationale = "yamaha-bank:8-drum-role-guard";
                return prof;
            }

            if (kw.confidence > 0 && kw.sub.family != TimbreFamily::Unknown) {
                TimbreSubFamily sub = kw.sub;
                sub.prefers_dnc = sub.prefers_dnc || isSArt || isMegaLsb || nameDnc;
                prof.inferred = std::move(sub);
                prof.evidence.is_fx_only_track = kw.is_fx_candidate;
                prof.evidence.is_catalog_megavoice = isMegaLsb;
                prof.evidence.is_catalog_sart = isSArt;

                // Signal contradiction check (e.g. Bass keyword on high poly chord track).
                const bool kwIsBass = isBassTimbreFamily(prof.inferred.family);
                const bool sigContradictsBass =
                    kwIsBass && (korg_ch >= kAcc1Ch) && (sig.note_count > 0) &&
                    (sig.max_polyphony >= 3u && sig.pitch_median >= 48u);
                const bool sigContradictsNonBass =
                    !kwIsBass && (korg_ch == kBassCh) && (sig.note_count > 0) &&
                    (sig.max_polyphony <= 1u && sig.pitch_median <= 48u);
                if (sigContradictsBass || sigContradictsNonBass) {
                    prof.evidence.signal_conflict = true;
                    prof.evidence.verification = VerificationStatus::UnknownUnverified;
                    prof.evidence.conflict_detail = "MSB=8 track name contradicts MIDI signal register/polyphony";
                    prof.confidence = 30;
                    prof.rationale = "yamaha-bank:8-non-gm-signal-conflict";
                    return prof;
                }

                prof.evidence.verification = VerificationStatus::SemanticCorroborated;
                // Hard ceiling for semantic inference (NEVER >= 85, NEVER ExactCatalog!).
                prof.confidence = std::min<uint8_t>(kw.confidence, uint8_t{84});
                prof.rationale = isSArt ? "yamaha-bank:8-sart-semantic"
                                        : (isMegaLsb ? "yamaha-bank:8-megavoice-semantic"
                                                     : "yamaha-bank:8-panel-semantic");
                return prof;
            }

            if (korg_ch == kBassCh || role == uasf::TrackRole::Bass) {
                prof.inferred = {TimbreFamily::ElectricBass, "Finger Electric Bass", isSArt || isMegaLsb || nameDnc};
                prof.evidence.verification = VerificationStatus::SemanticCorroborated;
                prof.confidence = 78;
                prof.rationale = "yamaha-bank:8-panel-bass-role";
                return prof;
            }

            // Unverified MSB=8 with generic/empty track name MUST NOT guess GM PC!
            // Fail closed as UnknownUnverified (confidence <= 34, NEVER auto-selected!).
            prof.inferred = {TimbreFamily::Unknown, "Unverified Yamaha MSB=8 Voice", isSArt || isMegaLsb || nameDnc};
            prof.evidence.verification = VerificationStatus::UnknownUnverified;
            prof.confidence = 0;
            prof.rationale = "yamaha-bank:8-non-gm-unverified";
            return prof;
        }

        // 1g. Semi-GM Genos Panel Bank (MSB == 104: partially GM-like, NOT guaranteed 1:1!)
        // Verified non-GM exceptions (e.g. 104/19/5 CFX BalladMix1) already resolved in 1.0 above.
        if (yamaha_msb == 104) {
            if (isDrumTarget || isPercTarget) {
                TimbreSubFamily sub{};
                sub.family = isPercTarget ? TimbreFamily::PercussionKit : TimbreFamily::DrumKit;
                sub.sub_family = (kw.confidence > 0 && kw.sub.family == sub.family)
                                     ? kw.sub.sub_family
                                     : (isPercTarget ? "Percussion Kit" : "Drum Kit");
                sub.prefers_dnc = nameDnc;
                prof.inferred = std::move(sub);
                prof.evidence.verification = VerificationStatus::SemanticCorroborated;
                prof.confidence = 80;
                prof.rationale = "yamaha-bank:104-drum-role-guard";
                return prof;
            }

            // Track name takes precedence over unverified MSB=104 GM PC heuristic!
            if (kw.confidence > 0 && kw.sub.family != TimbreFamily::Unknown) {
                prof.inferred = kw.sub;
                prof.evidence.verification = VerificationStatus::SemanticCorroborated;
                prof.confidence = std::min<uint8_t>(kw.confidence, uint8_t{84});
                prof.rationale = "yamaha-bank:104-name-semantic";
                return prof;
            }

            // Generic/empty track name on MSB=104: weak approximate GM PC hint ONLY
            // (CorpusObservedUnverified -> MatchClass::ApproximateSameFamily <= 71, NEVER ExactCatalog!).
            TimbreSubFamily gm = timbre_detail::classifyGmProgramChange(yamaha_pc);
            if (gm.family != TimbreFamily::Unknown) {
                gm.prefers_dnc = nameDnc;
                prof.inferred = std::move(gm);
                prof.evidence.verification = VerificationStatus::CorpusObservedUnverified;
                prof.confidence = 70;
                prof.rationale = "yamaha-bank:104-weak-gm-hint";
                return prof;
            }
        }

        // 1h. Official GM / XG Normal Bank (MSB == 0)
        if (yamaha_msb == 0) {
            if (isDrumTarget || isPercTarget) {
                TimbreSubFamily sub{};
                sub.family = isPercTarget ? TimbreFamily::PercussionKit : TimbreFamily::DrumKit;
                sub.sub_family = (kw.confidence > 0 && kw.sub.family == sub.family)
                                     ? kw.sub.sub_family
                                     : (isPercTarget ? "Percussion Kit" : "Drum Kit");
                sub.prefers_dnc = nameDnc;
                prof.inferred = std::move(sub);
                prof.evidence.verification = VerificationStatus::SemanticCorroborated;
                prof.confidence = 80;
                prof.rationale = "drum-role-guard";
                return prof;
            }

            TimbreSubFamily gm = timbre_detail::classifyGmProgramChange(yamaha_pc);
            gm.prefers_dnc = nameDnc;

            if (gm.family != TimbreFamily::Unknown) {
                // Canonical GM1/XG bell-attack synth pad rule: PC 88 (New Age / Fantasia),
                // PC 98 (Crystal), and PC 100 (Brightness) with a MalletPerc track name
                // (e.g. "BellMel", "Bell", "Chime", "CrystalBell") corroborate SynthPad
                // instead of triggering ForbiddenCrossFamily.
                if (isGmBellAttackPadProgram(yamaha_pc) &&
                    kw.confidence > 0 && kw.sub.family == TimbreFamily::MalletPerc) {
                    gm.family = TimbreFamily::SynthPad;
                    gm.sub_family = (yamaha_pc == 98) ? "Bell / Crystal Pad" : "Bell / New Age Pad";
                    prof.inferred = std::move(gm);
                    prof.evidence.signal_conflict = false;
                    prof.evidence.verification = VerificationStatus::PrimaryDocVerified;
                    prof.confidence = 90;
                    prof.rationale = "yamaha-bank:0-gm-bell-attack-pad";
                    return prof;
                }
                // Conflict check: explicit non-generic track name contradicting GM/XG family!
                if (kw.confidence > 0 && kw.sub.family != TimbreFamily::Unknown &&
                    evaluateFamilyCompatibility(gm.family, kw.sub.family) == FamilyCompatibility::ForbiddenCrossFamily) {
                    prof.inferred = kw.sub;
                    prof.evidence.signal_conflict = true;
                    prof.evidence.verification = VerificationStatus::UnknownUnverified;
                    prof.evidence.conflict_detail = std::string("GM PC family ") + timbreFamilyName(gm.family) +
                                                    " contradicts track name " + timbreFamilyName(kw.sub.family);
                    prof.confidence = 32;
                    prof.rationale = "yamaha-bank:0-gm-name-conflict";
                    return prof;
                }
                if (kw.confidence > 0 && kw.sub.family == gm.family &&
                    !timbre_detail::isGenericKeywordRule(kw.matched_rule)) {
                    gm.sub_family = kw.sub.sub_family;
                }
                prof.inferred = std::move(gm);
                prof.evidence.verification = VerificationStatus::PrimaryDocVerified;
                prof.confidence = 92;
                prof.rationale = "yamaha-bank:0-gm-xg";
                return prof;
            }
            if (yamaha_pc >= 120 && kw.confidence == 0) {
                prof.inferred = {TimbreFamily::Unknown, "Sound Effect", false};
                prof.evidence.verification = VerificationStatus::UnknownUnverified;
                prof.confidence = 0;
                prof.rationale = "yamaha-bank:0-gm-sfx-unsupported";
                return prof;
            }
        }
    } else if (validPc && yamaha_msb < 0 && !isDrumTarget && !isPercTarget) {
        // Program Change only (no Bank Select CC0/CC32): treat as GM PC with moderate confidence
        // unless explicit keywords give stronger evidence.
        TimbreSubFamily gm = timbre_detail::classifyGmProgramChange(yamaha_pc);
        if (kw.confidence >= 80) {
            prof.inferred = kw.sub;
            prof.evidence.verification = VerificationStatus::SemanticCorroborated;
            prof.confidence = std::min<uint8_t>(kw.confidence, uint8_t{84});
            prof.rationale = kw.matched_rule;
            return prof;
        }
        if (gm.family != TimbreFamily::Unknown) {
            gm.prefers_dnc = nameDnc;
            prof.inferred = std::move(gm);
            prof.evidence.verification = VerificationStatus::CorpusObservedUnverified;
            prof.confidence = 78;
            prof.rationale = "gm-pc-only";
            return prof;
        }
    }

    // ── Signal 2: Safe Token/Word-Boundary Keyword Matcher ──
    if (kw.confidence > 0 && kw.sub.family != TimbreFamily::Unknown) {
        prof.inferred = kw.sub;
        prof.evidence.verification = VerificationStatus::SemanticCorroborated;
        prof.confidence = std::min<uint8_t>(kw.confidence, uint8_t{84});
        prof.rationale = kw.matched_rule;

        // BUG-P6-01 fail-closed guard: when an explicit private/expansion bank fell through Signal 1
        // (e.g., unknown MSB=63 non-MegaVoice LSB, or private MSB>=112 non-drum/non-GM2), do NOT
        // blindly auto-match a misleading track-name keyword when MIDI signal content contradicts it
        // (or when a private bank carries an SFX-range program >= 120).
        const bool isPrivateFallbackBank =
            (yamaha_msb >= 0) &&
            !(yamaha_msb == 0 || yamaha_msb == 8 || yamaha_msb == 104 ||
              yamaha_msb == 120 || yamaha_msb == 121 || yamaha_msb == 126 || yamaha_msb == 127 ||
              (yamaha_msb == 62 && yamaha_lsb == 100) ||
              (yamaha_msb == 63 && (yamaha_lsb == 60 || yamaha_lsb == 120)));
        if (isPrivateFallbackBank) {
            const bool kwIsBass = isBassTimbreFamily(kw.sub.family);
            const bool sigContradictsBassKw =
                kwIsBass && (korg_ch >= kAcc1Ch) && (sig.note_count > 0) &&
                (sig.max_polyphony >= 3u && sig.pitch_median >= 48u);
            const bool sigContradictsNonBassKw =
                !kwIsBass && (korg_ch == kBassCh) && (sig.note_count > 0) &&
                (sig.max_polyphony <= 1u && sig.pitch_median <= 48u);
            const bool privateSfxProgram =
                (yamaha_msb >= 112 && yamaha_pc >= 120);
            if (sigContradictsBassKw || sigContradictsNonBassKw || privateSfxProgram) {
                prof.evidence.signal_conflict = true;
                prof.evidence.verification = VerificationStatus::UnknownUnverified;
                prof.confidence = std::min<uint8_t>(prof.confidence, uint8_t{34});
                prof.rationale += "+private-bank-signal-conflict";
            }
        }
        return prof;
    }

    // ── Signal 3: Musical Signal Disambiguator + Role Fallback ──
    if (isDrumTarget) {
        prof.inferred = {TimbreFamily::DrumKit, "Drum Kit", nameDnc};
        prof.evidence.verification = VerificationStatus::CorpusObservedUnverified;
        prof.confidence = 70;
        prof.rationale = "role:drum";
        return prof;
    }
    if (isPercTarget) {
        prof.inferred = {TimbreFamily::PercussionKit, "Percussion Kit", nameDnc};
        prof.evidence.verification = VerificationStatus::CorpusObservedUnverified;
        prof.confidence = 70;
        prof.rationale = "role:percussion";
        return prof;
    }
    if (korg_ch == kBassCh || role == uasf::TrackRole::Bass) {
        prof.inferred = {TimbreFamily::ElectricBass, "Electric Bass", nameDnc};
        prof.evidence.verification = VerificationStatus::CorpusObservedUnverified;
        prof.confidence = 72;
        prof.rationale = "role:bass";
        return prof;
    }

    // An explicit non-standard vendor-private bank MSB that went unrecognized by Signal-1
    // AND had no Signal-2 keyword match must fail closed (confidence <= 34) instead of
    // auto-selecting Piano/Strings/Pad purely from polyphony heuristics.
    const bool isRecognizedBankMsb =
        (yamaha_msb == 0 || yamaha_msb == 104 ||
         yamaha_msb == 120 || yamaha_msb == 121 || yamaha_msb == 126 || yamaha_msb == 127 ||
         (yamaha_msb == 62 && yamaha_lsb == 100) ||
         (yamaha_msb == 63 && (yamaha_lsb == 60 || yamaha_lsb == 120)));
    const bool unrecognizedPrivateBank = (yamaha_msb >= 0 && !isRecognizedBankMsb);
    auto capPrivateBank = [&](TrackTimbreProfile& p) noexcept {
        if (unrecognizedPrivateBank) {
            p.evidence.verification = VerificationStatus::UnknownUnverified;
            p.confidence = std::min<uint8_t>(p.confidence, uint8_t{34});
            p.rationale += "+private-bank-cap";
        } else {
            p.evidence.verification = VerificationStatus::CorpusObservedUnverified;
        }
    };

    if (sig.note_count > 0) {
        if (sig.max_polyphony <= 1 && sig.pitch_median <= 48) {
            prof.inferred = {TimbreFamily::ElectricBass, "Signal-Inferred Bass", nameDnc};
            prof.confidence = 68;
            prof.rationale = "signal:mono-low-bass";
            capPrivateBank(prof);
            return prof;
        }
        if (sig.max_polyphony >= 3 && sig.mean_duration_beats >= 1.8) {
            if (role == uasf::TrackRole::Pad) {
                prof.inferred = {TimbreFamily::SynthPad, "Signal-Inferred Warm Pad", nameDnc};
                prof.confidence = 70;
                prof.rationale = "signal:sustained-pad";
            } else {
                prof.inferred = {TimbreFamily::Strings, "Signal-Inferred Sustained Strings", nameDnc};
                prof.confidence = 65;
                prof.rationale = "signal:sustained-strings";
            }
            capPrivateBank(prof);
            return prof;
        }
        if (sig.max_polyphony >= 3 && sig.mean_duration_beats < 0.75) {
            if (sig.has_strum_offsets) {
                prof.inferred = {TimbreFamily::AcousticGuitar, "Signal-Inferred Strummed Guitar", nameDnc};
                prof.confidence = 68;
                prof.rationale = "signal:strummed-guitar";
            } else {
                prof.inferred = {TimbreFamily::Piano, "Signal-Inferred Chord Piano", nameDnc};
                prof.confidence = 64;
                prof.rationale = "signal:staccato-poly-piano";
            }
            capPrivateBank(prof);
            return prof;
        }
        if (sig.max_polyphony >= 3) {
            if (sig.has_strum_offsets) {
                prof.inferred = {TimbreFamily::AcousticGuitar, "Signal-Inferred Acoustic Guitar", nameDnc};
                prof.confidence = 64;
                prof.rationale = "signal:mid-strum-guitar";
            } else {
                prof.inferred = {TimbreFamily::Piano, "Signal-Inferred Polyphonic Piano", nameDnc};
                prof.confidence = 60;
                prof.rationale = "signal:poly-piano";
            }
            capPrivateBank(prof);
            return prof;
        }
    }

    if (role == uasf::TrackRole::Pad) {
        prof.inferred = {TimbreFamily::SynthPad, "Role-Inferred Pad", nameDnc};
        prof.confidence = 58;
        prof.rationale = "role:pad";
        capPrivateBank(prof);
        return prof;
    }

    prof.inferred = {TimbreFamily::Unknown, "Unidentified", false};
    prof.confidence = 0;
    prof.rationale = "unidentified";
    return prof;
}

// P7.1-M3 (second line, guarded): Same-Tuple Voice Identity Propagation. A melodic channel that carries NO explicit
// name anywhere in the style (generic in every section) and whose own evidence is unverified (< 40) may adopt the
// identity of a verified donor channel with the EXACT same dominant-and-only (msb, lsb, pc) tuple in the same style.
// Abstains (and reports tuple_label_conflict) when donors disagree; never overrides an explicit label; never touches
// FX/trigger, drum/percussion, bass-vs-non-bass or key-switch-register recipients. The result is tagged
// SemanticCorroborated with confidence strictly below the donor and <= 78 (never ExactCatalog).
struct TupleIdentityDiag {
    std::string code;                       // "same_tuple_propagated" | "tuple_label_conflict"
    std::tuple<int, int, int> tuple{-1, -1, -1};
    uint8_t recipient_src_ch = 255;
    std::vector<uint8_t> donor_src_chs;
};

inline std::vector<TupleIdentityDiag> propagateSameTupleIdentity(
    std::vector<TrackTimbreProfile>& profiles,
    const std::map<uint8_t, bool>& has_explicit_name) {
    std::vector<TupleIdentityDiag> diags;
    auto validTuple = [](const TrackTimbreProfile& p) {
        return p.yamaha_msb >= 0 && p.yamaha_msb <= 127 && p.yamaha_lsb >= 0 && p.yamaha_lsb <= 127 &&
               p.yamaha_pc >= 0 && p.yamaha_pc <= 127;
    };
    // Dominant AND only tuple: every recorded element voice equals the profile tuple (no mid-stream change).
    auto onlyTuple = [&](const TrackTimbreProfile& p) {
        const auto t = std::make_tuple(p.yamaha_msb, p.yamaha_lsb, p.yamaha_pc);
        for (const auto& [sec, v] : p.element_yamaha_voices) { (void)sec; if (v != t) return false; }
        return true;
    };
    auto bassLike = [](const TrackTimbreProfile& p) { return p.max_polyphony <= 1 && p.pitch_median <= 48; };
    auto isDonor = [&](const TrackTimbreProfile& d) {
        return validTuple(d) && onlyTuple(d) && d.evidence.verification == VerificationStatus::SemanticCorroborated &&
               d.evidence.catalog_family == TimbreFamily::Unknown && d.confidence >= 72 && !d.evidence.signal_conflict &&
               !d.evidence.is_fx_only_track && d.inferred.family != TimbreFamily::Unknown &&
               d.korg_ch != kDrumCh && d.korg_ch != kPercCh;
    };
    // Donors are snapshotted first so propagation never chains (a propagated profile is never a donor).
    const std::vector<TrackTimbreProfile> snapshot = profiles;
    for (auto& r : profiles) {
        const auto ne = has_explicit_name.find(r.src_ch);
        if (ne == has_explicit_name.end() || ne->second) continue;                       // explicit label: never override
        if (r.confidence >= 40 || r.evidence.signal_conflict || r.evidence.is_fx_only_track) continue;
        if (r.rationale.find("unverified") == std::string::npos) continue;
        if (!validTuple(r) || !onlyTuple(r) || r.note_count == 0) continue;
        if (r.korg_ch == kDrumCh || r.korg_ch == kPercCh) continue;
        if (r.pitch_median > 100 && r.max_polyphony <= 1 && r.mean_duration_beats < 0.5) continue;  // key-switch/FX register
        std::vector<const TrackTimbreProfile*> donors;
        for (const auto& d : snapshot) {
            if (d.src_ch == r.src_ch) continue;
            if (d.yamaha_msb == r.yamaha_msb && d.yamaha_lsb == r.yamaha_lsb && d.yamaha_pc == r.yamaha_pc && isDonor(d))
                donors.push_back(&d);
        }
        if (donors.empty()) continue;
        TupleIdentityDiag diag;
        diag.tuple = {r.yamaha_msb, r.yamaha_lsb, r.yamaha_pc};
        diag.recipient_src_ch = r.src_ch;
        for (const auto* d : donors) diag.donor_src_chs.push_back(d->src_ch);
        bool conflict = false;
        for (const auto* d : donors) if (d->inferred.family != donors.front()->inferred.family) conflict = true;
        if (conflict) { diag.code = "tuple_label_conflict"; diags.push_back(std::move(diag)); continue; }
        const TrackTimbreProfile* bestp = donors.front();   // highest confidence, then lowest src_ch: order independent
        for (const auto* d : donors)
            if (d->confidence > bestp->confidence || (d->confidence == bestp->confidence && d->src_ch < bestp->src_ch)) bestp = d;
        const TrackTimbreProfile& best = *bestp;
        if (bassLike(r) != bassLike(best)) continue;
        r.inferred = best.inferred;
        r.evidence.verification = VerificationStatus::SemanticCorroborated;
        r.evidence.signal_family = best.evidence.signal_family;
        r.evidence.propagated_from_src = best.src_ch;
        r.confidence = static_cast<uint8_t>(std::min<int>(78, int{best.confidence} - 6));
        r.rationale = "same-tuple-propagated:src" + std::to_string(best.src_ch);
        diag.code = "same_tuple_propagated";
        diags.push_back(std::move(diag));
    }
    return diags;
}

// Profiles every exported/present source channel across a full UASF StyleDefinition,
// aggregating note spans across sections and preserving per-section voice changes
// inside TrackTimbreProfile::element_yamaha_voices.
inline std::vector<TrackTimbreProfile> profileStyleTracks(
    const uasf::StyleDefinition& style,
    const std::map<uint8_t, uint8_t>& route = {}) {
    struct Accum {
        uint8_t src_ch = 0;
        uint8_t korg_ch = 0xFF;
        std::string name;
        uasf::TrackRole role = uasf::TrackRole::Accompaniment;
        int dominant_msb = -1;
        int dominant_lsb = -1;
        int dominant_pc  = -1;
        std::map<std::tuple<int, int, int>, uint32_t> voice_freq;
        std::map<uasf::SectionType, std::tuple<int, int, int>> element_voices;
        std::vector<NoteSpan> notes;
        uint64_t total_bars = 0;
        uint32_t ppqn = 480;
        uint64_t bar_ticks = 1920;
        bool has_explicit_name = false;
    };

    const uint32_t tempo_mpqn = style.tempo_bpm
                                    ? static_cast<uint32_t>(std::max<uint64_t>(
                                          1u, (60'000'000ULL + uint64_t{style.tempo_bpm} / 2u) / uint64_t{style.tempo_bpm}))
                                    : 500000u;

    std::map<uint8_t, Accum> by_src;
    for (const auto& sec : style.sections) {
        const uint32_t ppqn = sec.resolution ? sec.resolution : (style.resolution ? style.resolution : 480u);
        const uint64_t num  = sec.beats_per_bar ? uint64_t{sec.beats_per_bar} : 4u;
        const uint64_t den  = sec.beat_note ? uint64_t{sec.beat_note} : 4u;
        const uint64_t bar_ticks64 = std::max<uint64_t>(1u, (uint64_t{ppqn} * 4u * num) / den);
        const uint64_t sec_bars64  = std::max<uint64_t>(1u, uint64_t{sec.bars});
        const uint64_t sec_end64   = (sec_bars64 > uint64_t{UINT32_MAX} / bar_ticks64)
                                         ? uint64_t{UINT32_MAX}
                                         : (sec_bars64 * bar_ticks64);

        for (const auto& tr : sec.tracks) {
            const uint8_t src_ch = tr.midi_channel;
            auto rit = route.find(src_ch);
            const uint8_t routed = (rit != route.end())
                                       ? rit->second
                                       : ((tr.articulation.has_casm_meta && tr.articulation.dest_channel <= 15)
                                              ? tr.articulation.dest_channel
                                              : src_ch);
            const uint8_t kch = korgChannelFor(routed);

            const auto spans = extractNoteSpansFromEvents(tr.events, static_cast<uint32_t>(sec_end64));
            auto [it, fresh] = by_src.try_emplace(src_ch);
            Accum& acc = it->second;
            if (!isGenericYamahaTrackName(tr.name)) acc.has_explicit_name = true;
            if (fresh) {
                acc.src_ch = src_ch;
                acc.korg_ch = kch;
                acc.name = tr.name;
                acc.role = tr.role;
                acc.ppqn = ppqn;
                acc.bar_ticks = bar_ticks64;
            } else if ((acc.name.empty() && !tr.name.empty()) ||
                       // P7.1-M3: a synthesized generic latch ("Channel 5") never locks out an explicit CASM name
                       // ("Str") carried by a note-bearing section of the same channel.
                       (!spans.empty() && isGenericYamahaTrackName(acc.name) && !isGenericYamahaTrackName(tr.name))) {
                acc.name = tr.name;
            }

            const auto voice = extractSectionYamahaVoice(tr.events);
            auto [msb, lsb, pc] = voice;
            if (pc < 0) {
                if (const auto xgit = style.xg_sysex.parts.find(src_ch); xgit != style.xg_sysex.parts.end()) {
                    const auto& xp = xgit->second;
                    if (msb < 0 && xp.bank_msb.has_value()) msb = static_cast<int>(*xp.bank_msb);
                    if (lsb < 0 && xp.bank_lsb.has_value()) lsb = static_cast<int>(*xp.bank_lsb);
                    if (xp.program.has_value()) pc = static_cast<int>(*xp.program);
                }
            }
            const auto eff_voice = std::make_tuple(msb, lsb, pc);
            if (msb >= 0 || lsb >= 0 || pc >= 0) {
                acc.element_voices[sec.type] = eff_voice;
                if (pc >= 0) {
                    acc.voice_freq[eff_voice]++;
                    if (acc.dominant_pc < 0) {
                        acc.dominant_msb = msb;
                        acc.dominant_lsb = lsb;
                        acc.dominant_pc  = pc;
                    }
                }
            }

            const uint64_t offset64 = (acc.bar_ticks > 0 && acc.total_bars > UINT64_MAX / acc.bar_ticks)
                                          ? UINT64_MAX
                                          : (acc.total_bars * acc.bar_ticks);
            for (auto ns : spans) {
                const uint64_t on64  = (offset64 >= uint64_t{UINT32_MAX} - ns.on_tick)
                                           ? uint64_t{UINT32_MAX}
                                           : (offset64 + uint64_t{ns.on_tick});
                const uint64_t off64 = (offset64 >= uint64_t{UINT32_MAX} - ns.off_tick)
                                           ? uint64_t{UINT32_MAX}
                                           : (offset64 + uint64_t{ns.off_tick});
                ns.on_tick  = static_cast<uint32_t>(on64);
                ns.off_tick = static_cast<uint32_t>(off64);
                acc.notes.push_back(ns);
            }
            if (acc.total_bars <= UINT64_MAX - sec_bars64) {
                acc.total_bars += sec_bars64;
            } else {
                acc.total_bars = UINT64_MAX;
            }
        }
    }

    std::vector<TrackTimbreProfile> result;
    std::map<uint8_t, bool> explicit_name;
    result.reserve(by_src.size());
    for (const auto& [src_ch, acc] : by_src) {
        explicit_name[src_ch] = acc.has_explicit_name;
        // Choose most frequent voice across sections (Main1..4 preferred on tie via section order).
        int best_msb = acc.dominant_msb;
        int best_lsb = acc.dominant_lsb;
        int best_pc  = acc.dominant_pc;
        uint32_t best_count = 0;
        for (const auto& [voice, count] : acc.voice_freq) {
            if (count > best_count) {
                best_count = count;
                std::tie(best_msb, best_lsb, best_pc) = voice;
            }
        }
        TimbreProfileOptions topt{};
        topt.ppqn       = acc.ppqn;
        topt.tempo_mpqn = tempo_mpqn;
        topt.bar_ticks  = static_cast<uint32_t>(std::min<uint64_t>(acc.bar_ticks, UINT32_MAX));
        topt.bars       = static_cast<uint32_t>(std::min<uint64_t>(acc.total_bars, UINT32_MAX));

        result.push_back(profileTrackTimbre(
            best_msb, best_lsb, best_pc,
            acc.name, acc.role, acc.notes,
            acc.element_voices,
            src_ch, acc.korg_ch, topt));
    }
    propagateSameTupleIdentity(result, explicit_name);
    return result;
}

} // namespace ai_arranger::exporters::korg::quality

#endif // AI_ARRANGER_EXPORTERS_KORG_TIMBRE_PROFILER_H
