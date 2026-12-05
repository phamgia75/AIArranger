#ifndef AI_ARRANGER_UASF_TYPES_H
#define AI_ARRANGER_UASF_TYPES_H

#include <cstdint>
#include <map>
#include <utility>
#include <string>
#include <vector>
#include <optional>
#include <variant>

namespace ai_arranger::uasf {

// ── MIDI Event Types ─────────────────────────────────────────────────

enum class MidiEventType : uint8_t {
    NoteOff          = 0x80,
    NoteOn           = 0x90,
    PolyPressure     = 0xA0,
    ControlChange    = 0xB0,
    ProgramChange    = 0xC0,
    ChannelPressure  = 0xD0,
    PitchBend        = 0xE0,
    // System Real-Time (1 byte, `channel` ignored). Output only, never in a style.
    TimingClock      = 0xF8,
    Start            = 0xFA,
    Stop             = 0xFC,
};

struct MidiEvent {
    MidiEventType type;
    uint8_t channel;
    uint8_t data1;
    uint8_t data2;
    uint64_t tick;       // Absolute tick position (0-based)
};

// ── Section Types ────────────────────────────────────────────────────

enum class SectionType : uint8_t {
    Intro1, Intro2, Intro3,
    Main1, Main2, Main3, Main4,
    Fill1, Fill2, Fill3, Fill4,
    Ending1, Ending2, Ending3,
    Break,
};

// ── Track Roles ──────────────────────────────────────────────────────

enum class TrackRole : uint8_t {
    Accompaniment,
    Chord,
    Bass,
    Drum,
    Percussion,
    Phrase1, Phrase2,
    Pad,
    Melody,
    Articulation,
};

// ── Articulation / Fidelity (ADR-013) ────────────────────────────────

enum class FidelityRequirement : uint8_t {
    Low,       // GM fallback acceptable
    Medium,    // SoundFont / AUv3 preferred
    High,      // External device or premium library required
};

enum class ArticulationProfile : uint8_t {
    Generic,
    Staccato,
    Legato,
    Mute,
    Slap,
    HammerOn,      // Guitar-specific
    PullOff,       // Guitar-specific
    MegaLike,      // Yamaha MegaVoice-style
    Tremolo,
    Trill,
    Custom,
};

// Model types hold std::string/std::vector, so `T x;` is default-initialization:
// every scalar member needs an initializer or it is indeterminate (the serializer
// used to read garbage bools here). Defaults equal value-initialization (zero /
// false / first enumerator) and are pinned by test_uasf_deterministic_init.

struct PlaybackRecommendation {
    bool external_yamaha = false;
    bool external_midi = false;
    bool premium_library = false;
    bool user_soundfont = false;
    bool degradation_allowed = false;   // GM fallback only with warning
};

struct CasmZoneParams {
    uint8_t ntr = 0;
    uint8_t ntt = 0;
    bool    ntt_bass = false;
    uint8_t high_key = 11;
    uint8_t note_low = 0;
    uint8_t note_high = 127;
    uint8_t rtr = 0;
};

struct ArticulationMetadata {
    ArticulationProfile profile = ArticulationProfile::Generic;
    FidelityRequirement fidelity = FidelityRequirement::Low;
    PlaybackRecommendation recommended;
    uint8_t ntr = 0;             // Note Transposition Rule (0=Root,1=Fifth,2=Chord,3=Bass,6=Fixed)
    uint8_t ntt = 0;             // Note Transposition Table (from CASM)
    // Register limits applied after NTR/NTT (CASM Ctb2; defaults = no effect):
    uint8_t high_key = 11;       // 0-11: chord roots above this pitch class play an octave down
    uint8_t note_low = 0;        // octave-fold notes below this MIDI note up
    uint8_t note_high = 127;     // octave-fold notes above this MIDI note down
    bool hasRegisterLimits() const noexcept { return high_key != 11 || note_low != 0 || note_high != 127; }
    // What the UASF 'TRNS' block may hold (writer and reader share this rule).
    static bool registerLimitsValid(uint8_t hk, uint8_t lo, uint8_t hi) noexcept {
        return hk <= 11 && hi <= 127 && lo <= hi && hi - lo >= 11;
    }
    // Extended per-track CASM metadata persisted in additive UASF extension 'CASM' (v1.2).
    // Absent in v1.0/v1.1 files (has_casm_meta == false -> zero 'CASM' bytes written).
    bool           has_casm_meta = false;
    bool           ntt_bass = false;
    uint8_t        rtr = 0;
    uint8_t        source_chord_root = 0;
    uint8_t        source_chord_type = 0;
    uint16_t       note_mute_mask = 0x0FFF;
    uint64_t       chord_mute_mask = 0x3FFFFFFFFull;
    uint8_t        zone_low = 0;
    uint8_t        zone_high = 127;
    uint8_t        dest_channel = 0xFF;     // 0..15 or 0xFF = unset
    uint8_t        casm_editable = 0;
    CasmZoneParams low_zone{};
    CasmZoneParams high_zone{};
    bool hasCasmMetadata() const noexcept { return has_casm_meta; }
    std::string vendor;
    std::string vendor_articulation;
    bool has_keyswitch = false;
    uint8_t keyswitch_note = 0;
    std::vector<uint8_t> velocity_map;
};

// ── Track Definition ─────────────────────────────────────────────────

struct TrackDefinition {
    std::string name;
    uint8_t midi_channel = 0;
    TrackRole role = TrackRole::Accompaniment;
    bool is_drum = false;
    ArticulationMetadata articulation;
    std::vector<MidiEvent> events;
};

// ── Section Definition ───────────────────────────────────────────────

struct SectionDefinition {
    SectionType type = SectionType::Intro1;
    std::string name;
    uint32_t bars = 0;            // 0 = unset (validator error)
    uint32_t resolution = 0;      // ticks per quarter note; 0 = unset
    uint32_t beats_per_bar = 0;
    uint32_t beat_note = 0;       // denominator (4 = quarter note)
    std::vector<TrackDefinition> tracks;
    // The name is stored in UASF ('SNAM') when keep_name is true: set by SFF1/SFF2 imports
    // for named Yamaha sections, by Studio renames/new elements, and on names read from 'SNAM'.
    // Manually built styles with keep_name=false and legacy v1.0/v1.1 files without 'SNAM' remain unchanged.
    bool keep_name = false;
    // Per-section FF 51 Set Tempo changes as (section-relative source tick, microseconds/quarter).
    // Empty for single-tempo sections (zero impact on UASF serialization).
    std::vector<std::pair<uint32_t, uint32_t>> tempos;
};

// ── Style Definition ─────────────────────────────────────────────────

// Accepted style tempo (whole BPM), the same range the session layer persists.
inline constexpr uint32_t kMinTempoBpm = 20;
inline constexpr uint32_t kMaxTempoBpm = 400;
inline constexpr uint32_t kDefaultTempoBpm = 120;   // a style with no tempo

// ── Korg Pa5X Style SMF export settings (extension 'KEXP') ───────────
// Export-only data: the player never reads it. User-supplied Pa5X sounds (bank MSB/LSB + program, never inferred)
// and the part each source channel plays (the CASM route), so a Style keeps them through Save UASF and undo.

struct KorgSound { uint8_t msb = 0, lsb = 0, pc = 0; };
inline bool operator==(const KorgSound& a, const KorgSound& b) { return a.msb == b.msb && a.lsb == b.lsb && a.pc == b.pc; }
inline bool operator!=(const KorgSound& a, const KorgSound& b) { return !(a == b); }

struct KorgExportSettings {
    std::map<uint8_t, uint8_t> route;                    // source channel -> part channel it plays (0-15)
    std::map<uint8_t, KorgSound> sounds;                 // Korg track channel (8-15) -> sound in every element
    std::map<std::pair<SectionType, uint8_t>, KorgSound> element_sounds;   // (element, Korg channel) -> that element's sound
    bool empty() const { return route.empty() && sounds.empty() && element_sounds.empty(); }
};

// ── XG SysEx Mix / Effect / Part-Mode Metadata (extension 'XGSX') ────
// Additive style-level metadata captured from Yamaha XG / GM / GS SysEx during
// SFF1/SFF2 import so exporters (e.g. genos_to_korg) can consume mix defaults,
// drum part modes, master/effect types, and MegaVoice/Revo! hints. Absent
// (empty) in legacy files and styles without SysEx (zero 'XGSX' bytes written).

struct XgPartMetadata {
    std::optional<uint8_t> bank_msb;             // 0..127
    std::optional<uint8_t> bank_lsb;             // 0..127
    std::optional<uint8_t> program;              // 0..127
    std::optional<uint8_t> part_mode;            // 0=Normal, 1=Drum, 2..5=DrumS1..S4
    std::optional<uint8_t> volume;               // 0..127
    std::optional<uint8_t> pan;                  // 0..127 (64=C)
    std::optional<uint8_t> dry_level;            // 0..127
    std::optional<uint8_t> chorus_send;          // 0..127
    std::optional<uint8_t> reverb_send;          // 0..127
    std::optional<uint8_t> variation_send;       // 0..127
    std::optional<int8_t>  filter_cutoff_offset; // -64..+63
    std::optional<int8_t>  filter_res_offset;    // -64..+63
    std::optional<int8_t>  eq_low_gain_db;       // -12..+12
    std::optional<int8_t>  eq_mid_gain_db;       // -12..+12
    std::optional<int8_t>  eq_high_gain_db;      // -12..+12
    bool                   megavoice_hint = false;
    bool                   revo_drum_hint = false;

    bool isDrumMode() const noexcept {
        return part_mode.has_value() && *part_mode >= 1u && *part_mode <= 5u;
    }
};

struct XgDrumOverrideMetadata {
    uint8_t                drum_setup = 0;       // 0..3
    uint8_t                key        = 0;       // 0..127
    std::optional<uint8_t> level;                // 0..127
    std::optional<uint8_t> pan;                  // 0..127
    std::optional<uint8_t> reverb_send;          // 0..127
    std::optional<int8_t>  pitch_coarse;         // -64..+63
};

struct XgSysExMetadata {
    uint32_t total_sysex_seen    = 0;
    uint32_t recognized_xg_count = 0;
    uint32_t unrecognized_count  = 0;
    uint32_t malformed_count     = 0;
    uint32_t dsp_sysex_count     = 0;
    bool     xg_system_on        = false;
    bool     gm1_system_on       = false;
    bool     gm2_system_on       = false;
    bool     gs_reset            = false;
    std::optional<uint16_t> reverb_type;
    std::optional<uint16_t> chorus_type;
    std::optional<uint16_t> variation_type;
    std::optional<uint8_t>  master_volume;
    std::optional<uint8_t>  master_eq_type;
    std::optional<int8_t>   master_eq_low_gain_db;
    std::optional<int8_t>   master_eq_mid_gain_db;
    std::optional<int8_t>   master_eq_high_gain_db;
    std::map<uint8_t, XgPartMetadata>   parts;          // part 0..15
    std::vector<XgDrumOverrideMetadata> drum_overrides;
    std::vector<std::string>            advisory_codes;

    bool empty() const noexcept {
        return total_sysex_seen == 0 && recognized_xg_count == 0 &&
               unrecognized_count == 0 && malformed_count == 0 &&
               dsp_sysex_count == 0 &&
               !xg_system_on && !gm1_system_on && !gm2_system_on && !gs_reset &&
               !reverb_type.has_value() && !chorus_type.has_value() &&
               !variation_type.has_value() && !master_volume.has_value() &&
               !master_eq_type.has_value() && !master_eq_low_gain_db.has_value() &&
               !master_eq_mid_gain_db.has_value() && !master_eq_high_gain_db.has_value() &&
               parts.empty() && drum_overrides.empty() && advisory_codes.empty();
    }
};

struct StyleDefinition {
    std::string name;
    std::string format_version;
    uint32_t tempo_bpm = 0;        // 0 = unset
    uint32_t resolution = 0;       // ticks per quarter note; 0 = unset (players fall back to 480)
    std::vector<SectionDefinition> sections;
    int32_t ottava_bass = 0;       // transpose bass tracks
    int32_t ottava_chord = 0;      // transpose chord tracks
    // UASF v1.1 extension blocks this reader does not understand, kept verbatim
    // (header + payload, file order) so a read/write round trip preserves them
    // (UASF_VERSIONING_POLICY: unknown fields MUST be preserved).
    std::vector<uint8_t> unknown_extensions;
    KorgExportSettings korg_export;   // 'KEXP'
    XgSysExMetadata xg_sysex;         // 'XGSX'
};

} // namespace ai_arranger::uasf

#endif // AI_ARRANGER_UASF_TYPES_H
