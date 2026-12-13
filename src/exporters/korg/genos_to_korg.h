#ifndef AI_ARRANGER_EXPORTERS_GENOS_TO_KORG_H
#define AI_ARRANGER_EXPORTERS_GENOS_TO_KORG_H

#include "engine/uasf/types.h"
#include "exporters/korg/drum_remap.h"
#include "exporters/korg/fidelity_ledger.h"
#include "exporters/korg/korg_style_smf.h"
#include "exporters/korg/megavoice_sanitizer.h"
#include "exporters/korg/source_chord_normalizer.h"
#include "exporters/korg/yamaha_voice_catalog.h"

#include <array>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

// Canonical (UASF) style -> Korg Pa5X style semantic model. Input is the
// vendor-neutral UASF model, never raw Genos bytes. Every lossy decision is
// counted in the Report; nothing is dropped silently.

namespace ai_arranger::exporters::korg {

namespace quality {
struct TargetSoundEntry;
struct TargetSoundCatalogView;
} // namespace quality

struct SoundRef { uint8_t msb = 0, lsb = 0, pc = 0; };

enum class BreakPolicy : uint8_t {
    Withhold = 0,       // Legacy default: withhold Fill In BA (keeps legacy direct callers/tests unchanged)
    Yamaha1BarCap = 1,  // Emit validated 1-bar "br" element, truncating post-bar-1 residue (#26)
};

struct MapOptions {
    uint16_t ppqn = 0;                    // 0 = keep the source resolution
    std::map<uint8_t, uint8_t> route;     // source channel -> CASM destination channel (0-based)
    std::map<uint8_t, SoundRef> sounds;   // Korg channel (0-based) -> user-supplied Pa5X sound
    // (section type, Korg channel) -> that element's sound, written instead of `sounds` in that element only.
    std::map<std::pair<uasf::SectionType, uint8_t>, SoundRef> element_sounds;
    BreakPolicy break_policy = BreakPolicy::Withhold;

    // ── Wave-2B Q23-Wire & Wave-3 Q4-Wire Quality Pipeline Controls (enabled by default; use raw() for legacy passthrough) ──
    bool enable_cv_split = true;                                    // Stage 1: CASM chord-mute -> Pa5X CV1..CV6
    bool enable_drum_remap = true;                                  // Stage 2: Rhythm1/2 swap + XG/Revo! drum remap
    quality::MegaVoiceMode megavoice_mode = quality::MegaVoiceMode::Auto; // Stage 3: MegaVoice/S.Art/Guitar
    bool enable_source_chord_normalization = true;                  // Stage 4: Ctb2[18..19] -> C Maj/Min + register audit
    bool enable_sound_matching = true;                              // Stage 5: TimbreProfiler + Pa5XSoundMatcher (fail-closed <40 / <min_score)
    bool enable_gm2_family_fallback = false;                        // CCR-02: emit deterministic GM2_FAMILY_FALLBACK (121/0/pc or 120/0/0) for active channels without Pa5X catalog match
    bool prefer_target_user_sounds = false;                         // Stage 5: prefer in-spec read-only Target KST User sounds when supplied
    uint8_t min_sound_match_score = 70;                             // Stage 5: fail-closed minimum auto-select score (0..100)
    const quality::IDrumKitKeyMap* target_drum_key_map = nullptr;   // Optional read-only target kit for kDrumCh ONLY (nullptr -> lookup/Factory)
    const quality::IDrumKitKeyMap* target_perc_key_map = nullptr;   // Optional read-only target kit for kPercCh ONLY (nullptr -> lookup/Factory)
    const std::map<std::tuple<uint8_t, uint8_t, uint8_t>, quality::UserdkDrumKitKeyMap>* target_drum_key_maps = nullptr; // Optional read-only (msb,lsb,pc)->UserdkDrumKitKeyMap lookup (Track A bridge)
    const quality::TargetSoundCatalogView* target_sound_catalog = nullptr; // Optional read-only Target KST catalog view
    const std::vector<quality::TargetSoundEntry>* target_sounds = nullptr; // Optional direct read-only Target KST sound entries
    bool capture_soundmap_dump = false;                             // When true, populate Report::soundmap_dump from exact Stage-5 matches
    std::string soundmap_style_name;                                // Display filename for Report::soundmap_dump (basename only)

    // ── Wave-4b Q5-Wire Mix, Loop-Boundary, Groove & XG SysEx Pipeline Controls ──
    bool enable_mix_groove_normalization = true;                    // Stage 6a+6b master switch (disable in raw() or Style Studio round-trip)
    bool enable_groove_normalization = true;                        // Stage 6a: groove_normalizer.h (same-pitch de-overlap, anticipation preservation)
    bool enable_mix_normalization = true;                           // Stage 6b: mix_normalizer.h (NRPN/CC94 hygiene, loop CC64/PB/CC11 resets)
    bool enable_xg_sysex_mix_injection = true;                      // Stage 6b: synthesize missing tick-0 CC7/10/91/93 from style.xg_sysex
    bool enable_headroom_normalization = true;                      // Stage 6b: active-span CC11 effective loudness headroom [0.20, 0.92]
    bool enable_bake_rubato = false;                                // P1-W3 opt-in (--bake-rubato): warp ticks for multi-tempo rubato sections
    bool auto_bake_intro_ending_rubato = false;                     // CCR-02: auto-warp multi-tempo Intro/Ending ritardando & rubato from section.tempos
    std::map<uasf::SectionType, std::vector<std::pair<uint32_t, uint32_t>>> section_tempos; // Optional per-section (rel_src_tick, mpqn) for enable_bake_rubato
    bool capture_style_edit_sheet = false;                          // When true, populate Report::style_edit_sheet_md via formatPa5xStyleEditSheetMd()

    // ── Phase 7 (P7-M2/M3/M4): MODE_0_REFERENCE & Section-Aware CASM Track Allocator ──
    bool reference_mode = false;                                    // MODE_0_REFERENCE: minimum verified structural adaptation only
    bool enable_casm_track_allocator = true;                        // P7-M4: section-aware 8-track allocator & merge-compatibility validator

    // ── Phase 7.1 arranger-style semantics (all true in legacy MapOptions{}; faithful() turns them off) ──
    // The Korg reference chord is fixed (C Maj7: C,E,G,B). Source material is never re-voiced onto chord tones.
    bool enable_quality_snapping = true;      // pitch-class quality snap (e.g. Maj7 B -> C/G); off = only uniform root shift
    bool enable_register_clamp = true;        // per-note octave clamp / LIL mud lift
    bool exempt_intro_ending_rewrite = false; // authored Intro 1..3 / Ending 1..3: no root/quality rewrite and no clamp
    bool faithful_semantics = false;          // keep authored mix/velocity; keep only lifecycle + structural CC hygiene
    bool translate_megavoice_velocities = false; // CCR-02: translate MegaVoice vel layers even when faithful_semantics==true
    bool suppress_zero_note_sint_ghosts = false; // CCR-02: never emit dummy tick-0 CC7/CC11 on 0-note SInt ghost channels
    bool reference_translator_v1 = false;     // CCR-02: REFERENCE_TRANSLATOR_V1 unified export contract active
    bool gate_fx_suppression_on_content = false; // suppress "FX"-named tracks only when their notes are genuine FX-range triggers

    // CCR-02 / CCR-03: REFERENCE_TRANSLATOR_V1 — unified default musical translation contract
    // shared across Standard Export (StyleConverterController / GUI Path A), Style Studio Export
    // (exportPa5xSmf / GUI Path B), and aiarranger-convert default mode.
    //   - Fixed 384 PPQN default (opt-in --ppqn 0 for source passthrough)
    //   - Single-CV (cv1/br) default: zero multi-CV explosion (opt-in --cv-split on)
    //   - Deterministic same-pitch de-overlap (0 KSV-010 rejects, 0 musical note loss)
    //   - Consistent reference-chord normalization on Main/Fill/Break + strict Intro/Ending exemption
    //   - Automatic Intro/Ending multi-tempo ritardando & rubato baking (section.tempos)
    //   - Honest track volume balance: XG SysEx mix injection + KSV-016 hygiene + MegaVoice vel translation
    //   - Guaranteed valid tick-0 (CC0, CC32, PC) on every active channel ch9..ch16 (GM2_FAMILY_FALLBACK)
    static MapOptions referenceTranslatorV1() noexcept {
        MapOptions o;
        o.ppqn = 384;
        o.break_policy = BreakPolicy::Yamaha1BarCap;
        o.reference_mode = false;
        o.reference_translator_v1 = true;
        o.enable_casm_track_allocator = true;
        o.enable_cv_split = false;
        o.enable_drum_remap = true;
        o.megavoice_mode = quality::MegaVoiceMode::Auto;
        o.enable_source_chord_normalization = true;
        o.enable_quality_snapping = true;
        o.enable_register_clamp = false;
        o.exempt_intro_ending_rewrite = true;
        o.enable_sound_matching = true;
        o.enable_gm2_family_fallback = true;
        o.enable_mix_groove_normalization = true;
        o.enable_groove_normalization = true;
        o.enable_mix_normalization = true;
        o.enable_xg_sysex_mix_injection = true;
        o.enable_headroom_normalization = false;
        o.enable_bake_rubato = false;
        o.auto_bake_intro_ending_rubato = true;
        o.faithful_semantics = true;
        o.translate_megavoice_velocities = true;
        o.suppress_zero_note_sint_ghosts = true;
        o.gate_fx_suppression_on_content = true;
        return o;
    }

    // Default quality pipeline (Stages 1–6 enabled, Mode A Faithful).
    static MapOptions quality() noexcept {
        return MapOptions{};
    }

    // Mode A "Faithful" (default product mode): the authored arrangement survives. Only target-format adaptation
    // (CV split, allocation, drum/Rhythm mapping, sound matching, section controller hygiene, lifecycle closure) runs.
    // No quality snapping, no register clamping, no CC7 blasting, no velocity flattening, no groove edits.
    static MapOptions faithful() noexcept {
        MapOptions o;
        o.enable_quality_snapping = false;
        o.enable_register_clamp = false;
        o.exempt_intro_ending_rewrite = true;
        o.faithful_semantics = true;
        o.gate_fx_suppression_on_content = true;
        o.enable_groove_normalization = false;
        o.enable_mix_normalization = false;
        o.enable_xg_sysex_mix_injection = false;
        o.enable_headroom_normalization = false;
        return o;
    }

    // MODE_0_REFERENCE ("Reference / Strict Faithful"):
    // Performs ONLY minimum verified target-format transformations required for Korg SMF
    // structural validity (no destructive register clamping, no LIL mud lift, no aggressive
    // velocity reshaping, no gratuitous CV cloning, no headroom gain overwrite, no Mode B/C
    // re-orchestration), with honest calibrated voice mapping and full fidelity_ledger accounting.
    static MapOptions reference() noexcept {
        MapOptions o;
        o.reference_mode = true;
        o.enable_casm_track_allocator = true;
        o.enable_cv_split = true;   // P7.1-M2: mandatory chord-mask CV split (no creative adaptation); else disjoint parts stack
        o.enable_drum_remap = false;
        o.megavoice_mode = quality::MegaVoiceMode::Preserve;
        o.enable_source_chord_normalization = false;
        o.enable_sound_matching = true;
        o.prefer_target_user_sounds = false;
        o.enable_mix_groove_normalization = false;
        o.enable_groove_normalization = false;
        o.enable_mix_normalization = false;
        o.enable_xg_sysex_mix_injection = false;
        o.enable_headroom_normalization = false;
        o.enable_bake_rubato = false;
        return o;
    }

    // Raw passthrough mode: disables Q2–Q5 musical transforms while keeping structural mapping intact.
    static MapOptions raw() noexcept {
        MapOptions o;
        o.reference_mode = false;
        o.enable_casm_track_allocator = false;
        o.enable_cv_split = false;
        o.enable_drum_remap = false;
        o.megavoice_mode = quality::MegaVoiceMode::Preserve;
        o.enable_source_chord_normalization = false;
        o.enable_sound_matching = false;
        o.prefer_target_user_sounds = false;
        o.enable_mix_groove_normalization = false;
        o.enable_groove_normalization = false;
        o.enable_mix_normalization = false;
        o.enable_xg_sysex_mix_injection = false;
        o.enable_headroom_normalization = false;
        o.enable_bake_rubato = false;
        return o;
    }
};

struct SectionRow {
    std::string source;     // UASF section name ("Main A", "Fill In BA", ...)
    std::string marker;     // Korg marker, empty = not exported
    uint32_t bars = 0;
    std::string note;       // why it was not exported
};

struct TrackRow {
    uint8_t src_ch = 0;
    uint8_t korg_ch = 0xFF;   // 0xFF = not exported
    std::string name;
    uasf::TrackRole role = uasf::TrackRole::Accompaniment;
    uint8_t ntr = 0, ntt = 0;
    int msb = -1, lsb = -1, pc = -1;   // first Yamaha voice select seen
    std::string family;                // instrument family hint
    std::string target;                // Pa5X sound, or UNRESOLVED
    // MegaVoice heuristic (Yamaha velocity/key-switched articulations, which a
    // Pa5X sound does not reproduce). A candidate needs confirmation by ear.
    uint32_t chord_range_dropped = 0;  // notes 0..11 removed from this part
    uint32_t high_notes = 0;           // notes >= 96 (C7) on a non-drum part
    uint8_t velocity_zones = 0;        // bitmask of Mega zones 1-64/65-90/91-100/101-127
    bool megavoice = false;
    std::string megavoice_why;
    // Structured Stage-5 sound resolution details (for manifests & unresolved reports)
    std::string match_status;          // "USER_OVERRIDE" | "EXACT" | "APPROX" | "UNRESOLVED_LOW_CONFIDENCE" | "UNSUPPORTED" | "NOT_EXPORTED"
    uint8_t match_score = 0;
    std::string target_sound_name;
    int target_msb = -1, target_lsb = -1, target_pc = -1;
    std::string target_epistemic_tag;
    // Phase 7 (P7-M3) calibrated MatchClass & conflict flag (appended with defaults for aggregate init compatibility)
    quality::MatchClass match_class = quality::MatchClass::UnknownUnverified;
    bool family_conflict = false;
    std::optional<quality::TimbreFamily> sourceFamilyHint = std::nullopt;
};

struct ElementCvEntry {
    std::string marker;               // e.g. "v1cv1", "v1cv2", "br"
    std::string source_section;       // e.g. "Main A"
    uint32_t bars = 0;
    uint8_t meter_num = 4;
    uint8_t meter_den = 4;
    uint8_t cv_index = 1;             // 0 = Break, 1..6 = CV1..CV6
    std::string target_key_chord;     // e.g. "C Maj", "C Min", "C 7", "C dim", "C sus4", "C 5"
    std::string chord_table_families;
};

struct SoundMatchStats {
    uint32_t tracks_evaluated = 0;            // Exported Korg tracks evaluated by Stage 5
    uint32_t user_overrides = 0;              // Tracks resolved via explicit user --sound-map (highest precedence)
    uint32_t exact_matches = 0;               // Auto-matched exact high-specificity sound (score >= 85)
    uint32_t approx_matches = 0;              // Auto-matched family/signal-inferred sound (min_score <= score < 85)
    uint32_t target_kst_matches = 0;          // Subset of exact/approx selected from read-only Target KST User slots
    uint32_t factory_matches = 0;             // Subset of exact/approx selected from curated Pa5X Factory catalog
    uint32_t element_voice_switches = 0;      // Unique (section, korg_ch) mid-style voice switches emitted
    uint32_t low_confidence_fallbacks = 0;    // Tracks rejected fail-closed due to confidence < 40 or score < threshold
    uint32_t unresolved = 0;                  // Exported tracks left UNRESOLVED
    uint32_t unsupported = 0;                 // Out-of-spec Target KST slots skipped (e.g. USERDK07..12) or unmappable SFX
    uint32_t cross_family_contaminations = 0; // Invariant audit: melodic<->drum cross-assignments (always 0)
    uint32_t low_confidence_auto_selects = 0; // Invariant audit: auto-selections with confidence < 40 (always 0)
    bool     hardware_verified = false;       // Always false offline (epistemic boundary)
    std::string l3_status = "NOT_TESTED";     // Always NOT_TESTED offline
};

struct Report {
    std::vector<SectionRow> sections;
    std::vector<TrackRow> tracks;
    std::map<std::string, uint32_t> dropped;       // reason -> event count
    std::map<uint8_t, uint32_t> non_gm_drum_notes;  // drum/perc note outside GM 35..81 -> count
    std::vector<std::string> warnings;
    std::vector<std::string> element_sounds;       // "marker Track: msb/lsb/pc" written for one element only

    // ── Wave-2B Q23-Wire Structured Quality Counters & Pa5X Style Edit Advice ──
    uint32_t cv_splits_created = 0;                // additional CV elements emitted beyond cv1
    uint32_t shadowed_tracks_dropped = 0;          // mutually exclusive tracks dropped when CV slots exhausted
    uint32_t megavoice_tracks_sanitized = 0;       // section-tracks modified by MegaVoice/S.Art/Guitar sanitization
    uint32_t megavoice_fx_notes_stripped = 0;      // FX/key-switch/noise-zone notes stripped (excluding 0..11 chord range)
    uint32_t megavoice_vel_reshaped = 0;           // notes whose velocity zone curve was reshaped
    uint32_t drum_notes_remapped_exact = 0;        // drum notes kept 1:1 on exact populated GM1/GM2/native key
    uint32_t drum_notes_remapped_approx = 0;       // extended XG/Revo! notes remapped to family-preserving approximate/fallback key
    uint32_t drum_notes_unsupported = 0;           // unmappable extended/SFX drum hits dropped cleanly
    bool     rhythm_tracks_swapped = false;        // true iff Rhythm1 (ch8) & Rhythm2 (ch9) were swapped to keep main kit on Drum
    uint32_t tracks_source_chord_normalized = 0;   // (section, cv, track) patterns normalized from non-C / non-target chord
    uint32_t register_violations_fixed = 0;        // 12-root register / LIL mud violations fixed during normalization
    std::vector<quality::Pa5xTrackEditAdvice> track_edit_advice; // per-Korg-track Pa5X Style Edit recommendations
    std::vector<std::string> quality_diagnostics;  // deduplicated STYLE_QUAL_* diagnostic codes emitted

    // ── Wave-3 Q4-Wire Sound Matching Summary & Resolved Assignments ──
    SoundMatchStats sound_match_stats;
    std::map<uint8_t, SoundRef> resolved_sounds;
    std::map<std::pair<uasf::SectionType, uint8_t>, SoundRef> resolved_element_sounds;
    std::string soundmap_dump; // Populated when MapOptions::capture_soundmap_dump == true (exact Stage-5 single source of truth)

    // ── Wave-4b Q5-Wire Mix, Loop-Boundary, Groove & XG SysEx Summary ──
    uint32_t same_pitch_overlaps_fixed = 0;        // Stage 6a: same-pitch overlapping spans de-overlapped
    uint32_t zero_length_notes_fixed = 0;          // Stage 6a: zero-duration notes expanded to >= 1 tick
    uint32_t anticipations_preserved = 0;          // Stage 6a: anticipated downbeats preserved cleanly
    uint32_t proprietary_ccs_stripped = 0;         // Stage 6b: NRPN (CC98/99+6/38/96/97), CC94, invalid >=128 stripped
    uint32_t sustain_resets_added = 0;             // Stage 6b: CC64=0 loop-boundary resets appended at len-1
    uint32_t pitchbend_resets_added = 0;           // Stage 6b: Pitch Bend=8192 loop-boundary resets appended at len-1
    uint32_t expression_resets_added = 0;          // Stage 6b: CC11 fade-out (<32) loop-boundary resets appended at len-1
    uint32_t tracks_gain_adjusted = 0;             // Stage 6b: melodic/bass tracks headroom-adjusted (active-span CC11)
    uint32_t xg_sysex_params_translated = 0;       // Stage 6b: tick-0 mix CCs synthesized from XG SysEx / CC94->CC93
    uint32_t xg_sysex_seen = 0;                    // Total SysEx messages carried in style.xg_sysex
    uint32_t xg_sysex_recognized = 0;              // Recognized XG/GM/GS SysEx messages
    uint32_t xg_sysex_malformed = 0;               // Malformed SysEx count reported by importer
    uint32_t rubato_elements_baked = 0;            // P1-W3: elements warped via opt-in enable_bake_rubato
    std::set<std::string> rubato_baked_markers;    // CCR-05 P2-2: exact markers whose multi-tempo curve was baked
    // CCR-05 Round-2: Per-source-track provenance audit for Intro/Ending pitch preservation
    // (actual selected tracks post cv_splitter + casm_track_allocator, actual post-megavoice_translator
    // surviving notes, and actual emitted notes linked by provenance_id).
    struct IntroEndingTrackPitchAudit {
        std::string marker;
        int src_track_idx = -1;
        uint8_t target_channel = 0xFF;
        std::array<uint32_t, 128> expected_pitches{};
        std::array<uint32_t, 128> emitted_pitches{};
        // Exact sorted (final_tick, pitch) occurrences (post-groove / post-rubato tick) so
        // cross-track pitch swaps at different ticks on a shared channel are caught in output SMF.
        std::vector<std::pair<uint32_t, uint8_t>> expected_tick_pitches;
        std::vector<std::pair<uint32_t, uint8_t>> emitted_tick_pitches;
        bool selected = false;
    };
    bool intro_ending_audit_populated = false;
    std::vector<IntroEndingTrackPitchAudit> intro_ending_pitch_audits;
    std::vector<ElementCvEntry> element_cv_entries; // P1-W1: per-element CV1..CV6 Key/Chord & Chord Table setup
    std::vector<std::pair<std::string, quality::Pa5xTrackEditAdvice>> element_track_edit_advice; // P1-W1: per-element NTT diffs
    std::string style_edit_sheet_md;               // Populated when MapOptions::capture_style_edit_sheet == true

    // ── Phase 7 (P7-M2/M3/M4) Event Provenance Ledger, Track Allocator & Hygiene Telemetry ──
    quality::FidelityLedger fidelity_ledger;
    std::vector<quality::TrackAllocationCompromise> allocation_compromises;
    uint32_t tracks_reallocated_free_slot = 0;
    uint32_t tracks_section_multiplexed = 0;
    uint32_t incompatible_merges_prevented = 0;
    uint32_t dedicated_fx_tracks_suppressed = 0;
    uint32_t same_tick_cc_conflicts_resolved = 0;
    uint32_t section_boundary_cc11_inits = 0;
    uint32_t section_entry_cc_inits = 0;        // P7-M6: explicit tick-0 CC7/CC10/CC11 + entry/end sustain/bend closes
};

struct MapResult {
    bool ok = false;
    std::string error;
    Style style;
    Report report;
};

const char* korgTrackName(uint8_t korgCh) noexcept;
// Genos style part channel (0-based, after CASM routing) -> Korg track channel; 0xFF = none.
uint8_t korgChannelFor(uint8_t genosCh) noexcept;
// Korg marker for a canonical section, or nullptr when the Korg spec has no code for it.
const char* korgMarkerFor(uasf::SectionType t) noexcept;
const char* korgMarkerFor(uasf::SectionType t, BreakPolicy policy) noexcept;

MapResult mapToKorg(const uasf::StyleDefinition& style, const MapOptions& opt);

// Human-readable conversion report (section map, tracks, loss).
std::string formatReport(const Report& r, const Style& s);

// Drop-reason keys (stable strings; tests and the report use them).
inline constexpr const char* kDropSection = "section has no Korg marker code";
inline constexpr const char* kDropChannel = "channel outside the 8 Korg style tracks";
inline constexpr const char* kDropVoiceSelect = "Yamaha bank select / program change";
inline constexpr const char* kDropChordRange = "note C-1..B-1 on a chord-driven track";
inline constexpr const char* kDropLastTick = "note starts in the last tick of the section";
inline constexpr const char* kDropPastEnd = "event at or after the section end";
inline constexpr const char* kDropOrphanOff = "NoteOff without a NoteOn";
inline constexpr const char* kDropBreakTail = "post-bar-1 Break residue truncated (Yamaha 1-bar cap)";
inline constexpr const char* kDiagBreakTailTruncated = "STYLE_QUAL_BREAK_TAIL_TRUNCATED";

} // namespace ai_arranger::exporters::korg

#endif // AI_ARRANGER_EXPORTERS_GENOS_TO_KORG_H
