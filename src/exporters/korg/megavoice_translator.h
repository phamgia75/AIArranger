#ifndef AI_ARRANGER_EXPORTERS_KORG_MEGAVOICE_TRANSLATOR_H
#define AI_ARRANGER_EXPORTERS_KORG_MEGAVOICE_TRANSLATOR_H

#include "engine/uasf/types.h"
#include "exporters/korg/korg_style_smf.h"
#include "exporters/korg/megavoice_sanitizer.h"
#include "exporters/korg/timbre_profiler.h"
#include "exporters/korg/yamaha_voice_catalog.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

// Phase 7 (P7-M3): Deterministic, Explainable Yamaha MegaVoice & Articulation
// Translation Engine with Per-Event Provenance Ledger & 100% Conservation.
//
// Key Invariants (PHASE7_MEGAVOICE_TRANSLATION_SPEC.md):
//   * NEVER vetoes MSB=8 Guitar tracks as Piano/SynthPad (uses unified TrackTimbreProfile).
//   * PRESERVES playable Open Soft layer (vel 1..20) instead of deleting it!
//   * Detects & classifies C6..B7 (MIDI 84..107) strum/body FX keys and >= C8 (108+)
//     fret-noise keys on MegaVoice Guitar, >= C5 (72+) on MegaVoice Bass, low keyswitches,
//     and Dedicated FX trigger tracks (e.g. "StGt FX").
//   * Respects mode cleanly:
//       - Mode0_Reference: mandatory 0..11 strip only; playable pitches/velocities 100%
//         bit-exact preserved; FX keys flagged `Mode0FlaggedUntranslated` (0 silent drops!).
//       - ModeA_Faithful: safe deterministic velocity/gate normalization + FX suppression
//         with explicit per-event ledger entries (0 playable notes deleted!).
//       - ModeB_Intelligent: same safe translation + optional percussion FX retention.
//   * Conservation invariant:
//       playable_preserved + vel_normalized + articulations_remapped + fx_suppressed +
//       retained_percussion_fx.size() + mode0_flagged == valid_input_note_count.

namespace ai_arranger::exporters::korg::quality {

enum class MegaVoiceConversionMode : uint8_t {
    Mode0_Reference   = 0,
    ModeA_Faithful    = 1,
    ModeB_Intelligent = 2,
};

enum class ArticulationTrackKind : uint8_t {
    StandardMelodic       = 0,
    MegaVoiceGuitar       = 1,
    MegaVoiceBass         = 2,
    MegaVoiceUnverified   = 3,
    SuperArticulation     = 4,
    DedicatedFxTrigger    = 5, // e.g., "StGt FX" — pure FX trigger track
    DrumOrPercussion      = 6,
};

inline constexpr const char* articulationTrackKindName(ArticulationTrackKind k) noexcept {
    switch (k) {
        case ArticulationTrackKind::StandardMelodic:     return "StandardMelodic";
        case ArticulationTrackKind::MegaVoiceGuitar:     return "MegaVoiceGuitar";
        case ArticulationTrackKind::MegaVoiceBass:       return "MegaVoiceBass";
        case ArticulationTrackKind::MegaVoiceUnverified: return "MegaVoiceUnverified";
        case ArticulationTrackKind::SuperArticulation:   return "SuperArticulation";
        case ArticulationTrackKind::DedicatedFxTrigger:  return "DedicatedFxTrigger";
        case ArticulationTrackKind::DrumOrPercussion:    return "DrumOrPercussion";
    }
    return "StandardMelodic";
}

enum class ArticulationLayerClass : uint8_t {
    PlayableOpenSoft       = 0, // Guitar vel 1..20 (PLAYABLE — never drop!)
    PlayableOpenMedium     = 1, // Guitar vel 21..40
    PlayableOpenHard       = 2, // Guitar vel 41..60
    PlayableDeadNote       = 3, // Guitar vel 61..75
    PlayableMute           = 4, // Guitar vel 76..90
    PlayableHammerPull     = 5, // Guitar vel 91..105
    PlayableSlide          = 6, // Guitar vel 106..120
    PlayableHarmonic       = 7, // Guitar vel 121..127 (pitched)
    StrumBodyFxKey         = 8, // Guitar MIDI 84..107 (C6..B7)
    FretNoiseFxKey         = 9, // Guitar MIDI >= 108 (C8+)
    BassNoiseFxKey         = 10,// Bass MIDI >= 72 (C5+)
    LowKeyswitchTrigger    = 11,// MIDI 12..(floor-1)
    KorgChordBandTrigger   = 12,// MIDI 0..11 (mandatory strip)
    UnverifiedVelocityZone = 13,// Patch-specific velocity table unverified
};

enum class ArticulationOutcome : uint8_t {
    PreservedUnchanged             = 0,
    MegaVoiceVelocityNormalized    = 1,
    MegaVoiceArticulationRemapped  = 2,
    MegaVoiceFxSuppressed          = 3,
    MegaVoiceRetainedAsPercussion  = 4,
    Mode0FlaggedUntranslated       = 5,
};

struct ArticulationLedgerEntry {
    uasf::SectionType      section = uasf::SectionType::Main1;
    uint8_t                src_ch  = 0;
    uint32_t               src_tick = 0;
    uint8_t                src_pitch = 0;
    uint8_t                src_vel = 0;
    uint8_t                dst_pitch = 0;
    uint8_t                dst_vel = 0;
    uint32_t               dst_dur_ticks = 0;
    ArticulationLayerClass layer = ArticulationLayerClass::PlayableOpenMedium;
    ArticulationOutcome    outcome = ArticulationOutcome::PreservedUnchanged;
    std::string            reason;
};

struct MegaVoiceAssessment {
    ArticulationTrackKind    kind = ArticulationTrackKind::StandardMelodic;
    uint8_t                  confidence = 0;
    bool                     patch_zones_verified = false;
    bool                     vetoed = false;
    uint32_t                 chord_band_count = 0;   // 0..11
    uint32_t                 strum_fx_key_count = 0; // Guitar 84..107 (or Bass 72..107)
    uint32_t                 fret_fx_key_count = 0;  // >= 108
    uint32_t                 low_ks_count = 0;
    std::vector<std::string> triggered_signals;
    std::string              rationale;
};

struct MegaVoiceTranslateOptions {
    MegaVoiceConversionMode mode = MegaVoiceConversionMode::ModeA_Faithful;
    uint32_t                ppqn = 480;
    uint32_t                tempo_mpqn = 500000;
    bool                    allow_percussion_fx_retention = false; // Mode B opt-in only
    bool                    record_per_event_ledger = true;
    bool                    apply_sff2_guitar_translator = true;   // Enabled in Mode A/B when NTR=2
};

struct MegaVoiceTranslateResult {
    MegaVoiceAssessment                  assessment;
    std::vector<NoteSpan>                notes;
    std::vector<NoteSpan>                retained_percussion_fx;
    std::vector<ArticulationLedgerEntry> ledger;
    std::vector<std::string>             diagnostic_codes;
    uint32_t                             input_note_count = 0;
    uint32_t                             chord_band_stripped = 0;
    uint32_t                             playable_preserved = 0;
    uint32_t                             vel_normalized = 0;
    uint32_t                             articulations_remapped = 0;
    uint32_t                             fx_suppressed = 0;
    uint32_t                             mode0_flagged = 0;
    uint32_t                             guitar_voices_trimmed = 0;
    uint32_t                             guitar_span_folded = 0;
    bool                                 guitar_mode_candidate = false;
};

namespace mv_trans_detail {

inline uint8_t lerpInt(uint32_t x, uint32_t x0, uint32_t x1, uint32_t y0, uint32_t y1) noexcept {
    if (x <= x0) return static_cast<uint8_t>(y0);
    if (x >= x1) return static_cast<uint8_t>(y1);
    const uint32_t dx = x1 - x0;
    const uint32_t num = (x - x0) * (y1 - y0);
    return static_cast<uint8_t>(y0 + (num * 2u + dx) / (2u * dx));
}

inline uint8_t lowFloorForFamily(TimbreFamily fam) noexcept {
    switch (fam) {
        case TimbreFamily::AcousticGuitar:
        case TimbreFamily::ElectricGuitar:
        case TimbreFamily::PluckedStrings:
            return 36; // C2
        case TimbreFamily::AcousticBass:
        case TimbreFamily::ElectricBass:
        case TimbreFamily::SynthBass:
            return 24; // C1
        case TimbreFamily::Brass:
        case TimbreFamily::SaxReed:
        case TimbreFamily::FlutePipe:
            return 36; // C2
        case TimbreFamily::Strings:
            return 31; // G1
        case TimbreFamily::Piano:
        case TimbreFamily::ElectricPiano:
            return 21; // A0
        default:
            return 24;
    }
}

inline bool isVetoFamily(TimbreFamily fam) noexcept {
    return fam == TimbreFamily::Piano ||
           fam == TimbreFamily::ElectricPiano ||
           fam == TimbreFamily::Organ ||
           fam == TimbreFamily::Strings ||
           fam == TimbreFamily::ChoirPad ||
           fam == TimbreFamily::SynthPad;
}

inline void addUniqueStr(std::vector<std::string>& v, const std::string& s) {
    if (std::find(v.begin(), v.end(), s) == v.end()) {
        v.push_back(s);
    }
}

} // namespace mv_trans_detail

// Multi-signal MegaVoice classifier backed by unified TrackTimbreProfile
// (NEVER misclassifies MSB=8 guitars as Piano!).
inline MegaVoiceAssessment assessTrackMegaVoice(
    const std::vector<NoteSpan>& notes,
    const TrackTimbreProfile& timbre_profile,
    const std::string& track_name,
    uasf::TrackRole role,
    const CasmTrackView& casm) noexcept {
    MegaVoiceAssessment out{};

    try {
        if (detail::isDrumRole(role) || isPercussiveTimbreFamily(timbre_profile.inferred.family)) {
            out.kind = ArticulationTrackKind::DrumOrPercussion;
            out.rationale = "drum/percussion track";
            return out;
        }

        const auto tokens = yamaha_lex_detail::tokenizeSafeWords(track_name);
        const auto nameMatch = classifyYamahaTrackName(track_name, role, timbre_profile.korg_ch);
        const TimbreFamily fam = (timbre_profile.inferred.family != TimbreFamily::Unknown)
                                     ? timbre_profile.inferred.family
                                     : nameMatch.sub.family;
        const bool isGuitar = isGuitarTimbreFamily(fam) || (casm.has_casm && casm.ntr == 2);
        const bool isBass = isBassTimbreFamily(fam) || role == uasf::TrackRole::Bass;
        const bool isPluckedOrBass = isGuitar || isBass;

        const int msb = timbre_profile.yamaha_msb;
        const int lsb = timbre_profile.yamaha_lsb;
        const int pc  = timbre_profile.yamaha_pc;

        const auto* cat = lookupVerifiedYamahaVoice(msb, lsb, pc);
        const bool mv_s1a = (cat != nullptr && cat->is_megavoice);
        const bool mv_s1b = yamaha_lex_detail::hasAnyToken(tokens, {"mega", "megavoice"}) ||
                            (detail::toLowerAscii(track_name).find("mega") != std::string::npos);
        const bool mv_s1c = (msb == 63 && (lsb == 120 || lsb == 60)) || (msb == 8 && lsb == 60);
        const bool mv_s2_sart_name = yamaha_lex_detail::hasAnyToken(tokens, {"s.art", "s.art2", "sart", "sa2"}) ||
                                     (detail::toLowerAscii(track_name).find("s.art") != std::string::npos);
        const bool mv_s2_sart = (cat != nullptr && cat->is_sart) || mv_s2_sart_name ||
                                (msb == 8 && lsb >= 64 && !isGuitar && !mv_s1a && !mv_s1b);
        const bool mv_s1d = (msb == 8) && isPluckedOrBass && !mv_s2_sart_name && !(cat != nullptr && cat->is_sart);
        const bool mv_s6 = casm.has_casm && casm.ntr == 2;
        const bool mv_s7_fx_name = nameMatch.is_fx_candidate || timbre_profile.evidence.is_fx_only_track;

        const uint8_t low_floor = mv_trans_detail::lowFloorForFamily(fam);
        const uint8_t high_fx_lo = isBass ? uint8_t{72} : uint8_t{84}; // Bass C5+, Guitar C6+

        std::array<uint32_t, 128> vel_hist{};
        uint32_t valid_notes = 0;
        uint32_t z_open_ct = 0;
        uint32_t z_mid_ct = 0;
        uint32_t z_hi_ct = 0;
        uint32_t fx_like_notes = 0;
        uint32_t very_low_ks_ct = 0;
        std::vector<uint8_t> normal_pitches;
        normal_pitches.reserve(notes.size());

        for (const auto& n : notes) {
            if (n.pitch > 127 || n.vel == 0 || n.vel > 127 ||
                n.on_tick == std::numeric_limits<uint32_t>::max()) {
                continue;
            }
            ++valid_notes;
            ++vel_hist[n.vel];
            if (n.vel <= 60) ++z_open_ct;
            else if (n.vel <= 90) ++z_mid_ct;
            else ++z_hi_ct;

            if (n.pitch <= kChordEventNoteMax) {
                ++out.chord_band_count;
                ++fx_like_notes;
            } else if (n.pitch >= 108) {
                ++out.fret_fx_key_count;
                ++fx_like_notes;
            } else if (n.pitch >= high_fx_lo) {
                ++out.strum_fx_key_count;
                ++fx_like_notes;
            } else if (n.pitch < low_floor) {
                ++out.low_ks_count;
                if (n.pitch < 24) ++very_low_ks_ct;
                ++fx_like_notes;
            } else {
                normal_pitches.push_back(n.pitch);
                if (n.vel >= 106) ++fx_like_notes;
            }
        }

        // Dedicated FX trigger track (e.g., "StGt FX" with >= 60% FX-zone notes or empty with FX name)
        const double fx_ratio = (valid_notes > 0)
                                    ? (static_cast<double>(fx_like_notes) / static_cast<double>(valid_notes))
                                    : 1.0;
        if (mv_s7_fx_name && (valid_notes == 0 || fx_ratio >= 0.60)) {
            out.kind = ArticulationTrackKind::DedicatedFxTrigger;
            out.confidence = 90;
            out.triggered_signals.push_back("MV-S7");
            if (out.strum_fx_key_count + out.fret_fx_key_count >= 2) {
                out.triggered_signals.push_back("MV-S3");
            }
            out.rationale = "dedicated-fx-trigger-track";
            return out;
        }

        uint8_t norm_median = 60;
        if (!normal_pitches.empty()) {
            std::sort(normal_pitches.begin(), normal_pitches.end());
            norm_median = normal_pitches[normal_pitches.size() / 2];
        }
        const bool normal_range_ok =
            normal_pitches.empty() ||
            (isGuitar && norm_median >= 38 && norm_median <= 78) ||
            (isBass && norm_median >= 24 && norm_median <= 58) ||
            (!isGuitar && !isBass);

        const uint32_t upper_fx_total = out.strum_fx_key_count + out.fret_fx_key_count;
        const bool mv_s3 = isPluckedOrBass && upper_fx_total >= 2 && normal_range_ok;
        const bool mv_s4 = out.chord_band_count >= 1;
        const bool mv_s5 = (valid_notes >= 8) &&
                           (static_cast<uint64_t>(z_open_ct) * 100ULL >= static_cast<uint64_t>(valid_notes) * 40ULL) &&
                           (static_cast<uint64_t>(z_hi_ct) * 100ULL >= static_cast<uint64_t>(valid_notes) * 5ULL) &&
                           detail::isBimodalOrSteppedVelocity(vel_hist, valid_notes, z_open_ct, z_mid_ct, z_hi_ct);

        // Non-MegaVoice veto applies ONLY to genuine verified Piano/EP/Organ/Strings/Pad!
        out.vetoed = mv_trans_detail::isVetoFamily(fam) &&
                     !mv_s1a && !mv_s1b && !mv_s3 && !mv_s4;

        // Explicit Super Articulation lock (overrides MegaVoice velocity reshaping!)
        if (mv_s2_sart && !mv_s1a && !mv_s1b && !mv_s1c) {
            out.kind = ArticulationTrackKind::SuperArticulation;
            out.confidence = (cat != nullptr && cat->is_sart) ? 90 : 75;
            out.triggered_signals.push_back("MV-S2");
            out.rationale = "super-articulation:preserve-velocities";
            return out;
        }

        int score = 0;
        if (mv_s1a) { score += 90; out.triggered_signals.push_back("MV-S1a"); }
        if (mv_s1b) { score += 75; out.triggered_signals.push_back("MV-S1b"); }
        if (mv_s1c) { score += 70; out.triggered_signals.push_back("MV-S1c"); }
        if (mv_s1d) { score += 30; out.triggered_signals.push_back("MV-S1d"); }
        if (mv_s3)  { score += 45; out.triggered_signals.push_back("MV-S3"); }
        if (mv_s4)  { score += 25; out.triggered_signals.push_back("MV-S4"); }
        if (mv_s5)  { score += 30; out.triggered_signals.push_back("MV-S5"); }
        if (mv_s6)  { score += 20; out.triggered_signals.push_back("MV-S6"); }
        if (score > 100) score = 100;

        if (!out.vetoed && score >= 60) {
            out.confidence = static_cast<uint8_t>(score);
            if (isBass) {
                out.kind = ArticulationTrackKind::MegaVoiceBass;
                out.patch_zones_verified = mv_s1a;
            } else if (isGuitar) {
                out.kind = ArticulationTrackKind::MegaVoiceGuitar;
                out.patch_zones_verified = mv_s1a || (fam == TimbreFamily::AcousticGuitar);
            } else {
                out.kind = ArticulationTrackKind::MegaVoiceUnverified;
                out.patch_zones_verified = false;
            }
            out.rationale = std::string(articulationTrackKindName(out.kind)) +
                            " score=" + std::to_string(out.confidence);
            return out;
        }

        // Check implicit S.Art via low keyswitches on Brass/Strings/Guitar without MegaVoice trigger
        const bool sart_family = (fam == TimbreFamily::Brass || fam == TimbreFamily::SaxReed ||
                                  fam == TimbreFamily::FlutePipe || fam == TimbreFamily::Strings ||
                                  isGuitar);
        if (!out.vetoed && sart_family &&
            ((msb == 8 && out.low_ks_count >= 2) || very_low_ks_ct >= 2)) {
            out.kind = ArticulationTrackKind::SuperArticulation;
            out.confidence = 60;
            out.triggered_signals.push_back("MV-S2-KS");
            out.rationale = "super-articulation:low-keyswitches";
            return out;
        }

        out.kind = ArticulationTrackKind::StandardMelodic;
        out.confidence = out.vetoed ? 0 : static_cast<uint8_t>(score);
        out.rationale = out.vetoed ? "vetoed-non-megavoice-family" : "standard-melodic";
        return out;
    } catch (...) {
        return out;
    }
}

// Translates a track's MegaVoice / S.Art / Dedicated FX articulations cleanly with
// per-event provenance ledger and 100% conservation across Mode 0 / Mode A / Mode B.
inline MegaVoiceTranslateResult translateMegaVoiceTrack(
    const std::vector<NoteSpan>& notes,
    uasf::SectionType section,
    uint8_t src_ch,
    const TrackTimbreProfile& timbre_profile,
    const std::string& track_name,
    uasf::TrackRole role,
    const CasmTrackView& casm,
    const MegaVoiceTranslateOptions& opt = {}) noexcept {
    MegaVoiceTranslateResult res{};

    try {
        res.assessment = assessTrackMegaVoice(notes, timbre_profile, track_name, role, casm);

        const uint32_t safe_ppqn = (opt.ppqn == 0) ? 480u : opt.ppqn;
        const uint32_t mute_max_dur = std::max<uint32_t>(1u, safe_ppqn / 4u);

        if (res.assessment.kind == ArticulationTrackKind::DrumOrPercussion) {
            res.notes.reserve(notes.size());
            for (auto n : notes) {
                if (n.pitch > 127 || n.vel == 0 || n.vel > 127 ||
                    n.on_tick == std::numeric_limits<uint32_t>::max()) continue;
                if (n.off_tick <= n.on_tick) n.off_tick = n.on_tick + 1u;
                ++res.input_note_count;
                ++res.playable_preserved;
                res.notes.push_back(n);
            }
            return res;
        }

        const auto nameMatch = classifyYamahaTrackName(track_name, role, timbre_profile.korg_ch);
        const TimbreFamily fam = (timbre_profile.inferred.family != TimbreFamily::Unknown)
                                     ? timbre_profile.inferred.family
                                     : nameMatch.sub.family;
        const uint8_t low_floor = mv_trans_detail::lowFloorForFamily(fam);
        const bool is_mode0 = (opt.mode == MegaVoiceConversionMode::Mode0_Reference);
        const bool is_mega = (res.assessment.kind == ArticulationTrackKind::MegaVoiceGuitar ||
                              res.assessment.kind == ArticulationTrackKind::MegaVoiceBass ||
                              res.assessment.kind == ArticulationTrackKind::MegaVoiceUnverified);
        const bool is_sart = (res.assessment.kind == ArticulationTrackKind::SuperArticulation);
        const bool is_dedicated_fx = (res.assessment.kind == ArticulationTrackKind::DedicatedFxTrigger);
        const bool is_guitar_ntr = casm.has_casm && casm.ntr == 2;

        if (is_mega && !res.assessment.patch_zones_verified) {
            mv_trans_detail::addUniqueStr(res.diagnostic_codes, "STYLE_QUAL_MEGAVOICE_UNVERIFIED_PATCH_ZONES");
        }
        if (is_guitar_ntr) {
            res.guitar_mode_candidate = true;
            mv_trans_detail::addUniqueStr(res.diagnostic_codes, "STYLE_QUAL_SFF2_GUITAR_MODE");
        }

        auto pushLedger = [&](const NoteSpan& orig, const NoteSpan& dst,
                              ArticulationLayerClass layer, ArticulationOutcome outcome,
                              const char* reason) {
            if (!opt.record_per_event_ledger) return;
            ArticulationLedgerEntry e{};
            e.section = section;
            e.src_ch = src_ch;
            e.src_tick = orig.on_tick;
            e.src_pitch = orig.pitch;
            e.src_vel = orig.vel;
            e.dst_pitch = dst.pitch;
            e.dst_vel = dst.vel;
            e.dst_dur_ticks = (dst.off_tick > dst.on_tick) ? (dst.off_tick - dst.on_tick) : 0u;
            e.layer = layer;
            e.outcome = outcome;
            e.reason = reason;
            res.ledger.push_back(std::move(e));
        };

        // Phase 7 (P1-6): Pass-2 idempotence guard.
        // Detects already-translated MegaVoice tracks via BOTH the in-memory `megavoice_translated`
        // NoteSpan flag AND post-translation distribution invariants (zero FX/keyswitch notes,
        // zero vel <= 37 Open Soft/Med triggers, zero vel >= 107 slide/harmonic triggers, and zero
        // long-duration vel <= 51 raw open notes — works even after an SMF round-trip!).
        bool already_translated_megavoice = false;
        if (is_mega && !is_mode0 && !notes.empty()) {
            size_t valid_ct = 0;
            size_t flagged_ct = 0;
            bool has_raw_mv_signature = false;
            const uint8_t high_fx_cut =
                (res.assessment.kind == ArticulationTrackKind::MegaVoiceGuitar) ? 84u
                : (res.assessment.kind == ArticulationTrackKind::MegaVoiceBass) ? 72u
                                                                                : 96u;
            for (const auto& orig : notes) {
                if (orig.pitch > 127 || orig.vel == 0 || orig.vel > 127 ||
                    orig.on_tick == std::numeric_limits<uint32_t>::max()) {
                    continue;
                }
                ++valid_ct;
                if (orig.megavoice_translated) ++flagged_ct;
                const uint32_t dur = (orig.off_tick > orig.on_tick) ? (orig.off_tick - orig.on_tick) : 1u;
                if (orig.pitch <= kChordEventNoteMax ||
                    orig.pitch < low_floor ||
                    orig.pitch >= high_fx_cut ||
                    orig.vel <= 37u ||
                    orig.vel >= 107u ||
                    (orig.vel <= 51u && dur > mute_max_dur)) {
                    has_raw_mv_signature = true;
                }
            }
            if (valid_ct > 0 && (flagged_ct == valid_ct || !has_raw_mv_signature)) {
                already_translated_megavoice = true;
            }
        }

        std::vector<detail::TrackedNote> tracked;
        tracked.reserve(notes.size());

        for (auto orig : notes) {
            if (orig.pitch > 127 || orig.vel == 0 || orig.vel > 127 ||
                orig.on_tick == std::numeric_limits<uint32_t>::max()) {
                continue;
            }
            if (orig.off_tick <= orig.on_tick) orig.off_tick = orig.on_tick + 1u;
            ++res.input_note_count;

            // 1. Mandatory 0..11 Korg Chord-Event Band strip (applies in ALL modes incl. Mode 0!)
            if (orig.pitch <= kChordEventNoteMax) {
                ++res.chord_band_stripped;
                pushLedger(orig, NoteSpan{}, ArticulationLayerClass::KorgChordBandTrigger,
                           ArticulationOutcome::MegaVoiceFxSuppressed, "korg_chord_event_band_0_11");
                continue;
            }

            if (already_translated_megavoice) {
                NoteSpan kept = orig;
                kept.megavoice_translated = true;
                ++res.playable_preserved;
                pushLedger(orig, kept, ArticulationLayerClass::PlayableOpenMedium,
                           ArticulationOutcome::PreservedUnchanged, "megavoice_already_translated_idempotent");
                tracked.push_back({kept, kept.vel});
                continue;
            }

            // 2. Dedicated FX Trigger Track (e.g., "StGt FX")
            if (is_dedicated_fx) {
                const ArticulationLayerClass lyr = (orig.pitch >= 108)
                                                       ? ArticulationLayerClass::FretNoiseFxKey
                                                       : ArticulationLayerClass::StrumBodyFxKey;
                if (is_mode0) {
                    ++res.mode0_flagged;
                    pushLedger(orig, orig, lyr, ArticulationOutcome::Mode0FlaggedUntranslated,
                               "megavoice_fx_untranslated_in_mode0");
                    tracked.push_back({orig, orig.vel});
                } else if (opt.mode == MegaVoiceConversionMode::ModeB_Intelligent &&
                           opt.allow_percussion_fx_retention) {
                    NoteSpan pfx = orig;
                    pfx.vel = std::min<uint8_t>(orig.vel, 30u);
                    res.retained_percussion_fx.push_back(pfx);
                    pushLedger(orig, pfx, lyr, ArticulationOutcome::MegaVoiceRetainedAsPercussion,
                               "megavoice_retained_as_percussion");
                } else {
                    ++res.fx_suppressed;
                    pushLedger(orig, NoteSpan{}, lyr, ArticulationOutcome::MegaVoiceFxSuppressed,
                               "dedicated_fx_trigger_track_suppressed");
                }
                continue;
            }

            // 3. MODE_0_REFERENCE: preserve ALL playable pitches & velocities 100% bit-exact,
            //    flag FX keys transparently instead of silent deletion!
            if (is_mode0) {
                const bool is_guitar_fx = (res.assessment.kind == ArticulationTrackKind::MegaVoiceGuitar) &&
                                          (orig.pitch >= 84 || orig.pitch < low_floor);
                const bool is_bass_fx = (res.assessment.kind == ArticulationTrackKind::MegaVoiceBass) &&
                                        (orig.pitch >= 72 || orig.pitch < low_floor);
                const bool is_sart_ks = is_sart && (orig.pitch < low_floor);
                if (is_guitar_fx || is_bass_fx || is_sart_ks) {
                    const ArticulationLayerClass lyr =
                        (orig.pitch < low_floor) ? ArticulationLayerClass::LowKeyswitchTrigger
                        : (orig.pitch >= 108)    ? ArticulationLayerClass::FretNoiseFxKey
                        : is_bass_fx             ? ArticulationLayerClass::BassNoiseFxKey
                                                 : ArticulationLayerClass::StrumBodyFxKey;
                    ++res.mode0_flagged;
                    pushLedger(orig, orig, lyr, ArticulationOutcome::Mode0FlaggedUntranslated,
                               "megavoice_fx_untranslated_in_mode0");
                } else {
                    ++res.playable_preserved;
                    if (is_mega) {
                        mv_trans_detail::addUniqueStr(res.diagnostic_codes,
                                                      "STYLE_QUAL_MEGAVOICE_VEL_REQUIRES_TRANSLATION");
                    }
                    pushLedger(orig, orig, ArticulationLayerClass::PlayableOpenMedium,
                               ArticulationOutcome::PreservedUnchanged, "mode0_reference_preserved");
                }
                tracked.push_back({orig, orig.vel});
                continue;
            }

            // 4. Super Articulation (Mode A / Mode B): strip low keyswitches ONLY; preserve velocities!
            if (is_sart) {
                if (orig.pitch < low_floor) {
                    ++res.fx_suppressed;
                    pushLedger(orig, NoteSpan{}, ArticulationLayerClass::LowKeyswitchTrigger,
                               ArticulationOutcome::MegaVoiceFxSuppressed, "keyswitch_below_instrument_floor");
                    continue;
                }
                ++res.playable_preserved;
                pushLedger(orig, orig, ArticulationLayerClass::PlayableOpenMedium,
                           ArticulationOutcome::PreservedUnchanged, "sart_velocity_preserved");
                tracked.push_back({orig, orig.vel});
                continue;
            }

            // 5. MegaVoice Guitar / Bass / Unverified (Mode A / Mode B)
            if (is_mega) {
                // 5a. Low keyswitches (< floor)
                if (orig.pitch < low_floor) {
                    ++res.fx_suppressed;
                    pushLedger(orig, NoteSpan{}, ArticulationLayerClass::LowKeyswitchTrigger,
                               ArticulationOutcome::MegaVoiceFxSuppressed, "keyswitch_below_instrument_floor");
                    continue;
                }
                // 5b. High FX key zones:
                //     Guitar: C6..B7 (84..107) strum/body FX, >= C8 (108+) fret noise
                //     Bass:   >= C5 (72+) bass FX
                if (res.assessment.kind == ArticulationTrackKind::MegaVoiceGuitar && orig.pitch >= 84) {
                    const bool is_fret = (orig.pitch >= 108);
                    const ArticulationLayerClass lyr = is_fret ? ArticulationLayerClass::FretNoiseFxKey
                                                               : ArticulationLayerClass::StrumBodyFxKey;
                    if (opt.mode == MegaVoiceConversionMode::ModeB_Intelligent &&
                        opt.allow_percussion_fx_retention) {
                        NoteSpan pfx = orig;
                        pfx.vel = std::min<uint8_t>(orig.vel, 30u);
                        res.retained_percussion_fx.push_back(pfx);
                        pushLedger(orig, pfx, lyr, ArticulationOutcome::MegaVoiceRetainedAsPercussion,
                                   "megavoice_retained_as_percussion");
                    } else {
                        ++res.fx_suppressed;
                        pushLedger(orig, NoteSpan{}, lyr, ArticulationOutcome::MegaVoiceFxSuppressed,
                                   is_fret ? "megavoice_fret_noise_c8_plus" : "megavoice_strum_fx_c6_b7");
                    }
                    continue;
                }
                if (res.assessment.kind == ArticulationTrackKind::MegaVoiceBass && orig.pitch >= 72) {
                    ++res.fx_suppressed;
                    pushLedger(orig, NoteSpan{}, ArticulationLayerClass::BassNoiseFxKey,
                               ArticulationOutcome::MegaVoiceFxSuppressed, "megavoice_bass_fx_c5_plus");
                    continue;
                }
                if (res.assessment.kind == ArticulationTrackKind::MegaVoiceUnverified && orig.pitch >= 96) {
                    ++res.fx_suppressed;
                    pushLedger(orig, NoteSpan{}, ArticulationLayerClass::StrumBodyFxKey,
                               ArticulationOutcome::MegaVoiceFxSuppressed, "megavoice_unverified_high_fx");
                    continue;
                }

                // 5c. Playable Pitch Range Velocity-Layer Translation (ZERO playable notes deleted!)
                //     Crucially: vel 1..20 (Open Soft) is PRESERVED and normalized to [52..70]!
                NoteSpan dst = orig;
                dst.megavoice_translated = true;
                if (res.assessment.kind == ArticulationTrackKind::MegaVoiceGuitar) {
                    if (orig.vel <= 20) {
                        dst.vel = mv_trans_detail::lerpInt(orig.vel, 1, 20, 52, 70);
                        ++res.vel_normalized;
                        pushLedger(orig, dst, ArticulationLayerClass::PlayableOpenSoft,
                                   ArticulationOutcome::MegaVoiceVelocityNormalized, "open_soft_preserved_normalized");
                    } else if (orig.vel <= 40) {
                        dst.vel = mv_trans_detail::lerpInt(orig.vel, 21, 40, 71, 89);
                        ++res.vel_normalized;
                        pushLedger(orig, dst, ArticulationLayerClass::PlayableOpenMedium,
                                   ArticulationOutcome::MegaVoiceVelocityNormalized, "open_medium_normalized");
                    } else if (orig.vel <= 60) {
                        dst.vel = mv_trans_detail::lerpInt(orig.vel, 41, 60, 90, 106);
                        ++res.vel_normalized;
                        pushLedger(orig, dst, ArticulationLayerClass::PlayableOpenHard,
                                   ArticulationOutcome::MegaVoiceVelocityNormalized, "open_hard_normalized");
                    } else if (orig.vel <= 75) {
                        dst.vel = mv_trans_detail::lerpInt(orig.vel, 61, 75, 38, 48);
                        if (dst.off_tick - dst.on_tick > mute_max_dur) dst.off_tick = dst.on_tick + mute_max_dur;
                        ++res.articulations_remapped;
                        pushLedger(orig, dst, ArticulationLayerClass::PlayableDeadNote,
                                   ArticulationOutcome::MegaVoiceArticulationRemapped, "dead_or_mute_short_gate");
                    } else if (orig.vel <= 90) {
                        dst.vel = mv_trans_detail::lerpInt(orig.vel, 76, 90, 49, 58);
                        if (dst.off_tick - dst.on_tick > mute_max_dur) dst.off_tick = dst.on_tick + mute_max_dur;
                        ++res.articulations_remapped;
                        pushLedger(orig, dst, ArticulationLayerClass::PlayableMute,
                                   ArticulationOutcome::MegaVoiceArticulationRemapped, "dead_or_mute_short_gate");
                    } else if (orig.vel <= 105) {
                        dst.vel = mv_trans_detail::lerpInt(orig.vel, 91, 105, 56, 74);
                        ++res.articulations_remapped;
                        pushLedger(orig, dst, ArticulationLayerClass::PlayableHammerPull,
                                   ArticulationOutcome::MegaVoiceArticulationRemapped, "hammer_pull_legato_vel");
                    } else if (orig.vel <= 120) {
                        dst.vel = mv_trans_detail::lerpInt(orig.vel, 106, 120, 48, 64);
                        ++res.articulations_remapped;
                        pushLedger(orig, dst, ArticulationLayerClass::PlayableSlide,
                                   ArticulationOutcome::MegaVoiceArticulationRemapped, "slide_attenuated");
                    } else {
                        dst.vel = mv_trans_detail::lerpInt(orig.vel, 121, 127, 44, 58);
                        ++res.articulations_remapped;
                        pushLedger(orig, dst, ArticulationLayerClass::PlayableHarmonic,
                                   ArticulationOutcome::MegaVoiceArticulationRemapped, "harmonic_attenuated");
                    }
                } else {
                    // Bass MegaVoice / Unverified MegaVoice: preserve ALL playable notes including vel 1..20!
                    if (orig.vel <= 60) {
                        dst.vel = mv_trans_detail::lerpInt(orig.vel, 1, 60, 56, 104);
                        ++res.vel_normalized;
                        pushLedger(orig, dst, ArticulationLayerClass::UnverifiedVelocityZone,
                                   ArticulationOutcome::MegaVoiceVelocityNormalized, "bass_or_unverified_open_normalized");
                    } else if (orig.vel <= 90) {
                        dst.vel = mv_trans_detail::lerpInt(orig.vel, 61, 90, 38, 56);
                        if (dst.off_tick - dst.on_tick > mute_max_dur) dst.off_tick = dst.on_tick + mute_max_dur;
                        ++res.articulations_remapped;
                        pushLedger(orig, dst, ArticulationLayerClass::UnverifiedVelocityZone,
                                   ArticulationOutcome::MegaVoiceArticulationRemapped, "bass_or_unverified_mute_attenuated");
                    } else if (orig.vel <= 105) {
                        dst.vel = mv_trans_detail::lerpInt(orig.vel, 91, 105, 52, 66);
                        if (res.assessment.kind == ArticulationTrackKind::MegaVoiceBass && dst.pitch > 67) {
                            dst.pitch = static_cast<uint8_t>(dst.pitch - 12);
                        }
                        ++res.articulations_remapped;
                        pushLedger(orig, dst, ArticulationLayerClass::UnverifiedVelocityZone,
                                   ArticulationOutcome::MegaVoiceArticulationRemapped, "bass_or_unverified_articulation_remapped");
                    } else {
                        dst.vel = mv_trans_detail::lerpInt(orig.vel, 106, 127, 44, 62);
                        ++res.articulations_remapped;
                        pushLedger(orig, dst, ArticulationLayerClass::UnverifiedVelocityZone,
                                   ArticulationOutcome::MegaVoiceArticulationRemapped, "bass_or_unverified_high_vel_attenuated");
                    }
                }
                tracked.push_back({dst, orig.vel});
                continue;
            }

            // 6. Standard / Vetoed Melodic Track: untouched
            ++res.playable_preserved;
            pushLedger(orig, orig, ArticulationLayerClass::PlayableOpenMedium,
                       ArticulationOutcome::PreservedUnchanged, "standard_melodic_preserved");
            tracked.push_back({orig, orig.vel});
        }

        // SFF2 Guitar (NTR == 2) translator in Mode A/B (disabled in Mode 0 Reference!)
        if (is_guitar_ntr && !is_mode0 && opt.apply_sff2_guitar_translator && !is_dedicated_fx) {
            SanitizeOptions gopt{};
            gopt.ppqn = safe_ppqn;
            gopt.tempo_mpqn = opt.tempo_mpqn ? opt.tempo_mpqn : 500000u;
            SanitizeStats gstats{};
            detail::applySff2GuitarTranslator(tracked, casm, gopt, gstats);
            res.guitar_voices_trimmed = gstats.guitar_voices_trimmed;
            res.guitar_span_folded = gstats.guitar_span_folded;
        }

        if (is_mega && !is_mode0) {
            if (res.vel_normalized > 0 || res.articulations_remapped > 0) {
                mv_trans_detail::addUniqueStr(res.diagnostic_codes, "STYLE_QUAL_MEGAVOICE_VEL_ZONES");
            }
            if (res.fx_suppressed > 0) {
                mv_trans_detail::addUniqueStr(res.diagnostic_codes, "STYLE_QUAL_MEGAVOICE_FX_KEYS");
            }
        } else if (is_sart && !is_mode0) {
            mv_trans_detail::addUniqueStr(res.diagnostic_codes, "STYLE_QUAL_SART_ARTICULATION");
        } else if (res.chord_band_stripped > 0 || (is_dedicated_fx && !is_mode0)) {
            mv_trans_detail::addUniqueStr(res.diagnostic_codes, "STYLE_QUAL_MEGAVOICE_FX_KEYS");
        }

        res.notes.reserve(tracked.size());
        for (const auto& item : tracked) {
            res.notes.push_back(item.note);
        }
        return res;
    } catch (...) {
        return res;
    }
}

} // namespace ai_arranger::exporters::korg::quality

#endif // AI_ARRANGER_EXPORTERS_KORG_MEGAVOICE_TRANSLATOR_H
