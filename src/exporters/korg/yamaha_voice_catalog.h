#ifndef AI_ARRANGER_EXPORTERS_KORG_YAMAHA_VOICE_CATALOG_H
#define AI_ARRANGER_EXPORTERS_KORG_YAMAHA_VOICE_CATALOG_H

#include "engine/uasf/types.h"
#include "exporters/korg/korg_style_smf.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

// Phase 7 (P7-M3): Single Source of Truth for Yamaha Bank Taxonomy,
// Primary-Doc Verified Yamaha Voice Catalog, Curated Track-Name Abbreviation
// Lexicon, Instrument-Family Compatibility Matrix & Calibrated MatchClass Tiers.
//
// Boundaries & Governance:
//   * Header-only portable C++20; zero JUCE/GUI/src/media dependencies.
//   * 100% deterministic, offline, strictly read-only.
//   * Zero fabricated bank/program numbers: every entry in yamahaVerifiedCatalog()
//     is verified from official Yamaha GM/XG/Genos/Tyros Data Lists.
//   * HARD PROHIBITION: MSB=8, MSB=63, MSB=62, and unknown private banks are
//     STRICTLY NON-GM and MUST NEVER be passed to GM Program Change classification.

namespace ai_arranger::exporters::korg::quality {

// ── TimbreFamily Taxonomy (22 families, shared across profiler/matcher/allocator) ──

enum class TimbreFamily : uint8_t {
    Unknown = 0,
    Piano,
    ElectricPiano,
    Organ,
    Accordion,
    AcousticGuitar,
    ElectricGuitar,
    PluckedStrings,
    AcousticBass,
    ElectricBass,
    SynthBass,
    Strings,
    ChoirPad,
    SynthPad,
    Brass,
    SaxReed,
    FlutePipe,
    SynthLead,
    MalletPerc,
    EthnicMelodic,
    DrumKit,
    PercussionKit
};

inline constexpr uint8_t kTimbreFamilyCount = 22;

inline constexpr const char* timbreFamilyName(TimbreFamily family) noexcept {
    switch (family) {
        case TimbreFamily::Unknown:        return "Unidentified";
        case TimbreFamily::Piano:          return "Piano";
        case TimbreFamily::ElectricPiano:  return "Electric Piano";
        case TimbreFamily::Organ:          return "Organ";
        case TimbreFamily::Accordion:      return "Accordion";
        case TimbreFamily::AcousticGuitar: return "Acoustic Guitar";
        case TimbreFamily::ElectricGuitar: return "Electric Guitar";
        case TimbreFamily::PluckedStrings: return "Plucked Strings";
        case TimbreFamily::AcousticBass:   return "Acoustic Bass";
        case TimbreFamily::ElectricBass:   return "Electric Bass";
        case TimbreFamily::SynthBass:      return "Synth Bass";
        case TimbreFamily::Strings:        return "Strings";
        case TimbreFamily::ChoirPad:       return "Choir / Vocal Pad";
        case TimbreFamily::SynthPad:       return "Synth Pad";
        case TimbreFamily::Brass:          return "Brass";
        case TimbreFamily::SaxReed:        return "Sax / Reed";
        case TimbreFamily::FlutePipe:      return "Flute / Pipe";
        case TimbreFamily::SynthLead:      return "Synth Lead";
        case TimbreFamily::MalletPerc:     return "Mallet / Chromatic Perc";
        case TimbreFamily::EthnicMelodic:  return "Ethnic Melodic";
        case TimbreFamily::DrumKit:        return "Drum Kit";
        case TimbreFamily::PercussionKit:  return "Percussion Kit";
    }
    return "Unidentified";
}

inline constexpr bool isPercussiveTimbreFamily(TimbreFamily family) noexcept {
    return family == TimbreFamily::DrumKit || family == TimbreFamily::PercussionKit;
}

inline constexpr bool isGuitarTimbreFamily(TimbreFamily family) noexcept {
    return family == TimbreFamily::AcousticGuitar || family == TimbreFamily::ElectricGuitar;
}

inline constexpr bool isBassTimbreFamily(TimbreFamily family) noexcept {
    return family == TimbreFamily::AcousticBass ||
           family == TimbreFamily::ElectricBass ||
           family == TimbreFamily::SynthBass;
}

inline constexpr uint32_t timbreFamilyBit(TimbreFamily family) noexcept {
    return 1u << static_cast<uint8_t>(family);
}

struct TimbreSubFamily {
    TimbreFamily family = TimbreFamily::Unknown;
    std::string  sub_family;          // e.g. "Steel Acoustic Guitar", "Finger Electric Bass", "Rhodes EP"
    bool         prefers_dnc = false; // true when source was S.Art/S.Art2/MegaVoice/Revo!
};

// ── Verification, Yamaha Bank Taxonomy, MatchClass & Compatibility Matrix ────

enum class VerificationStatus : uint8_t {
    PrimaryDocVerified       = 0, // Verified from official Yamaha/Korg Data List or GM/XG Spec
    CorpusObservedUnverified = 1, // Observed in documented corpus; per-PC sub-patch unverified
    SemanticCorroborated     = 2, // Curated Yamaha abbreviation/keyword + consistent signal/role
    UnknownUnverified        = 3, // Undocumented / private / conflicting — fail closed
};

inline constexpr const char* verificationStatusName(VerificationStatus s) noexcept {
    switch (s) {
        case VerificationStatus::PrimaryDocVerified:       return "PrimaryDocVerified";
        case VerificationStatus::CorpusObservedUnverified: return "CorpusObservedUnverified";
        case VerificationStatus::SemanticCorroborated:     return "SemanticCorroborated";
        case VerificationStatus::UnknownUnverified:        return "UnknownUnverified";
    }
    return "UnknownUnverified";
}

enum class YamahaBankClass : uint8_t {
    GmXgNormal           = 0, // MSB=0, LSB=0..127 (GM/XG PC-aligned)
    XgDrumKit            = 1, // MSB=127, LSB=0 (XG drum kit PC categories)
    GenosRevoDrumKit     = 2, // MSB=127, LSB=8 (verified Genos Data List Revo! Drums; non-GM PC)
    YamahaSfxPercKit     = 3, // MSB=126, LSB=0 or 8 (SFX / Revo! SFX kits; non-GM PC)
    GenosPanelMsb104     = 4, // MSB=104 (partially GM-like, NOT guaranteed 1:1!)
    YamahaNonGmMsb8      = 5, // MSB=8 (MegaVoice/S.Art/S.Art2/Panel — STRICTLY NON-GM PC!)
    CorpusMegaGuitar63   = 6, // MSB=63, LSB=120 (corpus-observed plucked MegaVoice; per-PC UNVERIFIED)
    CorpusMegaBass63     = 7, // MSB=63, LSB=60  (corpus-observed bass MegaVoice; per-PC UNVERIFIED)
    CorpusDrum62         = 8, // MSB=62, LSB=100 (corpus-observed drum kit; per-PC UNVERIFIED)
    Gm2MelodicOrDrum     = 9, // MSB=121 or MSB=120
    PrivateOrUnknown     = 10 // Any other MSB/LSB — fail closed
};

inline constexpr const char* yamahaBankClassName(YamahaBankClass bc) noexcept {
    switch (bc) {
        case YamahaBankClass::GmXgNormal:         return "GmXgNormal";
        case YamahaBankClass::XgDrumKit:          return "XgDrumKit";
        case YamahaBankClass::GenosRevoDrumKit:   return "GenosRevoDrumKit";
        case YamahaBankClass::YamahaSfxPercKit:   return "YamahaSfxPercKit";
        case YamahaBankClass::GenosPanelMsb104:   return "GenosPanelMsb104";
        case YamahaBankClass::YamahaNonGmMsb8:    return "YamahaNonGmMsb8";
        case YamahaBankClass::CorpusMegaGuitar63: return "CorpusMegaGuitar63";
        case YamahaBankClass::CorpusMegaBass63:   return "CorpusMegaBass63";
        case YamahaBankClass::CorpusDrum62:       return "CorpusDrum62";
        case YamahaBankClass::Gm2MelodicOrDrum:   return "Gm2MelodicOrDrum";
        case YamahaBankClass::PrivateOrUnknown:   return "PrivateOrUnknown";
    }
    return "PrivateOrUnknown";
}

inline constexpr YamahaBankClass classifyYamahaBank(int msb, int lsb) noexcept {
    if (msb < 0) return YamahaBankClass::PrivateOrUnknown;
    if (msb == 0) return YamahaBankClass::GmXgNormal;
    if (msb == 127) {
        if (lsb == 8) return YamahaBankClass::GenosRevoDrumKit;
        if (lsb == 0 || lsb < 0) return YamahaBankClass::XgDrumKit;
        return YamahaBankClass::XgDrumKit;
    }
    if (msb == 126) return YamahaBankClass::YamahaSfxPercKit;
    if (msb == 104) return YamahaBankClass::GenosPanelMsb104;
    if (msb == 8)   return YamahaBankClass::YamahaNonGmMsb8;
    if (msb == 63 && lsb == 120) return YamahaBankClass::CorpusMegaGuitar63;
    if (msb == 63 && lsb == 60)  return YamahaBankClass::CorpusMegaBass63;
    if (msb == 62 && lsb == 100) return YamahaBankClass::CorpusDrum62;
    if (msb == 121 || msb == 120) return YamahaBankClass::Gm2MelodicOrDrum;
    return YamahaBankClass::PrivateOrUnknown;
}

// Five-Tier Calibrated Sound Match Classification with Hard Score Ceilings.
enum class MatchClass : uint8_t {
    UserVerifiedOverride    = 0, // Score = 100
    ExactCatalog            = 1, // Score in [85..96] — REQUIRES PrimaryDocVerified source + target
    VerifiedSemanticFamily  = 2, // Score in [72..84] — NEVER >= 85, NEVER "EXACT"
    ApproximateSameFamily   = 3, // Score in [55..71]
    ExplicitSubstitute      = 4, // Score in [35..59] — NEVER >= 80, NEVER auto-selected
    UnknownUnverified       = 5, // Score in [0..34]  — ALWAYS UNRESOLVED
    UnsupportedArticulation = 6, // Score in [0..25]  — FX/trigger track, NEVER melodic
};

inline constexpr uint8_t maxScoreForMatchClass(MatchClass mc) noexcept {
    switch (mc) {
        case MatchClass::UserVerifiedOverride:    return 100;
        case MatchClass::ExactCatalog:            return 96;
        case MatchClass::VerifiedSemanticFamily:  return 84;
        case MatchClass::ApproximateSameFamily:   return 71;
        case MatchClass::ExplicitSubstitute:      return 59;
        case MatchClass::UnknownUnverified:       return 34;
        case MatchClass::UnsupportedArticulation: return 25;
    }
    return 0;
}

inline constexpr const char* matchClassStatusString(MatchClass mc) noexcept {
    switch (mc) {
        case MatchClass::UserVerifiedOverride:    return "USER_OVERRIDE";
        case MatchClass::ExactCatalog:            return "EXACT_CATALOG";
        case MatchClass::VerifiedSemanticFamily:  return "VERIFIED_SEMANTIC";
        case MatchClass::ApproximateSameFamily:   return "APPROX_SAME_FAMILY";
        case MatchClass::ExplicitSubstitute:      return "EXPLICIT_SUBSTITUTE";
        case MatchClass::UnknownUnverified:       return "UNKNOWN_UNVERIFIED";
        case MatchClass::UnsupportedArticulation: return "UNSUPPORTED_ARTICULATION";
    }
    return "UNKNOWN_UNVERIFIED";
}

inline constexpr bool isResolvedMatchStatus(std::string_view status) noexcept {
    return status == "USER_OVERRIDE" ||
           status == "EXACT" ||
           status == "EXACT_CATALOG" ||
           status == "VERIFIED_SEMANTIC" ||
           status == "APPROX" ||
           status == "APPROX_SAME_FAMILY" ||
           status == "GM2_FAMILY_FALLBACK";
}

// Canonical GM1/GM2 program (0..127) for each TimbreFamily, used for deterministic
// GM2_FAMILY_FALLBACK when a voice is outside the Pa5X-verified catalog.
inline constexpr uint8_t gm2FallbackProgramForFamily(TimbreFamily fam) noexcept {
    switch (fam) {
        case TimbreFamily::Piano:          return 0;   // Acoustic Grand Piano
        case TimbreFamily::ElectricPiano:  return 4;   // Electric Piano 1
        case TimbreFamily::Organ:          return 16;  // Drawbar Organ
        case TimbreFamily::Accordion:      return 21;  // Accordion
        case TimbreFamily::AcousticGuitar: return 25;  // Acoustic Guitar (steel)
        case TimbreFamily::ElectricGuitar: return 27;  // Electric Guitar (clean)
        case TimbreFamily::PluckedStrings: return 46;  // Orchestral Harp
        case TimbreFamily::AcousticBass:   return 32;  // Acoustic Bass
        case TimbreFamily::ElectricBass:   return 33;  // Electric Bass (finger)
        case TimbreFamily::SynthBass:      return 38;  // Synth Bass 1
        case TimbreFamily::Strings:        return 48;  // String Ensemble 1
        case TimbreFamily::ChoirPad:       return 52;  // Choir Aahs
        case TimbreFamily::SynthPad:       return 89;  // Warm Pad
        case TimbreFamily::Brass:          return 61;  // Brass Section
        case TimbreFamily::SaxReed:        return 66;  // Tenor Sax
        case TimbreFamily::FlutePipe:      return 73;  // Flute
        case TimbreFamily::SynthLead:      return 80;  // Lead 1 (square)
        case TimbreFamily::MalletPerc:     return 11;  // Vibraphone
        case TimbreFamily::EthnicMelodic:  return 104; // Sitar
        case TimbreFamily::DrumKit:        return 0;   // Standard Drum Kit (MSB=120)
        case TimbreFamily::PercussionKit:  return 0;   // Standard Perc/Drum Kit (MSB=120)
        case TimbreFamily::Unknown:        return 0;   // Acoustic Grand Piano
    }
    return 0;
}

enum class FamilyCompatibility : uint8_t {
    SameFamily           = 0,
    PermittedSubstitute  = 1,
    ForbiddenCrossFamily = 2,
};

// Strict Instrument-Family Compatibility Matrix (PHASE7_YAMAHA_VOICE_RESEARCH.md §4.2).
// Guitar -> Piano / EP / Pad / Strings / Brass / SaxReed is ALWAYS ForbiddenCrossFamily!
// Drum / Perc <-> Melodic is ALWAYS ForbiddenCrossFamily!
inline constexpr FamilyCompatibility evaluateFamilyCompatibility(TimbreFamily src, TimbreFamily dst) noexcept {
    if (src == TimbreFamily::Unknown || dst == TimbreFamily::Unknown) {
        return FamilyCompatibility::ForbiddenCrossFamily;
    }
    if (src == dst) {
        return FamilyCompatibility::SameFamily;
    }
    if (isPercussiveTimbreFamily(src) != isPercussiveTimbreFamily(dst)) {
        return FamilyCompatibility::ForbiddenCrossFamily;
    }
    switch (src) {
        case TimbreFamily::AcousticGuitar:
            if (dst == TimbreFamily::ElectricGuitar || dst == TimbreFamily::PluckedStrings) {
                return FamilyCompatibility::PermittedSubstitute;
            }
            return FamilyCompatibility::ForbiddenCrossFamily;
        case TimbreFamily::ElectricGuitar:
            if (dst == TimbreFamily::AcousticGuitar || dst == TimbreFamily::PluckedStrings) {
                return FamilyCompatibility::PermittedSubstitute;
            }
            return FamilyCompatibility::ForbiddenCrossFamily;
        case TimbreFamily::Piano:
            return (dst == TimbreFamily::ElectricPiano)
                       ? FamilyCompatibility::PermittedSubstitute
                       : FamilyCompatibility::ForbiddenCrossFamily;
        case TimbreFamily::ElectricPiano:
            return (dst == TimbreFamily::Piano || dst == TimbreFamily::Organ)
                       ? FamilyCompatibility::PermittedSubstitute
                       : FamilyCompatibility::ForbiddenCrossFamily;
        case TimbreFamily::Organ:
            return (dst == TimbreFamily::Accordion || dst == TimbreFamily::ElectricPiano)
                       ? FamilyCompatibility::PermittedSubstitute
                       : FamilyCompatibility::ForbiddenCrossFamily;
        case TimbreFamily::Accordion:
            return (dst == TimbreFamily::Organ)
                       ? FamilyCompatibility::PermittedSubstitute
                       : FamilyCompatibility::ForbiddenCrossFamily;
        case TimbreFamily::AcousticBass:
            return (dst == TimbreFamily::ElectricBass)
                       ? FamilyCompatibility::PermittedSubstitute
                       : FamilyCompatibility::ForbiddenCrossFamily;
        case TimbreFamily::ElectricBass:
            return (dst == TimbreFamily::AcousticBass || dst == TimbreFamily::SynthBass)
                       ? FamilyCompatibility::PermittedSubstitute
                       : FamilyCompatibility::ForbiddenCrossFamily;
        case TimbreFamily::SynthBass:
            return (dst == TimbreFamily::ElectricBass)
                       ? FamilyCompatibility::PermittedSubstitute
                       : FamilyCompatibility::ForbiddenCrossFamily;
        case TimbreFamily::Strings:
            return (dst == TimbreFamily::SynthPad || dst == TimbreFamily::ChoirPad)
                       ? FamilyCompatibility::PermittedSubstitute
                       : FamilyCompatibility::ForbiddenCrossFamily;
        case TimbreFamily::ChoirPad:
            return (dst == TimbreFamily::SynthPad || dst == TimbreFamily::Strings)
                       ? FamilyCompatibility::PermittedSubstitute
                       : FamilyCompatibility::ForbiddenCrossFamily;
        case TimbreFamily::SynthPad:
            return (dst == TimbreFamily::Strings || dst == TimbreFamily::ChoirPad || dst == TimbreFamily::SynthLead)
                       ? FamilyCompatibility::PermittedSubstitute
                       : FamilyCompatibility::ForbiddenCrossFamily;
        case TimbreFamily::Brass:
            return (dst == TimbreFamily::SaxReed)
                       ? FamilyCompatibility::PermittedSubstitute
                       : FamilyCompatibility::ForbiddenCrossFamily;
        case TimbreFamily::SaxReed:
            return (dst == TimbreFamily::FlutePipe || dst == TimbreFamily::Brass)
                       ? FamilyCompatibility::PermittedSubstitute
                       : FamilyCompatibility::ForbiddenCrossFamily;
        case TimbreFamily::FlutePipe:
            return (dst == TimbreFamily::SaxReed)
                       ? FamilyCompatibility::PermittedSubstitute
                       : FamilyCompatibility::ForbiddenCrossFamily;
        case TimbreFamily::SynthLead:
            return (dst == TimbreFamily::SynthPad)
                       ? FamilyCompatibility::PermittedSubstitute
                       : FamilyCompatibility::ForbiddenCrossFamily;
        case TimbreFamily::PluckedStrings:
            return (dst == TimbreFamily::AcousticGuitar || dst == TimbreFamily::MalletPerc)
                       ? FamilyCompatibility::PermittedSubstitute
                       : FamilyCompatibility::ForbiddenCrossFamily;
        case TimbreFamily::MalletPerc:
            return (dst == TimbreFamily::PluckedStrings)
                       ? FamilyCompatibility::PermittedSubstitute
                       : FamilyCompatibility::ForbiddenCrossFamily;
        case TimbreFamily::EthnicMelodic:
            return (dst == TimbreFamily::PluckedStrings)
                       ? FamilyCompatibility::PermittedSubstitute
                       : FamilyCompatibility::ForbiddenCrossFamily;
        case TimbreFamily::DrumKit:
            return (dst == TimbreFamily::PercussionKit)
                       ? FamilyCompatibility::PermittedSubstitute
                       : FamilyCompatibility::ForbiddenCrossFamily;
        case TimbreFamily::PercussionKit:
            return (dst == TimbreFamily::DrumKit)
                       ? FamilyCompatibility::PermittedSubstitute
                       : FamilyCompatibility::ForbiddenCrossFamily;
        case TimbreFamily::Unknown:
            return FamilyCompatibility::ForbiddenCrossFamily;
    }
    return FamilyCompatibility::ForbiddenCrossFamily;
}

// ── Primary-Source Verified Yamaha Voice Catalog (Strictly 0-Based PC) ───────

struct YamahaVoiceCatalogEntry {
    uint8_t            msb = 0;
    uint8_t            lsb = 0;
    uint8_t            pc  = 0; // Strictly 0-based (0..127)
    const char*        model_scope = "";
    const char*        voice_name = "";
    TimbreFamily       family = TimbreFamily::Unknown;
    const char*        sub_family = "";
    bool               is_megavoice = false;
    bool               is_sart = false;
    bool               is_drum_kit = false;
    uint8_t            pitch_min = 0;
    uint8_t            pitch_max = 127;
    VerificationStatus verification = VerificationStatus::UnknownUnverified;
    const char*        provenance_ref = "";
};

inline const std::vector<YamahaVoiceCatalogEntry>& yamahaVerifiedCatalog() {
    static const std::vector<YamahaVoiceCatalogEntry> kCatalog = {
        // ── MSB=8 Primary-Doc Verified Genos/Tyros MegaVoices & S.Art/S.Art2 (0-based PC) ──
        {8, 0,  1,  "Yamaha Genos/Tyros Data List", "Mega SteelGuitar",   TimbreFamily::AcousticGuitar, "Steel Acoustic Guitar", true,  false, false, 40, 88, VerificationStatus::PrimaryDocVerified, "Yamaha Data List (MSB=8 MegaVoice)"},
        {8, 0,  17, "Yamaha Genos/Tyros Data List", "Mega AcousticBass",  TimbreFamily::AcousticBass,   "Acoustic Upright Bass", true,  false, false, 24, 60, VerificationStatus::PrimaryDocVerified, "Yamaha Data List (MSB=8 MegaVoice)"},
        {8, 0,  24, "Yamaha Genos/Tyros Data List", "Mega NylonGuitar",   TimbreFamily::AcousticGuitar, "Nylon Acoustic Guitar", true,  false, false, 40, 88, VerificationStatus::PrimaryDocVerified, "Yamaha Data List (MSB=8 MegaVoice)"},
        {8, 32, 1,  "Yamaha Genos/Tyros Data List", "S.Art SteelGuitar",  TimbreFamily::AcousticGuitar, "Steel Acoustic Guitar", false, true,  false, 40, 88, VerificationStatus::PrimaryDocVerified, "Yamaha Data List (MSB=8 S.Art!)"},
        {8, 34, 0,  "Yamaha Genos/Tyros Data List", "S.Art NylonGuitar",  TimbreFamily::AcousticGuitar, "Nylon Acoustic Guitar", false, true,  false, 40, 88, VerificationStatus::PrimaryDocVerified, "Yamaha Data List (MSB=8 S.Art!)"},
        {8, 66, 65, "Yamaha Genos/Tyros Data List", "S.Art2 Trumpet",     TimbreFamily::Brass,          "Trumpet",               false, true,  false, 52, 84, VerificationStatus::PrimaryDocVerified, "Yamaha Data List (MSB=8 S.Art2!)"},
        {8, 65, 73, "Yamaha Genos/Tyros Data List", "S.Art2 Trombone",    TimbreFamily::Brass,          "Trombone",              false, true,  false, 40, 72, VerificationStatus::PrimaryDocVerified, "Yamaha Data List (MSB=8 S.Art2!)"},

        // ── MSB=104 Primary-Doc Verified Genos Main Presets (non-GM PC verified!) ──
        {104, 21, 0, "Yamaha Genos Data List", "CFX ConcertGrand", TimbreFamily::Piano, "Acoustic Grand Piano", false, false, false, 21, 108, VerificationStatus::PrimaryDocVerified, "Yamaha Genos Data List (MSB=104)"},
        {104, 22, 0, "Yamaha Genos Data List", "C7 StudioGrand",   TimbreFamily::Piano, "Acoustic Grand Piano", false, false, false, 21, 108, VerificationStatus::PrimaryDocVerified, "Yamaha Genos Data List (MSB=104)"},
        {104, 19, 5, "Yamaha Genos Data List", "CFX BalladMix1",   TimbreFamily::Piano, "Acoustic Grand Piano", false, false, false, 21, 108, VerificationStatus::PrimaryDocVerified, "Yamaha Genos Data List (MSB=104; 0-based PC=5 is Piano, NOT EP!)"},

        // ── MSB=127 LSB=0 Primary-Doc Verified Standard Yamaha XG Drum Kits (0-based PC) ──
        {127, 0,  0,  "Yamaha XG Data List", "Standard Kit 1 XG", TimbreFamily::DrumKit, "Standard Drum Kit",            false, false, true, 0, 127, VerificationStatus::PrimaryDocVerified, "Yamaha XG Data List (MSB=127/0 Drum Kit)"},
        {127, 0,  1,  "Yamaha XG Data List", "Standard Kit 2 XG", TimbreFamily::DrumKit, "Standard Drum Kit",            false, false, true, 0, 127, VerificationStatus::PrimaryDocVerified, "Yamaha XG Data List (MSB=127/0 Drum Kit)"},
        {127, 0,  8,  "Yamaha XG Data List", "Room Kit XG",       TimbreFamily::DrumKit, "Room Drum Kit",                false, false, true, 0, 127, VerificationStatus::PrimaryDocVerified, "Yamaha XG Data List (MSB=127/0 Drum Kit)"},
        {127, 0, 16,  "Yamaha XG Data List", "Rock Kit XG",       TimbreFamily::DrumKit, "Rock / Power Drum Kit",        false, false, true, 0, 127, VerificationStatus::PrimaryDocVerified, "Yamaha XG Data List (MSB=127/0 Drum Kit)"},
        {127, 0, 24,  "Yamaha XG Data List", "Electro Kit XG",    TimbreFamily::DrumKit, "Electronic / Analog Drum Kit", false, false, true, 0, 127, VerificationStatus::PrimaryDocVerified, "Yamaha XG Data List (MSB=127/0 Drum Kit)"},
        {127, 0, 25,  "Yamaha XG Data List", "Analog Kit XG",     TimbreFamily::DrumKit, "Electronic / Analog Drum Kit", false, false, true, 0, 127, VerificationStatus::PrimaryDocVerified, "Yamaha XG Data List (MSB=127/0 Drum Kit)"},
        {127, 0, 32,  "Yamaha XG Data List", "Jazz Kit XG",       TimbreFamily::DrumKit, "Jazz Drum Kit",                false, false, true, 0, 127, VerificationStatus::PrimaryDocVerified, "Yamaha XG Data List (MSB=127/0 Drum Kit)"},
        {127, 0, 40,  "Yamaha XG Data List", "Brush Kit XG",      TimbreFamily::DrumKit, "Brush Drum Kit",               false, false, true, 0, 127, VerificationStatus::PrimaryDocVerified, "Yamaha XG Data List (MSB=127/0 Drum Kit)"},
        {127, 0, 48,  "Yamaha XG Data List", "Symphony Kit XG",   TimbreFamily::DrumKit, "Orchestra / Latin Kit",        false, false, true, 0, 127, VerificationStatus::PrimaryDocVerified, "Yamaha XG Data List (MSB=127/0 Drum Kit)"},

        // ── MSB=127/126 LSB=8 Primary-Doc Verified Genos Revo! Drum & SFX Kits (0-based PC) ──
        {127, 8, 17, "Yamaha Genos Data List", "Revo! RockDrumKit",   TimbreFamily::DrumKit,       "Rock / Power Drum Kit", false, false, true, 0, 127, VerificationStatus::PrimaryDocVerified, "Yamaha Genos Data List (MSB=127/8 Revo!)"},
        {127, 8, 73, "Yamaha Genos Data List", "Revo! PopDrumKit",    TimbreFamily::DrumKit,       "Standard Pop Drum Kit", false, false, true, 0, 127, VerificationStatus::PrimaryDocVerified, "Yamaha Genos Data List (MSB=127/8 Revo!)"},
        {126, 8, 42, "Yamaha Genos Data List", "Revo! AfroCubanKit",  TimbreFamily::PercussionKit, "Latin Percussion Kit",  false, false, true, 0, 127, VerificationStatus::PrimaryDocVerified, "Yamaha Genos Data List (MSB=126/8 Revo! SFX)"},

        // ── MSB=0 Primary-Doc Verified XG Variation Panel Voices ──
        {0, 113, 6,  "Yamaha Genos/XG Data List", "GrandHarpsichord", TimbreFamily::Piano,          "Harpsichord",           false, false, false, 29, 89, VerificationStatus::PrimaryDocVerified, "Yamaha XG Variation Data List"},
        {0, 117, 25, "Yamaha Genos/XG Data List", "Live! SteelGuitar",TimbreFamily::AcousticGuitar, "Steel Acoustic Guitar", false, false, false, 40, 88, VerificationStatus::PrimaryDocVerified, "Yamaha XG Variation Data List"},
        {0, 117, 27, "Yamaha Genos/XG Data List", "60sClean",         TimbreFamily::ElectricGuitar, "Clean Electric Guitar", false, false, false, 40, 88, VerificationStatus::PrimaryDocVerified, "Yamaha XG Variation Data List"},
        {0, 117, 57, "Yamaha Genos/XG Data List", "Trombone",         TimbreFamily::Brass,          "Trombone",              false, false, false, 40, 72, VerificationStatus::PrimaryDocVerified, "Yamaha XG Variation Data List"},
        {0, 112, 50, "Yamaha Genos/XG Data List", "Strings",          TimbreFamily::Strings,        "String Ensemble",       false, false, false, 36, 96, VerificationStatus::PrimaryDocVerified, "Yamaha XG Variation Data List"},
        {0, 112, 0,  "Yamaha Genos/XG Data List", "GrandPiano XG",    TimbreFamily::Piano,          "Acoustic Grand Piano",  false, false, false, 21, 108, VerificationStatus::PrimaryDocVerified, "Yamaha XG Variation Data List"},
        {0, 112, 4,  "Yamaha Genos/XG Data List", "SuitcaseEP XG",    TimbreFamily::ElectricPiano,  "Rhodes EP",             false, false, false, 28, 103, VerificationStatus::PrimaryDocVerified, "Yamaha XG Variation Data List"},
        {0, 112, 16, "Yamaha Genos/XG Data List", "JazzOrgan XG",     TimbreFamily::Organ,          "Drawbar Organ",         false, false, false, 36, 96, VerificationStatus::PrimaryDocVerified, "Yamaha XG Variation Data List"},
        {0, 112, 24, "Yamaha Genos/XG Data List", "ClassicalGtr XG",  TimbreFamily::AcousticGuitar, "Nylon Acoustic Guitar",      false, false, false, 40, 88, VerificationStatus::PrimaryDocVerified, "Yamaha XG Variation Data List"},
        {0, 112, 29, "Yamaha Genos/XG Data List", "OverdriveGtr XG",  TimbreFamily::ElectricGuitar, "Overdriven Electric Guitar", false, false, false, 40, 88, VerificationStatus::PrimaryDocVerified, "Yamaha XG Variation Data List"},
        {0, 112, 30, "Yamaha Genos/XG Data List", "DistortionGtr XG", TimbreFamily::ElectricGuitar, "Distortion Electric Guitar", false, false, false, 40, 88, VerificationStatus::PrimaryDocVerified, "Yamaha XG Variation Data List"},
        {0, 112, 33, "Yamaha Genos/XG Data List", "FingerBass XG",    TimbreFamily::ElectricBass,   "Finger Electric Bass",       false, false, false, 28, 67, VerificationStatus::PrimaryDocVerified, "Yamaha XG Variation Data List"},
        {0, 112, 34, "Yamaha Genos/XG Data List", "PickBass XG",      TimbreFamily::ElectricBass,   "Pick Electric Bass",         false, false, false, 28, 67, VerificationStatus::PrimaryDocVerified, "Yamaha XG Variation Data List"},
        {0, 112, 35, "Yamaha Genos/XG Data List", "FretlessBass XG",  TimbreFamily::ElectricBass,   "Fretless Electric Bass",     false, false, false, 28, 67, VerificationStatus::PrimaryDocVerified, "Yamaha XG Variation Data List"},
        {0, 112, 48, "Yamaha Genos/XG Data List", "Live! Strings",    TimbreFamily::Strings,        "String Ensemble",            false, false, false, 36, 96, VerificationStatus::PrimaryDocVerified, "Yamaha XG Variation Data List"},
        {0, 112, 60, "Yamaha Genos/XG Data List", "FrenchHorn XG",    TimbreFamily::Brass,          "French Horn",                false, false, false, 41, 77, VerificationStatus::PrimaryDocVerified, "Yamaha XG Variation Data List"},
        {0, 112, 61, "Yamaha Genos/XG Data List", "BrassSection XG",  TimbreFamily::Brass,          "Brass Section",              false, false, false, 40, 84, VerificationStatus::PrimaryDocVerified, "Yamaha XG Variation Data List"},
        {0, 112, 66, "Yamaha Genos/XG Data List", "TenorSax XG",      TimbreFamily::SaxReed,        "Tenor Sax",                  false, false, false, 44, 80, VerificationStatus::PrimaryDocVerified, "Yamaha XG Variation Data List"},
        {0, 112, 73, "Yamaha Genos/XG Data List", "Sweet! Flute",     TimbreFamily::FlutePipe,      "Flute",                      false, false, false, 60, 96, VerificationStatus::PrimaryDocVerified, "Yamaha XG Variation Data List"},
        {0, 112, 88, "Yamaha Genos/XG Data List", "Fantasia XG",      TimbreFamily::SynthPad,       "New Age Pad",                false, false, false, 36, 96, VerificationStatus::PrimaryDocVerified, "Yamaha XG Variation Data List"},
        {0, 112, 89, "Yamaha Genos/XG Data List", "WarmPad XG",       TimbreFamily::SynthPad,       "Warm Pad",                   false, false, false, 36, 96, VerificationStatus::PrimaryDocVerified, "Yamaha XG Variation Data List"},
        {0, 112, 98, "Yamaha Genos/XG Data List", "Crystal XG",       TimbreFamily::SynthPad,       "Crystal Pad",                false, false, false, 36, 96, VerificationStatus::PrimaryDocVerified, "Yamaha XG Variation Data List"},
    };
    return kCatalog;
}

inline const YamahaVoiceCatalogEntry* lookupVerifiedYamahaVoice(int msb, int lsb, int pc) noexcept {
    if (msb < 0 || msb > 127 || lsb < 0 || lsb > 127 || pc < 0 || pc > 127) {
        return nullptr;
    }
    for (const auto& entry : yamahaVerifiedCatalog()) {
        if (entry.msb == static_cast<uint8_t>(msb) &&
            entry.lsb == static_cast<uint8_t>(lsb) &&
            entry.pc  == static_cast<uint8_t>(pc)) {
            return &entry;
        }
    }
    return nullptr;
}

struct VoiceIdentityEvidence {
    YamahaBankClass    bank_class = YamahaBankClass::PrivateOrUnknown;
    VerificationStatus verification = VerificationStatus::UnknownUnverified;
    TimbreFamily       catalog_family = TimbreFamily::Unknown;
    TimbreFamily       name_family = TimbreFamily::Unknown;
    TimbreFamily       signal_family = TimbreFamily::Unknown;
    bool               signal_conflict = false;
    bool               is_fx_only_track = false;
    bool               is_catalog_megavoice = false;
    bool               is_catalog_sart = false;
    std::string        conflict_detail;
    uint8_t            propagated_from_src = 255;  // P7.1-M3: donor src channel of a same-tuple propagation (255 = none)
};

// ── Safe Tokenizer & Unified Yamaha Track-Name Abbreviation Lexicon ──────────

namespace yamaha_lex_detail {

inline bool isAsciiAlpha(char c) noexcept {
    const unsigned char uc = static_cast<unsigned char>(c);
    return (uc >= 'A' && uc <= 'Z') || (uc >= 'a' && uc <= 'z');
}

inline bool isAsciiDigit(char c) noexcept {
    const unsigned char uc = static_cast<unsigned char>(c);
    return uc >= '0' && uc <= '9';
}

inline bool isAsciiAlnum(char c) noexcept {
    return isAsciiAlpha(c) || isAsciiDigit(c);
}

inline char lowerAsciiChar(char c) noexcept {
    return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
}

inline bool isAsciiUpper(char c) noexcept {
    const unsigned char uc = static_cast<unsigned char>(c);
    return uc >= 'A' && uc <= 'Z';
}

inline bool isAsciiLower(char c) noexcept {
    const unsigned char uc = static_cast<unsigned char>(c);
    return uc >= 'a' && uc <= 'z';
}

inline std::vector<std::string> tokenizeSafeWords(std::string_view input) {
    std::vector<std::string> tokens;
    auto pushUnique = [&](std::string tok) {
        if (tok.empty()) return;
        if (std::find(tokens.begin(), tokens.end(), tok) == tokens.end()) {
            tokens.push_back(std::move(tok));
        }
    };
    auto pushWithAlphaPrefix = [&](std::string tok) {
        if (tok.empty()) return;
        size_t alpha_len = 0;
        while (alpha_len < tok.size() && isAsciiLower(tok[alpha_len])) ++alpha_len;
        bool trailing_digits = (alpha_len >= 2 && alpha_len < tok.size());
        if (trailing_digits) {
            for (size_t d = alpha_len; d < tok.size(); ++d) {
                if (!isAsciiDigit(tok[d])) { trailing_digits = false; break; }
            }
        }
        std::string alpha_prefix = trailing_digits ? tok.substr(0, alpha_len) : std::string{};
        pushUnique(std::move(tok));
        if (!alpha_prefix.empty()) pushUnique(std::move(alpha_prefix));
    };

    size_t i = 0;
    const size_t n = input.size();
    while (i < n) {
        while (i < n && !isAsciiAlnum(input[i])) ++i;
        if (i >= n) break;
        const size_t start = i;
        while (i < n && (isAsciiAlnum(input[i]) || input[i] == '.')) ++i;
        size_t end = i;
        while (end > start && input[end - 1] == '.') --end;
        const std::string_view rawChunk = input.substr(start, end - start);

        std::string lowerChunk;
        lowerChunk.reserve(rawChunk.size());
        for (char c : rawChunk) lowerChunk.push_back(lowerAsciiChar(c));
        pushWithAlphaPrefix(std::move(lowerChunk));

        size_t p = 0;
        while (p < rawChunk.size()) {
            while (p < rawChunk.size() && rawChunk[p] == '.') ++p;
            const size_t subStart = p;
            while (p < rawChunk.size() && rawChunk[p] != '.') ++p;
            const std::string_view sub = rawChunk.substr(subStart, p - subStart);
            if (sub.empty()) continue;

            std::string lowerSub;
            lowerSub.reserve(sub.size());
            for (char c : sub) lowerSub.push_back(lowerAsciiChar(c));
            pushWithAlphaPrefix(std::move(lowerSub));

            size_t wStart = 0;
            for (size_t k = 1; k < sub.size(); ++k) {
                const bool prevLower = isAsciiLower(sub[k - 1]);
                const bool curUpper  = isAsciiUpper(sub[k]);
                const bool nextLower = (k + 1 < sub.size()) && isAsciiLower(sub[k + 1]);
                const bool acronymEnd = isAsciiUpper(sub[k - 1]) && curUpper && nextLower;
                if ((prevLower && curUpper) || acronymEnd) {
                    std::string word;
                    word.reserve(k - wStart);
                    for (size_t j = wStart; j < k; ++j) word.push_back(lowerAsciiChar(sub[j]));
                    pushWithAlphaPrefix(std::move(word));
                    wStart = k;
                }
            }
            if (wStart > 0 && wStart < sub.size()) {
                std::string word;
                word.reserve(sub.size() - wStart);
                for (size_t j = wStart; j < sub.size(); ++j) word.push_back(lowerAsciiChar(sub[j]));
                pushWithAlphaPrefix(std::move(word));
            }
        }
    }
    return tokens;
}

inline bool hasToken(const std::vector<std::string>& tokens, std::string_view exact) noexcept {
    for (const auto& t : tokens) {
        if (t == exact) return true;
    }
    return false;
}

inline bool hasAnyToken(const std::vector<std::string>& tokens,
                        std::initializer_list<const char*> candidates) noexcept {
    for (const char* c : candidates) {
        if (hasToken(tokens, c)) return true;
    }
    return false;
}

inline bool isGenericTrackName(const std::vector<std::string>& tokens) noexcept {
    if (tokens.empty()) return true;
    static constexpr std::array<const char*, 21> kGeneric = {
        "chord", "chord1", "chord2", "chord3", "chord4",
        "phrase", "phrase1", "phrase2",
        "part", "part1", "part2", "part14",
        "track", "channel", "ch",
        "acc", "acc1", "acc2", "acc3", "acc4", "acc5"
    };
    for (const auto& t : tokens) {
        bool isGen = false;
        for (const char* g : kGeneric) {
            if (t == g) { isGen = true; break; }
        }
        if (isGen) continue;
        bool allDigits = true;
        for (char c : t) {
            if (!isAsciiDigit(c)) { allDigits = false; break; }
        }
        if (allDigits) continue;
        return false;
    }
    return true;
}

inline bool nameSuggestsDncOrArticulation(const std::vector<std::string>& tokens) noexcept {
    return hasAnyToken(tokens, {
        "dnc", "dn1", "dn2", "dn3", "s.art", "s.art2", "sart", "sa2",
        "mega", "megavoice", "revo", "superart", "rx"
    });
}

} // namespace yamaha_lex_detail

// P7.1-M3: true for "", "Channel 5", "Track 3", "Ch 2", "Part 14", "Acc 1", digits only (synthesized fallback names).
inline bool isGenericYamahaTrackName(std::string_view name) {
    return yamaha_lex_detail::isGenericTrackName(yamaha_lex_detail::tokenizeSafeWords(name));
}

struct YamahaTrackNameMatch {
    TimbreSubFamily sub;
    uint8_t         confidence = 0;
    std::string     matched_rule;
    bool            is_fx_candidate = false; // e.g., "StGt FX", "GtFX", "StrumFX", "MegaFX"
};

// Unified Yamaha 8-char CASM & full track-name classifier (single source of truth).
// Eliminates all 3 duplicated keyword tables (`timbre_profiler`, `genos_to_korg`, `megavoice_sanitizer`)
// and removes the `"60sCl"` -> `"cl"` -> Clarinet false-positive collision!
inline YamahaTrackNameMatch classifyYamahaTrackName(
    std::string_view name,
    uasf::TrackRole role = uasf::TrackRole::Accompaniment,
    uint8_t korg_ch = 0xFF) {
    using namespace yamaha_lex_detail;

    const auto tokens = tokenizeSafeWords(name);
    if (tokens.empty() || isGenericTrackName(tokens)) {
        return {};
    }

    const bool dncHint = nameSuggestsDncOrArticulation(tokens);
    const bool isDrumContext = (korg_ch == kDrumCh || korg_ch == kPercCh ||
                                role == uasf::TrackRole::Drum || role == uasf::TrackRole::Percussion);
    const bool hasFxModifier = hasAnyToken(tokens, {"fx", "sfx", "noise", "strumfx", "gtfx", "gtrfx", "megafx"});

    // ── Steel Drums (MalletPerc) checked BEFORE generic Drum/Kit when not on drum/perc channel ──
    if (!isDrumContext &&
        (hasToken(tokens, "steeldrum") || hasToken(tokens, "steeldrums") ||
         (hasToken(tokens, "steel") && hasAnyToken(tokens, {"drum", "drums"})))) {
        return {{TimbreFamily::MalletPerc, "Steel Drums", dncHint}, 86, "keyword:steel-drum", false};
    }

    // ── Drum / Percussion kits ──
    const bool hasKitToken = hasAnyToken(tokens, {
        "kit", "drum", "drums", "drumkit", "dk", "rhythm2", "808", "909", "tr808", "tr909"
    });
    const bool hasPercToken = hasAnyToken(tokens, {
        "perc", "percussion", "rhythm1", "conga", "congas", "bongo", "bongos",
        "shaker", "tambourine", "timbale", "timbales", "latinperc", "darbuka",
        "tabla", "cajon", "cabasa", "claves", "surdo", "agogo"
    });

    if (isDrumContext || hasKitToken || hasPercToken) {
        if (hasAnyToken(tokens, {"brush", "brushes", "brushkit"})) {
            return {{TimbreFamily::DrumKit, "Brush Drum Kit", dncHint}, 85, "keyword:brush-kit", false};
        }
        if (hasAnyToken(tokens, {"jazz", "jazzkit"}) && (isDrumContext || hasKitToken)) {
            return {{TimbreFamily::DrumKit, "Jazz Drum Kit", dncHint}, 85, "keyword:jazz-kit", false};
        }
        if (hasAnyToken(tokens, {"808", "909", "tr808", "tr909", "electro", "electronic", "edm", "dance", "techno", "house", "hiphop", "analog"}) &&
            (isDrumContext || hasKitToken)) {
            return {{TimbreFamily::DrumKit, "Electronic Drum Kit", dncHint}, 85, "keyword:electronic-kit", false};
        }
        if (hasAnyToken(tokens, {"rock", "power", "metal", "heavy", "stadium", "rockkit"}) &&
            (isDrumContext || hasKitToken)) {
            return {{TimbreFamily::DrumKit, "Rock Drum Kit", dncHint}, 85, "keyword:rock-kit", false};
        }
        if (hasAnyToken(tokens, {"arab", "arabic", "orient", "oriental", "ethnic", "indian", "turkish", "tabla", "darbuka"}) &&
            (isDrumContext || hasKitToken || hasPercToken)) {
            const TimbreFamily fam = (korg_ch == kPercCh || role == uasf::TrackRole::Percussion || hasPercToken)
                                         ? TimbreFamily::PercussionKit
                                         : TimbreFamily::DrumKit;
            return {{fam, "Ethnic / Oriental Kit", dncHint}, 84, "keyword:ethnic-kit", false};
        }
        if (hasAnyToken(tokens, {"latin", "salsa", "samba", "cuban", "bossa", "brazil", "latinperc"}) &&
            (isDrumContext || hasKitToken || hasPercToken)) {
            return {{TimbreFamily::PercussionKit, "Latin Percussion Kit", dncHint}, 85, "keyword:latin-perc", false};
        }
        if (hasAnyToken(tokens, {"sfx", "fx"}) && (isDrumContext || hasKitToken)) {
            return {{TimbreFamily::PercussionKit, "SFX Kit", dncHint}, 82, "keyword:sfx-kit", false};
        }
        if (hasPercToken && !hasAnyToken(tokens, {"drum", "drums", "drumkit"})) {
            return {{TimbreFamily::PercussionKit, "Standard Percussion Kit", dncHint}, 82, "keyword:perc", false};
        }
        if (hasKitToken || isDrumContext) {
            const TimbreFamily fam = (korg_ch == kPercCh || role == uasf::TrackRole::Percussion)
                                         ? TimbreFamily::PercussionKit
                                         : TimbreFamily::DrumKit;
            const std::string sub = (fam == TimbreFamily::PercussionKit)
                                        ? "Standard Percussion Kit"
                                        : (hasAnyToken(tokens, {"pop", "studio", "standard", "std", "acoustic", "live"})
                                               ? "Standard Pop Drum Kit"
                                               : "Drum Kit");
            return {{fam, sub, dncHint}, 82, "keyword:drum-kit", false};
        }
    }

    // ── Yamaha Curated Guitar Abbreviations (checked BEFORE Sax/Reed so 60sCl / ClGt NEVER hit Clarinet!) ──
    // Dedicated FX-only guitar tags (e.g., "StGt FX", "GtFX", "GtrFX", "MegaFX")
    if (hasAnyToken(tokens, {"gtfx", "gtrfx", "strumfx", "megafx"})) {
        return {{TimbreFamily::AcousticGuitar, "Guitar Articulation FX", true}, 82, "keyword:guitar-fx", true};
    }

    // Vintage / 60s Clean Electric Guitar ("60sCl", "60sCln", "50sCl", "70sCl", "ClGt", "ClnGt", "CleanGt")
    if (hasAnyToken(tokens, {"60scl", "60scln", "50scl", "70scl", "clgt", "clgtr", "clngt", "cleangt", "cngt"}) ||
        (hasAnyToken(tokens, {"50s", "60s", "70s"}) && hasAnyToken(tokens, {"cl", "cln", "clean"}))) {
        return {{TimbreFamily::ElectricGuitar, "Clean Electric Guitar", dncHint}, 86,
                "keyword:yamaha-clean-guitar", hasFxModifier};
    }

    // Acoustic Guitar Yamaha 8-char abbreviations ("StGt", "NyGt", "AcGt", "AGt", "12St", "12Str", "SpGt")
    if (hasAnyToken(tokens, {"stgt", "stgtr", "stlgt", "steelgt", "nygt", "nylgt", "classicgt", "spgt",
                             "acgt", "agt", "acgtr", "agtr", "a.gtr", "flkgt", "folkgt", "12st", "12str",
                             "nylon", "nyl", "steel", "stl", "flamenco", "spanishgt"})) {
        const bool isNylon = hasAnyToken(tokens, {"nygt", "nylgt", "nylon", "nyl", "classic", "classicgt", "flamenco", "spgt", "spanishgt"});
        std::string sub = hasFxModifier
                              ? "Guitar Articulation FX"
                              : (isNylon ? "Nylon Acoustic Guitar" : "Steel Acoustic Guitar");
        return {{TimbreFamily::AcousticGuitar, std::move(sub), dncHint || hasFxModifier}, 86,
                "keyword:acoustic-guitar", hasFxModifier};
    }

    // Electric Guitar Yamaha 8-char abbreviations ("DsGt", "DsGt 5th", "OdGt", "OvGt", "CrGt", "RkGt", "PwrGt",
    // "ElGt", "SolGt", "JzGt", "MtGt", "SlGt", "FnkGt", "Strat", "Tele")
    const bool hasNonGuitarHost = hasAnyToken(tokens, {"lead", "synth", "syn", "bass", "bs", "organ", "org"});
    if (hasAnyToken(tokens, {"dsgt", "distgt", "odgt", "ovgt", "crgt", "rkgt", "pwrgt",
                             "elgt", "elgtr", "egtr", "e.gtr", "solgt", "jzgt", "jazzgt", "jazzgtr",
                             "mtgt", "mutedgt", "slgt", "fnkgt", "funkgt", "wahgt", "rockgt", "solidgt",
                             "strat", "tele", "lespaul"}) ||
        (!hasNonGuitarHost && hasAnyToken(tokens, {"dist", "overdrive", "crunch"}))) {
        std::string sub = "Clean Electric Guitar";
        if (hasFxModifier) {
            sub = "Guitar Articulation FX";
        } else if (hasAnyToken(tokens, {"dsgt", "dist", "distgt", "odgt", "ovgt", "crgt", "rkgt", "pwrgt",
                                        "overdrive", "crunch", "rockgt", "metal", "5th"})) {
            sub = "Distortion Electric Guitar";
        } else if (hasAnyToken(tokens, {"jzgt", "jazz", "jazzgt", "jazzgtr", "hollow"})) {
            sub = "Jazz Electric Guitar";
        } else if (hasAnyToken(tokens, {"mtgt", "mute", "muted", "mutedgt", "fnkgt", "funk", "funkgt"})) {
            sub = "Muted Electric Guitar";
        }
        return {{TimbreFamily::ElectricGuitar, std::move(sub), dncHint || hasFxModifier}, 86,
                "keyword:electric-guitar", hasFxModifier};
    }

    // Compound CamelCase / space-separated guitar tokens ("St Gt", "Ny Gt", "Ds Gt", "Cl Gt", "Sl Gt", "Jz Gt")
    if (hasAnyToken(tokens, {"guitar", "gtr", "gt"})) {
        if (hasFxModifier) {
            return {{TimbreFamily::AcousticGuitar, "Guitar Articulation FX", true}, 84,
                    "keyword:guitar-fx", true};
        }
        if (hasAnyToken(tokens, {"ny", "nyl", "nylon", "classic", "sp", "spanish", "flamenco"})) {
            return {{TimbreFamily::AcousticGuitar, "Nylon Acoustic Guitar", dncHint}, 86,
                    "keyword:acoustic-guitar-pair", false};
        }
        if (hasAnyToken(tokens, {"st", "stl", "steel", "ac", "acoust", "acoustic", "folk", "flk", "12st", "12str"})) {
            return {{TimbreFamily::AcousticGuitar, "Steel Acoustic Guitar", dncHint}, 86,
                    "keyword:acoustic-guitar-pair", false};
        }
        if (hasAnyToken(tokens, {"ds", "dist", "od", "ov", "overdrive", "cr", "crunch", "rk", "rock", "pwr", "power", "5th"})) {
            return {{TimbreFamily::ElectricGuitar, "Distortion Electric Guitar", dncHint}, 86,
                    "keyword:electric-guitar-pair", false};
        }
        if (hasAnyToken(tokens, {"jz", "jazz", "hollow"})) {
            return {{TimbreFamily::ElectricGuitar, "Jazz Electric Guitar", dncHint}, 86,
                    "keyword:electric-guitar-pair", false};
        }
        if (hasAnyToken(tokens, {"mt", "mute", "muted", "fnk", "funk"})) {
            return {{TimbreFamily::ElectricGuitar, "Muted Electric Guitar", dncHint}, 86,
                    "keyword:electric-guitar-pair", false};
        }
        if (hasAnyToken(tokens, {"e", "el", "elec", "electric", "cl", "cln", "clean", "cn", "sl", "sol", "strat", "tele", "solid"})) {
            return {{TimbreFamily::ElectricGuitar, "Clean Electric Guitar", dncHint}, 86,
                    "keyword:electric-guitar-pair", false};
        }
        return {{TimbreFamily::AcousticGuitar, "Acoustic Guitar", dncHint}, 78,
                "keyword:guitar-generic", false};
    }

    // ── Harpsichord MUST be checked BEFORE Harp ──
    if (hasAnyToken(tokens, {"harpsichord", "harpsi", "hpschd", "cembalo"})) {
        return {{TimbreFamily::Piano, "Harpsichord", dncHint}, 86, "keyword:harpsichord", false};
    }

    // ── Electric Piano / Clavinet (checked before acoustic Piano) ──
    if (hasAnyToken(tokens, {"rhodes", "mk1", "mki", "mkii", "suitcase", "tine"})) {
        return {{TimbreFamily::ElectricPiano, "Rhodes EP", dncHint}, 88, "keyword:rhodes", false};
    }
    if (hasAnyToken(tokens, {"wurlitzer", "wurl", "wurli", "wurlie"})) {
        return {{TimbreFamily::ElectricPiano, "Wurlitzer EP", dncHint}, 88, "keyword:wurlitzer", false};
    }
    if (hasAnyToken(tokens, {"clav", "clavinet", "clavi"})) {
        return {{TimbreFamily::ElectricPiano, "Clavinet", dncHint}, 86, "keyword:clavinet", false};
    }
    if (hasAnyToken(tokens, {"dx", "dx7", "dxep", "fmep"})) {
        return {{TimbreFamily::ElectricPiano, "DX / FM EP", dncHint}, 86, "keyword:dx-ep", false};
    }
    if (hasAnyToken(tokens, {"ep", "e.p", "epno", "e.pno", "epiano", "e.piano", "elpn", "epn"}) ||
        (hasAnyToken(tokens, {"e", "el", "elec", "electric"}) && hasAnyToken(tokens, {"piano", "pno", "pn"}))) {
        return {{TimbreFamily::ElectricPiano, "Electric Piano", dncHint}, 86, "keyword:ep", false};
    }

    // ── Organ (checked BEFORE generic "reed") ──
    if (hasAnyToken(tokens, {"organ", "org", "b3", "hammond", "rotary", "leslie",
                             "drawbar", "churchorg", "pipeorg", "farfisa", "voxorg", "orgel", "jimmy"})) {
        std::string sub = "Drawbar Organ";
        if (hasAnyToken(tokens, {"church", "churchorg", "pipe", "pipeorg"})) sub = "Church Organ";
        else if (hasToken(tokens, "reed")) sub = "Reed Organ";
        else if (hasAnyToken(tokens, {"rock", "overdrive", "dist"})) sub = "Rock Organ";
        else if (hasAnyToken(tokens, {"jazz", "b3", "hammond", "rotary", "jimmy"})) sub = "Jazz / Drawbar Organ";
        return {{TimbreFamily::Organ, std::move(sub), dncHint}, 85, "keyword:organ", false};
    }

    // ── Accordion / Harmonica (NEVER bare "acc" / "acc1..5") ──
    if (hasAnyToken(tokens, {"accordion", "accord", "accdn", "akkordeon", "musette",
                             "bandoneon", "concertina", "harmonica", "bayan"})) {
        std::string sub = hasToken(tokens, "harmonica") ? "Harmonica"
                        : (hasToken(tokens, "bandoneon") ? "Bandoneon" : "Accordion");
        return {{TimbreFamily::Accordion, std::move(sub), dncHint}, 86, "keyword:accordion", false};
    }

    // ── English Horn (SaxReed) checked BEFORE generic "horn" -> Brass ──
    if (hasToken(tokens, "englhorn") || (hasToken(tokens, "english") && hasToken(tokens, "horn"))) {
        return {{TimbreFamily::SaxReed, "English Horn", dncHint}, 86, "keyword:english-horn", false};
    }

    // ── Brass (checked before generic "bs" so "Tbn Bs" resolves as Trombone Brass!) ──
    if (hasAnyToken(tokens, {"trombone", "tbn", "trb"})) {
        return {{TimbreFamily::Brass, "Trombone", dncHint}, 86, "keyword:trombone", false};
    }
    if (hasAnyToken(tokens, {"trumpet", "trp", "tpt", "tp", "cornet", "flugel", "flugelhorn"})) {
        return {{TimbreFamily::Brass, "Trumpet", dncHint}, 86, "keyword:trumpet", false};
    }
    if (hasAnyToken(tokens, {"frhorn", "frhorns", "fhorn", "fhorns", "frenchhorn"}) ||
        (hasAnyToken(tokens, {"french", "fr"}) && hasAnyToken(tokens, {"horn", "horns", "hrn"}))) {
        return {{TimbreFamily::Brass, "French Horn", dncHint}, 86, "keyword:french-horn", false};
    }
    if (hasAnyToken(tokens, {"brass", "brs", "horn", "horns", "hrn", "tuba", "bigband", "fanfare", "blech"})) {
        return {{TimbreFamily::Brass, "Brass Section", dncHint}, 84, "keyword:brass", false};
    }

    // ── Sax / Reed (NEVER bare "cl" — fixed 60sCl -> Clarinet collision!) ──
    if (hasAnyToken(tokens, {"sax", "saxophone", "asax", "tsax", "ssax", "bsax",
                             "altosax", "tenorsax", "sopranosax", "barisax"})) {
        std::string sub = "Saxophone";
        if (hasAnyToken(tokens, {"alto", "altosax", "asax"})) sub = "Alto Sax";
        else if (hasAnyToken(tokens, {"tenor", "tenorsax", "tsax"})) sub = "Tenor Sax";
        else if (hasAnyToken(tokens, {"soprano", "sopranosax", "ssax"})) sub = "Soprano Sax";
        else if (hasAnyToken(tokens, {"bari", "baritone", "barisax", "bsax"})) sub = "Baritone Sax";
        return {{TimbreFamily::SaxReed, std::move(sub), dncHint}, 86, "keyword:sax", false};
    }
    if (hasAnyToken(tokens, {"oboe", "clarinet", "clari", "clar", "clt", "bassoon", "woodwind", "englhorn"}) ||
        (hasToken(tokens, "reed") && !hasAnyToken(tokens, {"organ", "org", "orgel", "accordion", "accord", "harmonica"}))) {
        std::string sub = "Reed / Woodwind";
        if (hasToken(tokens, "oboe")) sub = "Oboe";
        else if (hasAnyToken(tokens, {"clarinet", "clari", "clar", "clt"})) sub = "Clarinet";
        else if (hasToken(tokens, "bassoon")) sub = "Bassoon";
        return {{TimbreFamily::SaxReed, std::move(sub), dncHint}, 84, "keyword:reed", false};
    }

    // ── Flute / Pipe ──
    if (hasAnyToken(tokens, {"flute", "fl", "flt", "piccolo", "picc", "panflute", "panpipe",
                             "recorder", "whistle", "ocarina", "shakuhachi", "quena", "flote"})) {
        std::string sub = "Flute";
        if (hasAnyToken(tokens, {"piccolo", "picc"})) sub = "Piccolo";
        else if (hasAnyToken(tokens, {"panflute", "panpipe"})) sub = "Pan Flute";
        else if (hasToken(tokens, "shakuhachi")) sub = "Shakuhachi";
        return {{TimbreFamily::FlutePipe, std::move(sub), dncHint}, 85, "keyword:flute", false};
    }

    // ── Basses (Synth / Acoustic / Electric, incl. PkBs, FgBs, SlBs, FrBs, AcBs, SynBs, SyBs, SubBs) ──
    if (hasAnyToken(tokens, {"synbs", "sybs", "subbs", "synthbass", "subbass", "acidbass", "303", "moogbass", "analogbass"}) ||
        (hasAnyToken(tokens, {"synth", "syn", "sy", "sub", "analog", "acid", "moog"}) && hasAnyToken(tokens, {"bass", "bs"}))) {
        return {{TimbreFamily::SynthBass, "Synth Bass", dncHint}, 86, "keyword:synth-bass", false};
    }
    if (hasAnyToken(tokens, {"acbs", "abs", "uprbs", "wdbs", "abass", "a.bass", "doublebass", "contrabass", "contrabs", "woodbass"}) ||
        (hasAnyToken(tokens, {"ac", "acoust", "acoustic", "upright", "upr", "wood", "wd", "double"}) && hasAnyToken(tokens, {"bass", "bs"}))) {
        return {{TimbreFamily::AcousticBass, "Acoustic Upright Bass", dncHint}, 86, "keyword:acoustic-bass", false};
    }
    if (hasAnyToken(tokens, {"fgbs", "fingbs", "pkbs", "pickbs", "slbs", "slapbs", "frbs", "elbs",
                             "ebass", "e.bass", "jbass", "pbass", "fretless"})) {
        std::string sub = "Finger Electric Bass";
        if (hasAnyToken(tokens, {"pkbs", "pick", "pickbs"})) sub = "Pick Electric Bass";
        else if (hasAnyToken(tokens, {"slbs", "slap", "slapbs"})) sub = "Slap Electric Bass";
        else if (hasAnyToken(tokens, {"frbs", "fretless"})) sub = "Fretless Electric Bass";
        return {{TimbreFamily::ElectricBass, std::move(sub), dncHint}, 86, "keyword:electric-bass", false};
    }
    if (hasAnyToken(tokens, {"bass", "bs"})) {
        if (hasAnyToken(tokens, {"fg", "finger", "pk", "pick", "sl", "slap", "fr", "electric", "elec", "el", "e"})) {
            std::string sub = "Finger Electric Bass";
            if (hasAnyToken(tokens, {"pk", "pick"})) sub = "Pick Electric Bass";
            else if (hasAnyToken(tokens, {"sl", "slap"})) sub = "Slap Electric Bass";
            else if (hasToken(tokens, "fr")) sub = "Fretless Electric Bass";
            return {{TimbreFamily::ElectricBass, std::move(sub), dncHint}, 86, "keyword:electric-bass", false};
        }
        return {{TimbreFamily::ElectricBass, "Finger Electric Bass", dncHint}, 78, "keyword:bass-generic", false};
    }

    // ── Piano (Acoustic, incl. AcPn, GrPn, BrPn, CFX) ──
    if (hasAnyToken(tokens, {"piano", "pno", "acpn", "acpno", "grpn", "grpno", "brpn", "brpno",
                             "grand", "honky", "klavier", "austrian", "cfx"})) {
        std::string sub = "Acoustic Grand Piano";
        const bool specific = hasAnyToken(tokens, {"grand", "grpn", "grpno", "bright", "brpn", "brpno", "honky", "austrian", "cfx"});
        if (hasAnyToken(tokens, {"bright", "brpn", "brpno"})) sub = "Bright Acoustic Piano";
        else if (hasToken(tokens, "honky")) sub = "Honky-Tonk Piano";
        return {{TimbreFamily::Piano, std::move(sub), dncHint}, 86,
                specific ? "keyword:piano" : "keyword:piano-generic", false};
    }

    // ── Plucked Strings (Harp, Banjo, Mandolin, Ukulele) ──
    if (hasAnyToken(tokens, {"harp", "banjo", "mandolin", "mando", "ukulele", "uke",
                             "lute", "pizz", "pizzicato", "balalaika", "cavaquinho", "plucked"})) {
        std::string sub = "Plucked Strings";
        if (hasToken(tokens, "harp")) sub = "Orchestral Harp";
        else if (hasToken(tokens, "banjo")) sub = "Banjo";
        else if (hasAnyToken(tokens, {"mandolin", "mando"})) sub = "Mandolin";
        else if (hasAnyToken(tokens, {"ukulele", "uke"})) sub = "Ukulele";
        else if (hasAnyToken(tokens, {"pizz", "pizzicato"})) sub = "Pizzicato Strings";
        return {{TimbreFamily::PluckedStrings, std::move(sub), dncHint}, 84, "keyword:plucked", false};
    }

    // ── Strings ──
    if (hasAnyToken(tokens, {"str", "strs", "string", "strings", "orchstr", "slowstr", "synstr",
                             "orch", "orchestra", "orchestral",
                             "vln", "violin", "violins", "viola", "cel", "cello", "ensemble",
                             "streicher", "legatostr", "stringensemble", "stringensemblednc"})) {
        std::string sub = "String Ensemble";
        if (hasAnyToken(tokens, {"vln", "violin"})) sub = "Solo Violin";
        else if (hasAnyToken(tokens, {"cel", "cello"})) sub = "Solo Cello";
        return {{TimbreFamily::Strings, std::move(sub), dncHint}, 85, "keyword:strings", false};
    }

    // ── Choir / Vocal Pad (NEVER bare "voice" — prevents "MegaVoice" / "Voice1" false positives!) ──
    if (hasAnyToken(tokens, {"choir", "chor", "chpad", "vocpad", "vox", "vocal", "aah", "aahs", "ooh", "oohs", "gospel"})) {
        return {{TimbreFamily::ChoirPad, "Choir / Vocal Pad", dncHint}, 85, "keyword:choir", false};
    }

    // ── Mallet / Chromatic Percussion ──
    if (hasAnyToken(tokens, {"marimba", "vibe", "vibes", "vibraphone", "xylo", "xylophone",
                             "glock", "glockenspiel", "celesta", "kalimba", "bell", "bells",
                             "tubular", "chime", "chimes", "steeldrum", "mallet", "timpani", "dulcimer"})) {
        std::string sub = "Vibraphone / Mallet";
        if (hasToken(tokens, "marimba")) sub = "Marimba";
        else if (hasAnyToken(tokens, {"xylo", "xylophone"})) sub = "Xylophone";
        else if (hasAnyToken(tokens, {"glock", "glockenspiel"})) sub = "Glockenspiel";
        else if (hasToken(tokens, "celesta")) sub = "Celesta";
        else if (hasToken(tokens, "timpani")) sub = "Timpani";
        else if (hasAnyToken(tokens, {"bell", "bells", "tubular", "chime", "chimes"})) sub = "Tubular Bells";
        return {{TimbreFamily::MalletPerc, std::move(sub), dncHint}, 85, "keyword:mallet", false};
    }

    // ── Ethnic Melodic ──
    if (hasAnyToken(tokens, {"sitar", "koto", "shamisen", "oud", "kanun", "qanun", "ney",
                             "bouzouki", "bagpipe", "erhu", "guzheng", "pipa", "santoor",
                             "saz", "fiddle", "shanai", "duduk", "ethnic", "oriental"})) {
        std::string sub = "Ethnic Melodic";
        if (hasToken(tokens, "sitar")) sub = "Sitar";
        else if (hasToken(tokens, "oud")) sub = "Oud";
        else if (hasToken(tokens, "koto")) sub = "Koto";
        else if (hasToken(tokens, "bouzouki")) sub = "Bouzouki";
        return {{TimbreFamily::EthnicMelodic, std::move(sub), dncHint}, 84, "keyword:ethnic", false};
    }

    // ── Synth Pad (checked before generic Synth Lead) ──
    if (hasAnyToken(tokens, {"pad", "wmpad", "swpad", "condpad", "warm", "warmpad", "sweep", "atmos", "atmosphere",
                             "halo", "polysyn", "obpad", "juppad", "synthpad", "synpad", "stringpad"}) ||
        (hasToken(tokens, "ob") && hasToken(tokens, "pad"))) {
        std::string sub = hasAnyToken(tokens, {"warm", "warmpad", "wmpad", "ob", "obpad"}) ? "Warm Analog Pad" : "Synth Pad";
        return {{TimbreFamily::SynthPad, std::move(sub), dncHint}, 84, "keyword:synth-pad", false};
    }

    // ── Synth Lead ──
    if (hasAnyToken(tokens, {"lead", "sublead", "synlead", "sawlead", "sqlead", "square", "saw",
                             "arp", "arpeggio", "synth", "syn", "mini", "moog", "porta", "supersaw", "plucksyn"})) {
        std::string sub = "Synth Lead";
        if (hasAnyToken(tokens, {"saw", "sawlead", "supersaw"})) sub = "Sawtooth Lead";
        else if (hasAnyToken(tokens, {"square", "sqlead"})) sub = "Square Lead";
        else if (hasAnyToken(tokens, {"mini", "moog"})) sub = "Analog Mono Lead";
        return {{TimbreFamily::SynthLead, std::move(sub), dncHint}, 82, "keyword:synth-lead", false};
    }

    return {};
}

} // namespace ai_arranger::exporters::korg::quality

#endif // AI_ARRANGER_EXPORTERS_KORG_YAMAHA_VOICE_CATALOG_H
