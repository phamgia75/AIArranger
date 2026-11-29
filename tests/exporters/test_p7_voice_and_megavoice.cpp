// Phase 7 (P7-M3): Comprehensive Unit & Regression Tests for Yamaha Voice Taxonomy,
// Curated Abbreviation Lexicon, Calibrated 5-Tier MatchClass Ceilings, Family Compatibility Matrix,
// Acceptance Gate Cross-Family Rejection, and Multi-Signal MegaVoice Translation (TV-V01..V12 & TV-MV01..MV07).
// 100% synthetic fixtures, zero private data.

#include "exporters/korg/acceptance_gate.h"
#include "exporters/korg/megavoice_translator.h"
#include "exporters/korg/pa5x_sound_matcher.h"
#include "exporters/korg/timbre_profiler.h"
#include "exporters/korg/yamaha_voice_catalog.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

using namespace ai_arranger::exporters::korg;
using namespace ai_arranger::exporters::korg::quality;
using ai_arranger::uasf::SectionType;
using ai_arranger::uasf::TrackRole;

namespace {

int failures = 0;
int passes   = 0;

#define TEST(name, expr) do { \
    if (!(expr)) { std::fprintf(stderr, "  FAIL: %s (line %d)\n", name, __LINE__); ++failures; } \
    else { std::printf("  PASS: %s\n", name); ++passes; } } while (0)

NoteSpan mkNote(uint32_t on, uint32_t off, uint8_t pitch, uint8_t vel) {
    return NoteSpan{on, off, pitch, vel, false};
}

} // namespace

int main() {
    std::printf("Test: Phase 7 P7-M3 Yamaha Voice Taxonomy, Calibrated MatchClass & MegaVoice Translator\n");

    SoundMatchOptions optAuto{};
    optAuto.enable_factory_catalog = true;

    // ── TV-V01..V05: All 5 MSB=8 Guitar Patterns from RockBallad Incident Resolve to Guitar Family (ZERO Piano/EP/Pad/Clarinet!) ──
    {
        // TV-V01: 8/0/1 verified Mega SteelGuitar -> ExactCatalog AcousticGuitar (NOT Piano!)
        const auto p_v01 = profileTrackTimbre(8, 0, 1, "StGt", TrackRole::Chord, {}, {}, 11, 11);
        const auto m_v01 = matchTrackSound(p_v01, {}, nullptr, optAuto);
        TEST("TV-V01: 8/0/1 'StGt' -> Verified AcousticGuitar, Steel Guitar1 DNC, ExactCatalog <= 96 (NEVER Piano)",
             p_v01.inferred.family == TimbreFamily::AcousticGuitar &&
             p_v01.evidence.verification == VerificationStatus::PrimaryDocVerified &&
             m_v01.selected.has_value() && m_v01.selected->pc == 25 &&
             m_v01.selected_match_class == MatchClass::ExactCatalog &&
             m_v01.top_candidates[0].score <= 96);

        // TV-V02: 8/64/1 unverified LSB 'StGt' -> VerifiedSemanticFamily AcousticGuitar <= 84 (NEVER Piano, NEVER >= 85)
        const auto p_v02 = profileTrackTimbre(8, 64, 1, "StGt", TrackRole::Chord, {}, {}, 11, 11);
        const auto m_v02 = matchTrackSound(p_v02, {}, nullptr, optAuto);
        TEST("TV-V02: 8/64/1 'StGt' -> AcousticGuitar, Steel Guitar1 DNC, VerifiedSemanticFamily <= 84 (NEVER Piano/EXACT)",
             p_v02.inferred.family == TimbreFamily::AcousticGuitar &&
             m_v02.selected.has_value() && m_v02.selected->pc == 25 &&
             m_v02.selected_match_class == MatchClass::VerifiedSemanticFamily &&
             m_v02.top_candidates[0].score <= 84);

        // TV-V03: 8/64/5 'DsGt 5th' -> ElectricGuitar Distortion Guitar GM2, <= 84 (NEVER EP!)
        const auto p_v03 = profileTrackTimbre(8, 64, 5, "DsGt 5th", TrackRole::Chord, {}, {}, 12, 12);
        const auto m_v03 = matchTrackSound(p_v03, {}, nullptr, optAuto);
        TEST("TV-V03: 8/64/5 'DsGt 5th' -> ElectricGuitar Distortion Guitar GM2 <= 84 (NEVER EP!)",
             p_v03.inferred.family == TimbreFamily::ElectricGuitar &&
             m_v03.selected.has_value() && m_v03.selected->pc == 30 &&
             m_v03.selected_match_class == MatchClass::VerifiedSemanticFamily &&
             m_v03.top_candidates[0].score <= 84);

        // TV-V04: 8/64/90 'NyGt' -> AcousticGuitar Classic Gtr 1 DNC <= 84 (NEVER Pad!)
        const auto p_v04 = profileTrackTimbre(8, 64, 90, "NyGt", TrackRole::Chord, {}, {}, 13, 13);
        const auto m_v04 = matchTrackSound(p_v04, {}, nullptr, optAuto);
        TEST("TV-V04: 8/64/90 'NyGt' -> AcousticGuitar Classic Gtr 1 DNC <= 84 (NEVER Pad!)",
             p_v04.inferred.family == TimbreFamily::AcousticGuitar &&
             m_v04.selected.has_value() && m_v04.selected->pc == 24 &&
             m_v04.selected_match_class == MatchClass::VerifiedSemanticFamily &&
             m_v04.top_candidates[0].score <= 84);

        // TV-V05: 8/64/5 '60sCl' -> ElectricGuitar Strat N Cln DNC <= 84 (NEVER Clarinet, NEVER EP!)
        const auto p_v05 = profileTrackTimbre(8, 64, 5, "60sCl", TrackRole::Chord, {}, {}, 14, 14);
        const auto m_v05 = matchTrackSound(p_v05, {}, nullptr, optAuto);
        TEST("TV-V05: 8/64/5 '60sCl' -> ElectricGuitar Strat N Cln DNC <= 84 (eliminates 'cl'->Clarinet & EP!)",
             p_v05.inferred.family == TimbreFamily::ElectricGuitar &&
             m_v05.selected.has_value() && m_v05.selected->pc == 27 &&
             m_v05.selected_match_class == MatchClass::VerifiedSemanticFamily &&
             m_v05.top_candidates[0].score <= 84);

        // TV-V06: 8/64/1 'StGt FX' -> Guitar family with is_fx_only_track=true, UnsupportedArticulation (NEVER Piano/melodic!)
        const auto p_v06 = profileTrackTimbre(8, 64, 1, "StGt FX", TrackRole::Chord, {}, {}, 1, 11);
        const auto m_v06 = matchTrackSound(p_v06, {}, nullptr, optAuto);
        TEST("TV-V06: 8/64/1 'StGt FX' -> Guitar FX track, UnsupportedArticulation, NOT selected as Piano/melodic",
             p_v06.inferred.family == TimbreFamily::AcousticGuitar &&
             p_v06.evidence.is_fx_only_track &&
             !m_v06.selected.has_value() &&
             m_v06.selected_match_class == MatchClass::UnsupportedArticulation);
    }

    // ── TV-V07..V12: Non-GM MSB=104 Verified Exception, Abbreviation Lexicon, Conflict Guard, Ceilings & Gate D ──
    {
        // TV-V07: Verified 104/19/5 CFX BalladMix1 -> Piano (NOT GM PC=5 EP!)
        const auto p_104 = profileTrackTimbre(104, 19, 5, "Chord1", TrackRole::Chord, {}, {}, 11, 11);
        const auto m_104 = matchTrackSound(p_104, {}, nullptr, optAuto);
        TEST("TV-V07: Verified 104/19/5 CFX BalladMix1 resolves to Piano (NOT GM PC=5 Electric Piano!)",
             p_104.inferred.family == TimbreFamily::Piano &&
             p_104.evidence.verification == VerificationStatus::PrimaryDocVerified &&
             m_104.selected.has_value() && m_104.selected->pc == 0);

        // TV-V08: Unverified MSB=8 with generic name MUST fail closed as UnknownUnverified
        const auto p_unk8 = profileTrackTimbre(8, 12, 0, "Chord1", TrackRole::Chord, {}, {}, 11, 11);
        const auto m_unk8 = matchTrackSound(p_unk8, {}, nullptr, optAuto);
        TEST("TV-V08: Unverified MSB=8 with generic track name fails closed (UnknownUnverified, never GM Piano)",
             p_unk8.inferred.family == TimbreFamily::Unknown &&
             p_unk8.evidence.verification == VerificationStatus::UnknownUnverified &&
             !m_unk8.selected.has_value());

        // TV-V09: Curated Yamaha style abbreviation lexicon sweep
        auto famOf = [](const char* nm) { return classifyYamahaTrackName(nm).sub.family; };
        TEST("TV-V09: Yamaha curated abbreviation lexicon covers guitars, basses, keys, winds, strings",
             famOf("StGt") == TimbreFamily::AcousticGuitar &&
             famOf("NyGt") == TimbreFamily::AcousticGuitar &&
             famOf("12St") == TimbreFamily::AcousticGuitar &&
             famOf("AcGt") == TimbreFamily::AcousticGuitar &&
             famOf("ClGt") == TimbreFamily::ElectricGuitar &&
             famOf("60sCl") == TimbreFamily::ElectricGuitar &&
             famOf("DsGt") == TimbreFamily::ElectricGuitar &&
             famOf("ElGt") == TimbreFamily::ElectricGuitar &&
             famOf("SlGt") == TimbreFamily::ElectricGuitar &&
             famOf("JzGt") == TimbreFamily::ElectricGuitar &&
             famOf("PkBs") == TimbreFamily::ElectricBass &&
             famOf("FgBs") == TimbreFamily::ElectricBass &&
             famOf("SlBs") == TimbreFamily::ElectricBass &&
             famOf("AcBs") == TimbreFamily::AcousticBass &&
             famOf("SynBs") == TimbreFamily::SynthBass &&
             famOf("ElPn") == TimbreFamily::ElectricPiano &&
             famOf("AcPn") == TimbreFamily::Piano &&
             famOf("Str") == TimbreFamily::Strings &&
             famOf("Pad") == TimbreFamily::SynthPad &&
             famOf("Brs") == TimbreFamily::Brass &&
             famOf("Sax") == TimbreFamily::SaxReed &&
             famOf("Org") == TimbreFamily::Organ);

        // TV-V10: Cross-family conflict check (GM 0/0/0 Piano vs track name "DsGt 5th") -> signal_conflict + fail closed!
        const auto p_conf = profileTrackTimbre(0, 0, 0, "DsGt 5th", TrackRole::Chord, {}, {}, 12, 12);
        const auto m_conf = matchTrackSound(p_conf, {}, nullptr, optAuto);
        TEST("TV-V10: Cross-family conflict (0/0/0 Piano vs 'DsGt 5th') flags signal_conflict & fails closed <= 34",
             p_conf.evidence.signal_conflict &&
             p_conf.confidence <= 34 &&
             !m_conf.selected.has_value() &&
             (m_conf.top_candidates.empty() || m_conf.top_candidates[0].score <= 34));

        // TV-V11: Strict FamilyCompatibility matrix & hard score ceilings
        TEST("TV-V11: FamilyCompatibility forbids Guitar->Piano/EP/Pad/Clarinet and enforces hard ceilings",
             evaluateFamilyCompatibility(TimbreFamily::AcousticGuitar, TimbreFamily::Piano) == FamilyCompatibility::ForbiddenCrossFamily &&
             evaluateFamilyCompatibility(TimbreFamily::ElectricGuitar, TimbreFamily::ElectricPiano) == FamilyCompatibility::ForbiddenCrossFamily &&
             evaluateFamilyCompatibility(TimbreFamily::AcousticGuitar, TimbreFamily::SynthPad) == FamilyCompatibility::ForbiddenCrossFamily &&
             evaluateFamilyCompatibility(TimbreFamily::ElectricGuitar, TimbreFamily::SaxReed) == FamilyCompatibility::ForbiddenCrossFamily &&
             evaluateFamilyCompatibility(TimbreFamily::SynthPad, TimbreFamily::SynthLead) == FamilyCompatibility::PermittedSubstitute &&
             evaluateFamilyCompatibility(TimbreFamily::SynthLead, TimbreFamily::SynthPad) == FamilyCompatibility::PermittedSubstitute &&
             maxScoreForMatchClass(MatchClass::ExplicitSubstitute) < 80 &&
             maxScoreForMatchClass(MatchClass::UnknownUnverified) <= 34 &&
             maxScoreForMatchClass(MatchClass::VerifiedSemanticFamily) <= 84);

        // TV-V12: Acceptance Gate rejects cross-family contamination as Grade D
        ConversionManifest badMan{};
        badMan.ok = true;
        badMan.cross_family_contaminations = 1;
        const auto ev = buildOfflineAcceptanceEvidence("SYNTH_CONFLICT", badMan);
        const auto gate = evaluateAcceptanceGate(ev);
        TEST("TV-V12: Acceptance Gate assigns Grade D (Rejected) on cross-family contamination",
             gate.grade == AcceptanceGrade::D && ev.hard_invariant_violations >= 1);
    }

    // ── TV-MV01..MV07: Multi-Signal MegaVoice Translation & Ledger Conservation ──
    {
        CasmTrackView casm{};
        casm.has_casm = true;
        casm.ntr = 2;
        casm.ntt = 0;

        // TV-MV01: MSB=8 Mega SteelGuitar (StGt) NEVER vetoed as Piano; vel 1..20 (Open Soft) PRESERVED (NOT deleted!);
        // C6..B7 (84..107) strum FX & C8+ (108+) fret noise suppressed cleanly with 100% ledger conservation!
        const std::vector<NoteSpan> stgtNotes = {
            mkNote(0, 480, 5, 80),      // mandatory 0..11 chord band -> stripped
            mkNote(0, 480, 52, 8),      // vel 1..20 Open Soft -> MUST BE PRESERVED & normalized to [52..70]!
            mkNote(480, 960, 55, 18),   // vel 1..20 Open Soft -> MUST BE PRESERVED!
            mkNote(960, 1440, 60, 45),  // vel 41..60 Open Hard -> [90..106]
            mkNote(1440, 2400, 64, 72), // vel 61..75 Dead Note -> [38..48], short gate <= 1/16
            mkNote(1920, 2400, 90, 55), // C6..B7 strum FX -> suppressed in Mode A
            mkNote(2400, 2880, 112, 60) // >= C8 fret noise -> suppressed in Mode A
        };
        const auto profStgt = profileTrackTimbre(8, 0, 1, "StGt", TrackRole::Chord, stgtNotes, {}, 11, 11);
        MegaVoiceTranslateOptions optA{};
        optA.mode = MegaVoiceConversionMode::ModeA_Faithful;
        optA.ppqn = 480;
        const auto resA = translateMegaVoiceTrack(stgtNotes, SectionType::Main1, 11, profStgt, "StGt", TrackRole::Chord, casm, optA);

        bool foundOpenSoft52 = false, foundOpenSoft55 = false, foundFx90 = false, foundFx112 = false;
        uint8_t vel52 = 0, vel60 = 0, vel64 = 0;
        uint32_t dur64 = 0;
        for (const auto& n : resA.notes) {
            if (n.pitch == 52) { foundOpenSoft52 = true; vel52 = n.vel; }
            if (n.pitch == 55) { foundOpenSoft55 = true; }
            if (n.pitch == 60) { vel60 = n.vel; }
            if (n.pitch == 64) { vel64 = n.vel; dur64 = n.off_tick - n.on_tick; }
            if (n.pitch == 90) { foundFx90 = true; }
            if (n.pitch == 112) { foundFx112 = true; }
        }
        TEST("TV-MV01: MSB=8 StGt is NOT Piano-vetoed & preserves playable vel 1..20 Open Soft in [52..70]",
             !resA.assessment.vetoed &&
             resA.assessment.kind == ArticulationTrackKind::MegaVoiceGuitar &&
             foundOpenSoft52 && foundOpenSoft55 && vel52 >= 52 && vel52 <= 70 &&
             vel60 >= 90 && vel60 <= 106);
        TEST("TV-MV02: Mode A suppresses 0..11, C6..B7 (90) strum FX & C8+ (112) fret noise, shortens dead note gate, conserves ledger",
             resA.chord_band_stripped == 1 &&
             resA.fx_suppressed == 2 &&
             !foundFx90 && !foundFx112 &&
             vel64 >= 38 && vel64 <= 48 && dur64 <= 120 &&
             resA.ledger.size() == resA.input_note_count);

        // TV-MV03: Mode 0 Reference preserves playable + flags FX transparently (only strips 0..11)
        MegaVoiceTranslateOptions opt0{};
        opt0.mode = MegaVoiceConversionMode::Mode0_Reference;
        opt0.ppqn = 480;
        const auto res0 = translateMegaVoiceTrack(stgtNotes, SectionType::Main1, 11, profStgt, "StGt", TrackRole::Chord, casm, opt0);
        TEST("TV-MV03: Mode 0 Reference strips only 0..11, preserves vel 8/18/45 verbatim & flags FX notes",
             res0.chord_band_stripped == 1 &&
             res0.mode0_flagged == 2 &&
             res0.notes.size() == 6 &&
             res0.notes[0].vel == 8 && res0.notes[1].vel == 18 &&
             res0.ledger.size() == res0.input_note_count);

        // TV-MV04: Dedicated FX Trigger Track ("StGt FX")
        const std::vector<NoteSpan> fxOnlyNotes = {
            mkNote(0, 240, 86, 70), mkNote(480, 720, 92, 65),
            mkNote(960, 1200, 108, 80), mkNote(1440, 1680, 114, 75)
        };
        const auto profFx = profileTrackTimbre(8, 64, 1, "StGt FX", TrackRole::Chord, fxOnlyNotes, {}, 1, 11);
        const auto resFxA = translateMegaVoiceTrack(fxOnlyNotes, SectionType::Main1, 1, profFx, "StGt FX", TrackRole::Chord, casm, optA);
        MegaVoiceTranslateOptions optB = optA;
        optB.mode = MegaVoiceConversionMode::ModeB_Intelligent;
        optB.allow_percussion_fx_retention = true;
        const auto resFxB = translateMegaVoiceTrack(fxOnlyNotes, SectionType::Main1, 1, profFx, "StGt FX", TrackRole::Chord, casm, optB);
        TEST("TV-MV04: Dedicated 'StGt FX' suppressed cleanly in Mode A (0 melodic notes) & optionally retained in Mode B",
             resFxA.assessment.kind == ArticulationTrackKind::DedicatedFxTrigger &&
             resFxA.notes.empty() && resFxA.fx_suppressed == 4 &&
             resFxB.retained_percussion_fx.size() == 4);

        // TV-MV05: Bass MegaVoice (63/60) strips >= C5 (72+) FX & preserves vel 1..20 inside [38..106]
        const std::vector<NoteSpan> bassNotes = {
            mkNote(0, 480, 36, 12), mkNote(480, 960, 40, 55),
            mkNote(960, 1440, 43, 80), mkNote(1440, 1920, 76, 95)
        };
        CasmTrackView bassCasm{};
        bassCasm.has_casm = true;
        bassCasm.ntr = 0;
        bassCasm.ntt_bass = true;
        const auto profBass = profileTrackTimbre(63, 60, 23, "MegaBass", TrackRole::Bass, bassNotes, {}, 10, kBassCh);
        const auto resBass = translateMegaVoiceTrack(bassNotes, SectionType::Main1, 10, profBass, "MegaBass", TrackRole::Bass, bassCasm, optA);
        bool bassVelRangeOk = !resBass.notes.empty();
        for (const auto& n : resBass.notes) {
            if (n.vel < 38 || n.vel > 106 || n.pitch >= 72) bassVelRangeOk = false;
        }
        TEST("TV-MV05: Bass MegaVoice suppresses >= C5 (76) FX & preserves all playable notes incl. vel 12 in [38..106]",
             resBass.assessment.kind == ArticulationTrackKind::MegaVoiceBass &&
             resBass.notes.size() == 3 && resBass.fx_suppressed == 1 && bassVelRangeOk);

        // TV-MV06: Super Articulation (8/66/65 S.Art2 Trumpet) strips low keyswitches ONLY, preserves velocities!
        const std::vector<NoteSpan> sartNotes = {
            mkNote(0, 120, 24, 100), // low KS < C2 (36) -> stripped
            mkNote(120, 600, 60, 42),
            mkNote(600, 1080, 67, 118)
        };
        CasmTrackView brassCasm{};
        brassCasm.has_casm = true;
        brassCasm.ntr = 0;
        brassCasm.ntt = 1;
        const auto profSart = profileTrackTimbre(8, 66, 65, "S.Art2 Tpt", TrackRole::Phrase1, sartNotes, {}, 14, 14);
        const auto resSart = translateMegaVoiceTrack(sartNotes, SectionType::Main1, 14, profSart, "S.Art2 Tpt", TrackRole::Phrase1, brassCasm, optA);
        TEST("TV-MV06: S.Art2 Trumpet strips low keyswitch (24) ONLY & preserves playable velocities (42, 118) verbatim",
             resSart.assessment.kind == ArticulationTrackKind::SuperArticulation &&
             resSart.notes.size() == 2 && resSart.fx_suppressed == 1 &&
             resSart.notes[0].vel == 42 && resSart.notes[1].vel == 118);

        // TV-MV07: Genuine Acoustic Piano (0/0/0) veto fires -> 0 velocities/notes mutated!
        const std::vector<NoteSpan> pnoNotes = {
            mkNote(0, 480, 48, 15), mkNote(480, 960, 60, 50),
            mkNote(960, 1440, 72, 95), mkNote(1440, 1920, 96, 120)
        };
        const auto profPno = profileTrackTimbre(0, 0, 0, "Grand Piano", TrackRole::Chord, pnoNotes, {}, 11, 11);
        const auto resPno = translateMegaVoiceTrack(pnoNotes, SectionType::Main1, 11, profPno, "Grand Piano", TrackRole::Chord, brassCasm, optA);
        TEST("TV-MV07: Acoustic Grand Piano (0/0/0) veto preserves all 4 notes & velocities untouched",
             resPno.assessment.vetoed &&
             resPno.notes.size() == 4 &&
             resPno.notes[0].vel == 15 && resPno.notes[3].pitch == 96 && resPno.notes[3].vel == 120);
    }

    // ── Round-2 Regression Tests (P1-4 MSB=8 Missing LSB, P1-5 Manifest/Gate, P1-6 MV Idempotence, P2-1 Lexicon) ──
    {
        // P1-4: Missing LSB (CC32 absent, lsb == -1) on MSB=8 MUST fail closed, NEVER fall into Signal-3 Piano!
        const std::vector<NoteSpan> triadNotes = {
            mkNote(0, 480, 60, 80), mkNote(0, 480, 64, 80), mkNote(0, 480, 67, 80),
            mkNote(480, 960, 60, 82), mkNote(480, 960, 65, 82), mkNote(480, 960, 69, 82)
        };
        const auto pNoLsb = profileTrackTimbre(8, -1, 1, "Chord1", TrackRole::Chord, triadNotes, {}, 11, 11);
        const auto mNoLsb = matchTrackSound(pNoLsb, {}, nullptr, optAuto);
        TEST("P1-4: MSB=8 with missing LSB (-1) & triad notes fails closed as UnknownUnverified (NEVER Signal-3 Piano)",
             pNoLsb.inferred.family == TimbreFamily::Unknown &&
             pNoLsb.evidence.verification == VerificationStatus::UnknownUnverified &&
             pNoLsb.confidence <= 34 &&
             !mNoLsb.selected.has_value());

        // P1-5: Manifest JSON serializes crossFamilyContaminations & allocationCompromises, and AcceptanceGate enforces Grade C/D
        ConversionManifest compMan{};
        compMan.ok = true;
        compMan.allocation_compromises = 2;
        compMan.cross_family_contaminations = 0;
        const std::string compJson = formatConversionManifestJson(compMan);
        const auto compEv = buildOfflineAcceptanceEvidence("SYNTH_ALLOC_COMP", compMan);
        const auto compGate = evaluateAcceptanceGate(compEv);
        TEST("P1-5a: Manifest JSON serializes allocationCompromises/crossFamilyContaminations & AcceptanceGate assigns Grade C on allocation compromise",
             compJson.find("\"crossFamilyContaminations\": 0") != std::string::npos &&
             compJson.find("\"allocationCompromises\": 2") != std::string::npos &&
             compEv.allocation_compromises == 2 &&
             compGate.grade == AcceptanceGrade::C);

        ConversionManifest badMergeMan{};
        badMergeMan.ok = true;
        badMergeMan.quality_diagnostics.push_back("STYLE_QUAL_INCOMPATIBLE_TRACK_MERGE");
        const auto badMergeEv = buildOfflineAcceptanceEvidence("SYNTH_BAD_MERGE", badMergeMan);
        const auto badMergeGate = evaluateAcceptanceGate(badMergeEv);
        TEST("P1-5b: AcceptanceGate assigns Grade D on STYLE_QUAL_INCOMPATIBLE_TRACK_MERGE",
             badMergeEv.incompatible_track_merges == 1 &&
             badMergeEv.hard_invariant_violations >= 1 &&
             badMergeGate.grade == AcceptanceGrade::D);

        // P1-6: translateMegaVoiceTrack() pass-2 idempotence (both in-memory AND after SMF round-trip stripping flag)
        CasmTrackView gtrCasm{};
        gtrCasm.has_casm = true; gtrCasm.ntr = 2; gtrCasm.ntt = 0;
        const std::vector<NoteSpan> mvIdemIn = {
            mkNote(0, 480, 52, 12),   // Open Soft -> vel 62, dur 480
            mkNote(480, 960, 55, 45)  // Open Hard -> vel 93, dur 480
        };
        const auto profIdem = profileTrackTimbre(8, 0, 1, "StGt", TrackRole::Chord, mvIdemIn, {}, 11, 11);
        MegaVoiceTranslateOptions optIdem{};
        optIdem.mode = MegaVoiceConversionMode::ModeA_Faithful;
        optIdem.ppqn = 480;
        const auto pass1 = translateMegaVoiceTrack(mvIdemIn, SectionType::Main1, 11, profIdem, "StGt", TrackRole::Chord, gtrCasm, optIdem);
        const auto pass2InMem = translateMegaVoiceTrack(pass1.notes, SectionType::Main1, 11, profIdem, "StGt", TrackRole::Chord, gtrCasm, optIdem);
        std::vector<NoteSpan> smfRoundTripped = pass1.notes;
        for (auto& n : smfRoundTripped) n.megavoice_translated = false;
        const auto pass2Smf = translateMegaVoiceTrack(smfRoundTripped, SectionType::Main1, 11, profIdem, "StGt", TrackRole::Chord, gtrCasm, optIdem);
        TEST("P1-6: translateMegaVoiceTrack() is 100% idempotent on pass 2 (both in-memory & post-SMF round-trip)",
             pass1.notes.size() == 2 &&
             pass1.notes[0].vel >= 52 && pass1.notes[0].vel <= 70 &&
             (pass1.notes[0].off_tick - pass1.notes[0].on_tick) == 480 &&
             pass2InMem.notes.size() == 2 &&
             pass2InMem.notes[0].vel == pass1.notes[0].vel &&
             pass2InMem.notes[1].vel == pass1.notes[1].vel &&
             (pass2InMem.notes[0].off_tick - pass2InMem.notes[0].on_tick) == 480 &&
             pass2Smf.notes.size() == 2 &&
             pass2Smf.notes[0].vel == pass1.notes[0].vel &&
             pass2Smf.notes[1].vel == pass1.notes[1].vel &&
             (pass2Smf.notes[0].off_tick - pass2Smf.notes[0].on_tick) == 480);

        // P2-1: Lexicon fix for "Clari", "MegaVoice", "Voice1"
        const auto clari = classifyYamahaTrackName("Clari");
        const auto megaV = classifyYamahaTrackName("MegaVoice");
        const auto voice1 = classifyYamahaTrackName("Voice1");
        TEST("P2-1: Lexicon maps 'Clari' -> Clarinet and does NOT map 'MegaVoice'/'Voice1' -> ChoirPad",
             clari.sub.family == TimbreFamily::SaxReed && clari.sub.sub_family == "Clarinet" &&
             megaV.sub.family == TimbreFamily::Unknown &&
             voice1.sub.family == TimbreFamily::Unknown);
    }

    std::printf("\n%d passed, %d failed\n", passes, failures);
    return failures ? 1 : 0;
}
