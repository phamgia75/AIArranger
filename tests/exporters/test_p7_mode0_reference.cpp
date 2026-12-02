// Phase 7 (P7-M2): Unit & Regression Tests for MODE_0_REFERENCE, Event Provenance Ledger,
// Source Round-Trip Accounting Conservation, Melodic Intro/Ending Protection (RC-04),
// CLI --mode reference, and StyleConverterController Mode 0 Reference.
// 100% synthetic fixtures, zero private data or local paths.

#include "exporters/korg/fidelity_ledger.h"
#include "exporters/korg/genos_to_korg.h"
#include "exporters/korg/korg_style_smf.h"
#include "exporters/korg/source_chord_normalizer.h"
#include "ui/studio/style_converter_controller.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using namespace ai_arranger;
using namespace ai_arranger::exporters::korg;
using namespace ai_arranger::exporters::korg::quality;
using ai_arranger::uasf::MidiEvent;
using ai_arranger::uasf::MidiEventType;
using ai_arranger::uasf::SectionDefinition;
using ai_arranger::uasf::SectionType;
using ai_arranger::uasf::StyleDefinition;
using ai_arranger::uasf::TrackDefinition;
using ai_arranger::uasf::TrackRole;
namespace fs = std::filesystem;

namespace {

int failures = 0;
int passes   = 0;

#define TEST(name, expr) do { \
    if (!(expr)) { std::fprintf(stderr, "  FAIL: %s (line %d)\n", name, __LINE__); ++failures; } \
    else { std::printf("  PASS: %s\n", name); ++passes; } } while (0)

const Element* findElem(const Style& s, const std::string& marker) {
    for (const auto& el : s.elements) {
        if (el.marker == marker) return &el;
    }
    return nullptr;
}

std::vector<uint8_t> collectPitches(const Element& el, uint8_t ch) {
    std::vector<uint8_t> out;
    for (const auto& e : el.events) {
        if (e.status == static_cast<uint8_t>(0x90u | ch) && e.d2 > 0) {
            out.push_back(e.d1);
        }
    }
    return out;
}

TrackDefinition makeMelodicTrack(uint8_t ch, const char* name, TrackRole role,
                                 int msb, int lsb, int pc,
                                 uint8_t ntr, uint8_t ntt,
                                 const std::vector<std::tuple<uint32_t, uint32_t, uint8_t, uint8_t>>& notes,
                                 const std::vector<std::tuple<uint32_t, uint8_t, uint8_t>>& ccs = {}) {
    TrackDefinition tr{};
    tr.midi_channel = ch;
    tr.name = name;
    tr.role = role;
    tr.is_drum = (role == TrackRole::Drum || role == TrackRole::Percussion);
    tr.articulation.has_casm_meta = true;
    tr.articulation.dest_channel = ch;
    tr.articulation.ntr = ntr;
    tr.articulation.ntt = ntt;
    tr.articulation.note_mute_mask = 0x0FFF;
    tr.articulation.chord_mute_mask = 0x3FFFFFFFFULL;
    if (msb >= 0) tr.events.push_back({MidiEventType::ControlChange, ch, 0, static_cast<uint8_t>(msb), 0});
    if (lsb >= 0) tr.events.push_back({MidiEventType::ControlChange, ch, 32, static_cast<uint8_t>(lsb), 0});
    if (pc >= 0)  tr.events.push_back({MidiEventType::ProgramChange, ch, static_cast<uint8_t>(pc), 0, 0});
    for (const auto& [tk, cc, val] : ccs) {
        tr.events.push_back({MidiEventType::ControlChange, ch, cc, val, tk});
    }
    for (const auto& [on, off, pitch, vel] : notes) {
        tr.events.push_back({MidiEventType::NoteOn, ch, pitch, vel, on});
        tr.events.push_back({MidiEventType::NoteOff, ch, pitch, 0, off});
    }
    return tr;
}

} // namespace

int main() {
    std::printf("Test: Phase 7 P7-M2 Mode 0 Reference, Fidelity Ledger & Melodic Protection\n");

    // ── 1. MapOptions::reference() Contract ──
    {
        const MapOptions ref = MapOptions::reference();
        TEST("MapOptions::reference() sets lossless-first structural defaults",
             ref.reference_mode &&
             ref.enable_casm_track_allocator &&
             ref.enable_cv_split &&   // P7.1-M2: mandatory chord-mask CV split; creative adaptation stays off below
             !ref.enable_drum_remap &&
             ref.megavoice_mode == MegaVoiceMode::Preserve &&
             !ref.enable_source_chord_normalization &&
             ref.enable_sound_matching &&
             !ref.enable_mix_groove_normalization &&
             !ref.enable_headroom_normalization);
    }

    // ── 2. Build Multi-Section Synthetic Style Testing Mode 0, RC-04 Melodic Protection & CC Hygiene ──
    StyleDefinition style{};
    style.name = "P7_SYNTH_MODE0_MELODIC";
    style.tempo_bpm = 84;
    style.resolution = 480;

    // Intro 1: high melodic phrase (pitches 81, 84, 86, 88 > 79) + LIL chord (40, 44) + duplicate CC7 at tick 0
    {
        SectionDefinition sec{};
        sec.type = SectionType::Intro1;
        sec.name = "Intro A";
        sec.bars = 2;
        sec.resolution = 480;
        sec.beats_per_bar = 4;
        sec.beat_note = 4;
        // Piano melody climbing above G5 (79) + low third (40, 44)
        sec.tracks.push_back(makeMelodicTrack(
            11, "Piano", TrackRole::Chord, 0, 0, 0, 0, 2,
            {{0, 480, 40, 80}, {0, 480, 44, 80},
             {480, 960, 81, 90}, {960, 1440, 84, 92}, {1440, 1920, 86, 95}, {1920, 2400, 88, 96}},
            {{0, 7, 90}, {0, 7, 108}, {0, 11, 110}, {0, 11, 120}}));
        // MegaVoice steel guitar with vel 1..20 (Open Soft) + mandatory chord-band note 5
        sec.tracks.push_back(makeMelodicTrack(
            12, "StGt", TrackRole::Chord, 8, 0, 1, 2, 0,
            {{0, 240, 5, 80}, {0, 480, 52, 12}, {480, 960, 55, 18}, {960, 1440, 60, 50}}));
        // Ending-like CC11 fade-out to 0 on Acc1 at end of Intro1 to test cross-section CC11 safety init!
        sec.tracks[0].events.push_back({MidiEventType::ControlChange, 11, 11, 0, 3800});
        style.sections.push_back(std::move(sec));
    }

    // Main 1: normal chord track (no tick-0 CC11 -> MUST receive CC11=127 boundary init after Intro1's CC11=0!)
    {
        SectionDefinition sec{};
        sec.type = SectionType::Main1;
        sec.name = "Main A";
        sec.bars = 2;
        sec.resolution = 480;
        sec.beats_per_bar = 4;
        sec.beat_note = 4;
        sec.tracks.push_back(makeMelodicTrack(
            9, "Rhythm2", TrackRole::Drum, 127, 0, 0, 1, 0,
            {{0, 240, 36, 100}, {480, 720, 38, 105}, {960, 1200, 13, 90}}));
        sec.tracks.push_back(makeMelodicTrack(
            10, "Bass", TrackRole::Bass, 0, 0, 33, 0, 2,
            {{0, 480, 36, 95}, {480, 960, 43, 90}}));
        // Chord track with extreme high outlier (92) to verify Main1 STILL normalizes register in Mode A!
        sec.tracks.push_back(makeMelodicTrack(
            11, "Piano", TrackRole::Chord, 0, 0, 0, 0, 2,
            {{0, 480, 60, 88}, {0, 480, 64, 88}, {0, 480, 92, 88}}));
        style.sections.push_back(std::move(sec));
    }

    // Ending 1: high melodic resolution notes (83, 84, 88)
    {
        SectionDefinition sec{};
        sec.type = SectionType::Ending1;
        sec.name = "Ending A";
        sec.bars = 1;
        sec.resolution = 480;
        sec.beats_per_bar = 4;
        sec.beat_note = 4;
        sec.tracks.push_back(makeMelodicTrack(
            11, "Piano", TrackRole::Chord, 0, 0, 0, 0, 2,
            {{0, 480, 83, 90}, {480, 960, 84, 92}, {960, 1440, 88, 95}}));
        style.sections.push_back(std::move(sec));
    }

    // ── 3. Verify MODE_0_REFERENCE End-to-End ──
    {
        MapOptions opt = MapOptions::reference();
        opt.ppqn = 384;
        opt.break_policy = BreakPolicy::Yamaha1BarCap;
        const auto res = mapToKorg(style, opt);
        TEST("Mode 0 Reference maps cleanly and passes SMF validator",
             res.ok && validate(res.style).empty());
        TEST("Mode 0 Reference produces exact 1:1 section count (no CV cloning)",
             res.style.elements.size() == 3 && res.report.cv_splits_created == 0);

        const Element* i1 = findElem(res.style, "i1cv1");
        const Element* v1 = findElem(res.style, "v1cv1");
        const Element* e1 = findElem(res.style, "e1cv1");
        TEST("Mode 0 Reference preserves all Intro1 & Ending1 melodic pitches (>79) & LIL (40,44) verbatim",
             i1 && e1 &&
             collectPitches(*i1, 11) == std::vector<uint8_t>({40, 44, 81, 84, 86, 88}) &&
             collectPitches(*e1, 11) == std::vector<uint8_t>({83, 84, 88}));

        // Check vel 1..20 preserved verbatim on StGt in Mode 0, while mandatory 0..11 note 5 is stripped
        std::vector<uint8_t> stgtVels;
        bool sawNote5 = false;
        if (i1) {
            for (const auto& ev : i1->events) {
                if (ev.status == static_cast<uint8_t>(0x90u | 12) && ev.d2 > 0) {
                    if (ev.d1 == 5) sawNote5 = true;
                    stgtVels.push_back(ev.d2);
                }
            }
        }
        TEST("Mode 0 Reference strips mandatory 0..11 chord-band note & preserves vel 1..20 verbatim",
             !sawNote5 && stgtVels == std::vector<uint8_t>({12, 18, 50}));

        // Check non-GM drum note 13 preserved untouched in Mode 0
        TEST("Mode 0 Reference preserves raw drum note 13 without remapping",
             v1 && collectPitches(*v1, kDrumCh) == std::vector<uint8_t>({36, 38, 13}));

        // Check same-tick CC7/CC11 conflict resolution & cross-section CC11 boundary safety init
        uint32_t i1Tick0Cc7 = 0, i1Tick0Cc11 = 0;
        uint8_t i1Cc7Val = 0, i1Cc11Val = 0;
        if (i1) {
            for (const auto& ev : i1->events) {
                if (ev.tick == 0 && ev.status == (0xB0u | 11u) && ev.d1 == 7u) { ++i1Tick0Cc7; i1Cc7Val = ev.d2; }
                if (ev.tick == 0 && ev.status == (0xB0u | 11u) && ev.d1 == 11u) { ++i1Tick0Cc11; i1Cc11Val = ev.d2; }
            }
        }
        bool v1HasCc11Init = false;
        if (v1) {
            for (const auto& ev : v1->events) {
                if (ev.tick == 0 && ev.status == (0xB0u | 11u) && ev.d1 == 11u && ev.d2 == 127u) {
                    v1HasCc11Init = true;
                }
            }
        }
        TEST("Mode 0 Reference deduplicates same-tick CC7/CC11 (last-wins) and prevents CC11=0 cross-section leakage",
             i1Tick0Cc7 == 1 && i1Cc7Val == 108 &&
             i1Tick0Cc11 == 1 && i1Cc11Val == 120 &&
             v1HasCc11Init &&
             res.report.same_tick_cc_conflicts_resolved >= 2 &&
             res.report.section_boundary_cc11_inits >= 1);

        // Source Round-Trip Accounting Conservation Law
        const auto rt = validateSourceRoundTrip(res.report.fidelity_ledger);
        const std::string ledgerJson = formatFidelityLedgerJson(res.report.fidelity_ledger);
        TEST("Mode 0 Reference FidelityLedger passes Source Round-Trip Conservation (0 silent drops)",
             rt.conservation_ok &&
             rt.unaccounted_silent_drops == 0 &&
             rt.unreasoned_suppressions == 0 &&
             rt.event_delta == 0 &&
             rt.note_delta == 0 &&
             res.report.fidelity_ledger.conversion_mode == "reference" &&
             ledgerJson.find("\"conservation_ok\": true") != std::string::npos &&
             ledgerJson.find("\"megavoice_chord_range_0_11\": 1") != std::string::npos &&
             ledgerJson.find("\"section_boundary_cc11_init\": 1") != std::string::npos);
    }

    // ── 4. Verify RC-04 Melodic Intro & Ending Protection in Mode A Faithful ──
    {
        MapOptions opt = MapOptions::quality();
        opt.ppqn = 384;
        opt.break_policy = BreakPolicy::Yamaha1BarCap;
        const auto res = mapToKorg(style, opt);
        TEST("Mode A Faithful maps cleanly and passes SMF validator",
             res.ok && validate(res.style).empty());

        const Element* i1 = findElem(res.style, "i1cv1");
        const Element* v1 = findElem(res.style, "v1cv1");
        const Element* e1 = findElem(res.style, "e1cv1");
        // Intro1 and Ending1 MUST keep all >79 pitches and LIL (40,44) unclamped!
        TEST("RC-04 Mode A: Intro1 & Ending1 exempt from destructive octave clamping & LIL mud lift",
             i1 && e1 &&
             collectPitches(*i1, 11) == std::vector<uint8_t>({40, 44, 81, 84, 86, 88}) &&
             collectPitches(*e1, 11) == std::vector<uint8_t>({83, 84, 88}));
        // Main1 chord track STILL folds extreme high outlier (92 -> <= 79)!
        bool main1Folded92 = false;
        if (v1) {
            const auto mp = collectPitches(*v1, 11);
            main1Folded92 = (std::find(mp.begin(), mp.end(), 92u) == mp.end()) && !mp.empty();
        }
        TEST("RC-04 Mode A: Main1 chord track still applies 12-root register safety (outlier 92 folded)",
             main1Folded92);

        const auto rt = validateSourceRoundTrip(res.report.fidelity_ledger);
        TEST("Mode A Faithful FidelityLedger passes Source Round-Trip Conservation (0 silent drops)",
             rt.conservation_ok && rt.unaccounted_silent_drops == 0 && rt.unreasoned_suppressions == 0);
    }

    // ── 5. Direct source_chord_normalizer.h exempt_melodic_clamping Unit Check ──
    {
        CasmTrackView casm{};
        casm.has_casm = true;
        casm.ntr = 0;
        casm.ntt = 2;
        std::vector<NoteSpan> mel = {
            {0, 480, 40, 80, false}, {0, 480, 44, 80, false},
            {480, 960, 84, 90, false}, {960, 1440, 88, 92, false}
        };
        const auto clamped = normalizeTrackToPa5xReference(mel, 11, TrackRole::Chord, casm, arranger::ChordType::Major, false);
        const auto protectedMel = normalizeTrackToPa5xReference(mel, 11, TrackRole::Chord, casm, arranger::ChordType::Major, true);
        TEST("normalizeTrackToPa5xReference(exempt_melodic_clamping=true) preserves high melody & LIL intact",
             clamped.register_violations_fixed > 0 &&
             protectedMel.register_violations_fixed == 0 &&
             protectedMel.notes.size() == 4 &&
             protectedMel.notes[0].pitch == 40 && protectedMel.notes[1].pitch == 44 &&
             protectedMel.notes[2].pitch == 84 && protectedMel.notes[3].pitch == 88);
    }

    // ── 6. CLI --mode reference & StyleConverterController Mode 0 Reference ──
    {
        const fs::path fixture = fs::path(REPO_DIR) / "fixtures" / "synthetic" / "SYNTH_POP_SFF2.sty";
        if (fs::is_regular_file(fixture)) {
            const fs::path tmpRoot = fs::temp_directory_path() / "p7_test_mode0_ref";
            std::error_code ec;
            fs::remove_all(tmpRoot, ec);
            const fs::path cliBundle = tmpRoot / "cli_ref_bundle";
            const fs::path ctrlBundle = tmpRoot / "ctrl_ref_bundle";

            const std::string cmd = std::string("\"") + CONVERT_BIN + "\" --input \"" + fixture.string() +
                                    "\" --out-bundle \"" + cliBundle.string() +
                                    "\" --mode reference --break-policy cap --ppqn 384 >/dev/null 2>&1";
            const int rc = std::system(cmd.c_str());
            std::string ledgerText;
            {
                std::ifstream in(cliBundle / "fidelity_ledger.json");
                std::ostringstream ss;
                ss << in.rdbuf();
                ledgerText = ss.str();
            }
            TEST("CLI --mode reference exits 0 and emits validated bundle + fidelity_ledger.json",
                 rc == 0 &&
                 fs::is_regular_file(cliBundle / "converted.mid") &&
                 fs::is_regular_file(cliBundle / "fidelity_ledger.json") &&
                 ledgerText.find("\"conversion_mode\": \"reference\"") != std::string::npos &&
                 ledgerText.find("\"conservation_ok\": true") != std::string::npos);

            // StyleConverterController Mode 0 Reference (while default stays ModeA_Faithful!)
            ui::studio::StyleConvertRequest defReq{};
            TEST("StyleConvertRequest default mode remains ModeA_Faithful (Mode 0 is explicit opt-in)",
                 defReq.mode == intelligence::ArrangementMode::ModeA_Faithful &&
                 std::string(ui::studio::conversionModeUiLabel(intelligence::ArrangementMode::Mode0_Reference))
                     .find("Reference") != std::string::npos);

            ui::studio::StyleConverterController ctrl;
            ui::studio::StyleConvertRequest refReq{};
            refReq.source_path = fixture;
            refReq.output_dir = ctrlBundle;
            refReq.diagnostic_export = true;              // the fidelity ledger is a diagnostic artifact (P7.1 Standard Export)
            refReq.diagnostic_dir = tmpRoot / "ctrl_diag";
            refReq.mode = intelligence::ArrangementMode::Mode0_Reference;
            std::string err;
            const bool started = ctrl.start(refReq, {}, &err);
            ctrl.waitForCompletion();
            const auto snap = ctrl.snapshot();
            TEST("StyleConverterController Mode 0 Reference runs async cleanly & emits fidelity_ledger.json",
                 started && snap.finished && snap.ok &&
                 snap.effective_mode_label == "Mode0_Reference" &&
                 fs::is_regular_file(ui::studio::conv_detail::deriveOutputMidPath(fixture, ctrlBundle)) &&
                 !fs::exists(ctrlBundle / "converted.mid") &&
                 fs::is_regular_file(refReq.diagnostic_dir / "fidelity_ledger.json"));

            fs::remove_all(tmpRoot, ec);
        }
    }

    // ── 7. Round-2 Regression Tests (P0-1 Non-Tautological Ledger, Shadowed Drum Break, Mode B Parity, P1-3 CC11=40) ──
    {
        // P0-1a: Non-tautological FidelityLedger catches silent note drops AND actual_output_note mismatch
        FidelityLedger badLedger{};
        badLedger.setSourceTotals(10, 5);
        badLedger.addPreservedEvents(4, true);
        badLedger.addPreservedEvents(5, false);
        const auto rtMissing = validateSourceRoundTrip(badLedger);
        TEST("P0-1a: Non-tautological FidelityLedger FAILS when 1 source note is silently dropped",
             !rtMissing.conservation_ok && rtMissing.note_delta == -1 && rtMissing.unaccounted_silent_drops >= 2);

        FidelityLedger badOut{};
        badOut.setSourceTotals(5, 5);
        badOut.addPreservedEvents(5, true);
        badOut.setActualOutputNotes(3); // 2 notes vanished between ledger and emitted SMF
        const auto rtBadOut = validateSourceRoundTrip(badOut);
        TEST("P0-1a: Non-tautological FidelityLedger FAILS when actual_output_notes != output_note_count",
             !rtBadOut.conservation_ok && rtBadOut.output_note_delta == -2 && rtBadOut.unaccounted_silent_drops == 2);

        // P0-1b: Shadowed drum track on Break (2 mutually exclusive drum tracks, 4 source notes -> 2 emitted)
        StyleDefinition drumBreakStyle{};
        drumBreakStyle.name = "P7_SHADOWED_DRUM_BREAK";
        drumBreakStyle.tempo_bpm = 100;
        drumBreakStyle.resolution = 480;
        {
            SectionDefinition br{};
            br.type = SectionType::Break;
            br.name = "Fill In BA";
            br.bars = 1;
            br.resolution = 480;
            br.beats_per_bar = 4;
            br.beat_note = 4;
            auto d1 = makeMelodicTrack(9, "DrumMaj", TrackRole::Drum, 127, 0, 0, 1, 0,
                                       {{0, 240, 36, 100}, {480, 720, 38, 100}});
            d1.articulation.dest_channel = 9;
            d1.articulation.chord_mute_mask = 0x000000001ULL; // Maj only
            auto d2 = makeMelodicTrack(1, "DrumMin", TrackRole::Drum, 127, 0, 0, 1, 0,
                                       {{0, 240, 42, 95}, {480, 720, 46, 95}});
            d2.articulation.dest_channel = 9;
            d2.articulation.chord_mute_mask = 0x000000002ULL; // Min only (mutually exclusive -> shadowed on 0-CV Break!)
            br.tracks = {d1, d2};
            drumBreakStyle.sections.push_back(std::move(br));
        }
        MapOptions brOpt = MapOptions::quality();
        brOpt.break_policy = BreakPolicy::Yamaha1BarCap;
        brOpt.enable_drum_remap = false;
        const auto brRes = mapToKorg(drumBreakStyle, brOpt);
        const auto brRt = validateSourceRoundTrip(brRes.report.fidelity_ledger);
        TEST("P0-1b: Shadowed drum track on Break emits 2 NoteOns & conserves ledger (cv_shadowed_track=2, output_delta=0)",
             brRes.ok && brRt.conservation_ok &&
             brRt.source_note_count == 4 &&
             brRes.report.fidelity_ledger.output_note_count == 2 &&
             brRt.actual_output_note_count == 2 &&
             brRt.output_note_delta == 0 &&
             brRes.report.fidelity_ledger.suppression_reasons.count("cv_shadowed_track") &&
             brRes.report.fidelity_ledger.suppression_reasons.at("cv_shadowed_track") == 2);

        // P0-1c: Mode B ledger reconciliation matches reorchestrated Style NoteOn count with 0 discrepancy
        Style candStyle = brRes.style;
        Element extraCv = candStyle.elements[0];
        extraCv.marker = "v1cv2";
        candStyle.elements.push_back(extraCv); // adds +2 notes
        FidelityLedger modBLedger = brRes.report.fidelity_ledger;
        reconcileLedgerForReorchestratedStyle(modBLedger, brRes.style, candStyle, "adapt");
        const auto modBRt = validateSourceRoundTrip(modBLedger);
        TEST("P0-1c: Mode B ledger reconciliation matches candidate Style NoteOn count (output_note_delta == 0)",
             modBRt.conservation_ok &&
             modBLedger.conversion_mode == "adapt" &&
             modBLedger.output_note_count == countKorgStyleNoteOns(candStyle) &&
             modBRt.actual_output_note_count == 4 &&
             modBRt.output_note_delta == 0 &&
             std::any_of(modBLedger.sections.begin(), modBLedger.sections.end(), [](const auto& section) {
                 return section.section == SectionType::Main1 && section.output_notes == 2 && section.notes_synthesized == 2;
             }));

        // Event-level reconciliation distinguishes edits from replacements.
        Style single{};
        single.elements.push_back(Element{"v1cv1", 4, 4, 480,
                                          {{0, 0x90, 60, 100, 1, 1}, {120, 0x80, 60, 0, 1, 1}}});
        auto singleLedger = [] {
            FidelityLedger l{};
            l.setSourceTotals(1, 1);
            l.addPreservedEvents(1, true);
            return l;
        };
        auto changed = single;
        changed.elements[0].events[0].d1 = 64;
        changed.elements[0].events[1].d1 = 64;
        auto pitchLedger = singleLedger();
        reconcileLedgerForReorchestratedStyle(pitchLedger, single, changed, "adapt");
        const auto pitchRt = validateSourceRoundTrip(pitchLedger);
        TEST("P0-1: pitch edit is adapted without changing output count",
             pitchLedger.notes_preserved == 0 && pitchLedger.notes_adapted == 1 &&
             pitchLedger.notes_suppressed == 0 && pitchLedger.notes_synthesized == 0 &&
             pitchRt.output_note_delta == 0 && pitchRt.conservation_ok);
        changed = single;
        changed.elements[0].events[0].d2 = 80;
        changed.elements[0].events[1].tick = 240;
        auto velocityLedger = singleLedger();
        reconcileLedgerForReorchestratedStyle(velocityLedger, single, changed, "adapt");
        TEST("P0-1: velocity and duration edit is adapted",
             velocityLedger.notes_adapted == 1 && validateSourceRoundTrip(velocityLedger).conservation_ok);
        changed = single;
        changed.elements[0].events[0].tick = 20;
        changed.elements[0].events[0].provenance_id = 0;
        changed.elements[0].events[1].provenance_id = 0;
        changed.elements[0].events[0].status = 0x91;
        changed.elements[0].events[1].status = 0x81;
        auto replacementLedger = singleLedger();
        reconcileLedgerForReorchestratedStyle(replacementLedger, single, changed, "adapt");
        TEST("P0-1: replacement records both removal and addition",
             replacementLedger.notes_suppressed == 1 && replacementLedger.notes_synthesized == 1 &&
             validateSourceRoundTrip(replacementLedger).conservation_ok);
        auto identityLedger = singleLedger();
        const auto identityBefore = formatFidelityLedgerJson(identityLedger);
        reconcileLedgerForReorchestratedStyle(identityLedger, single, single, "faithful");
        TEST("P0-1: identical styles leave provenance buckets unchanged",
             identityLedger.notes_preserved == 1 && identityLedger.notes_adapted == 0 &&
             identityLedger.notes_suppressed == 0 && identityLedger.notes_synthesized == 0 &&
             formatFidelityLedgerJson(identityLedger) == identityBefore &&
             validateSourceRoundTrip(identityLedger).conservation_ok);

        auto withoutMetadata = brRes.style;
        for (auto& el : withoutMetadata.elements)
            for (auto& ev : el.events) { ev.provenance_id = 0; ev.provenance_bucket = 0; }
        const auto withMetadataBytes = write(brRes.style);
        const auto withoutMetadataBytes = write(withoutMetadata);
        TEST("P0-1: provenance metadata does not change serialized SMF",
             withMetadataBytes.ok && withoutMetadataBytes.ok &&
             withMetadataBytes.bytes == withoutMetadataBytes.bytes);

        auto withSynth = single;
        withSynth.elements[0].events.push_back({240, 0x90, 65, 90, 0, 5});
        withSynth.elements[0].events.push_back({360, 0x80, 65, 0, 0, 5});
        auto synthLedger = singleLedger();
        synthLedger.addSynthesizedEvents(1, "test_clone", true);
        reconcileLedgerForReorchestratedStyle(synthLedger, withSynth, single, "adapt");
        TEST("P0-1: deleting synthesized note does not suppress source note",
             synthLedger.notes_preserved == 1 && synthLedger.notes_suppressed == 0 &&
             synthLedger.notes_synthesized == 0 && synthLedger.newly_synthesized == 0 &&
             synthLedger.synthesis_reasons.empty() && validateSourceRoundTrip(synthLedger).conservation_ok);
        auto ambiguousLedger = singleLedger();
        ambiguousLedger.addSynthesizedEvents(1, "test_clone", true);
        ambiguousLedger.addSynthesizedEvents(1, "test_controller", false);
        reconcileLedgerForReorchestratedStyle(ambiguousLedger, withSynth, single, "adapt");
        TEST("P2: ambiguous synthesis removal leaves no false reason attribution",
             ambiguousLedger.newly_synthesized == 1 && ambiguousLedger.notes_synthesized == 0 &&
             ambiguousLedger.synthesis_reasons.size() == 1 &&
             ambiguousLedger.synthesis_reasons.count("unspecified_synthesis") &&
             ambiguousLedger.synthesis_reasons.at("unspecified_synthesis") == 1 &&
             validateSourceRoundTrip(ambiguousLedger).conservation_ok);
        FidelityLedger knownReason{};
        knownReason.addSynthesizedEvents(2, "cv_clone_bar", true);
        knownReason.addSynthesizedEvents(1, "test_controller", false);
        knownReason.removeSynthesizedEvents(1, "cv_clone_bar", true);
        TEST("P2: known synthesis removal preserves the other reasons",
             knownReason.newly_synthesized == 2 && knownReason.synthesis_reasons.at("cv_clone_bar") == 1 &&
             knownReason.synthesis_reasons.at("test_controller") == 1);
        auto withClone = single;
        auto clonedElement = single.elements[0];
        clonedElement.marker = "v1cv2";
        withClone.elements.push_back(clonedElement);
        auto cloneLedger = singleLedger();
        reconcileLedgerForReorchestratedStyle(cloneLedger, single, withClone, "adapt");
        TEST("P0-1: cloned source ID is synthesized",
             cloneLedger.notes_preserved == 1 && cloneLedger.notes_synthesized == 1 &&
             validateSourceRoundTrip(cloneLedger).conservation_ok);

        auto mixed = single;
        mixed.elements[0].events.push_back({240, 0x90, 65, 90, 2, 2});
        mixed.elements[0].events.push_back({360, 0x80, 65, 0, 2, 2});
        auto mixedLedger = singleLedger();
        mixedLedger.setSourceTotals(2, 2);
        mixedLedger.addAdaptedEvents(1, "original_adaptation", true);
        reconcileLedgerForReorchestratedStyle(mixedLedger, mixed, single, "adapt");
        TEST("P0-1: removing adapted note suppresses its own bucket",
             mixedLedger.notes_preserved == 1 && mixedLedger.notes_adapted == 0 &&
             mixedLedger.notes_suppressed == 1 && validateSourceRoundTrip(mixedLedger).conservation_ok);

        auto remapped = single;
        for (auto& ev : remapped.elements[0].events)
            ev.provenance_bucket = static_cast<uint8_t>(NoteProvenance::SourceVoiceRemapped);
        FidelityLedger remappedLedger{};
        remappedLedger.setSourceTotals(1, 1);
        remappedLedger.addVoiceRemappedEvents(1, true);
        auto noNotes = remapped;
        noNotes.elements[0].events.clear();
        reconcileLedgerForReorchestratedStyle(remappedLedger, remapped, noNotes, "adapt");
        TEST("P0-1: removing voice-remapped note suppresses its own bucket",
             remappedLedger.notes_voice_remapped == 0 && remappedLedger.notes_suppressed == 1 &&
             validateSourceRoundTrip(remappedLedger).conservation_ok);

        const auto incident = fs::path(REPO_DIR) / "tests" / "fixtures" / "p7m1_synthetic_rockballad_incident.sty";
        const auto incidentDir = fs::temp_directory_path() /
            ("p7_test_incident_provenance_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::error_code incidentEc;
        fs::create_directories(incidentDir, incidentEc);
        const auto incidentMid = incidentDir / "adapt.mid";
        const auto incidentLedger = incidentDir / "ledger.json";
        const auto incidentCmd = std::string("\"") + CONVERT_BIN + "\" --input \"" + incident.string() +
            "\" --target pa5x --output \"" + incidentMid.string() + "\" --fidelity-ledger \"" +
            incidentLedger.string() + "\" --mode adapt --break-policy cap --ppqn 384 >/dev/null 2>&1";
        const int incidentRc = std::system(incidentCmd.c_str());
        std::ifstream incidentIn(incidentMid, std::ios::binary);
        const std::vector<uint8_t> incidentBytes((std::istreambuf_iterator<char>(incidentIn)), {});
        const auto incidentParsed = parse(incidentBytes);
        std::ifstream incidentLedgerIn(incidentLedger);
        const std::string incidentJson((std::istreambuf_iterator<char>(incidentLedgerIn)), {});
        TEST("P0-1: incident Mode B provenance agrees with emitted NoteOns",
             // P7-M5 (RC-06) legitimate delta: before the genre gate the UnknownAbstain incident cloned CVs
             // (4245 NoteOns, 2722 synthesized); it now stays at the adapted source notes, 0 synthesized.
             // P7.1 legitimate delta (1523 -> 1531): the Mode A baseline no longer suppresses FX-named tracks whose
             // notes are pitched accompaniment (4 -> 0 suppressed; the legacy --quality-mode quality path still gives 1523).
             incidentRc == 0 && incidentParsed.ok && countKorgStyleNoteOns(incidentParsed.style) == 1531 &&
             incidentJson.find("\"output_note_count\": 1531") != std::string::npos &&
             incidentJson.find("\"notes_adapted\": 1531") != std::string::npos &&
             incidentJson.find("\"notes_synthesized\": 0") != std::string::npos &&
             incidentJson.find("\"output_note_delta\": 0") != std::string::npos &&
             incidentJson.find("\"conservation_ok\": true") != std::string::npos);
        fs::remove_all(incidentDir, incidentEc);

        Style overlapping{};
        overlapping.elements.push_back(Element{"v1cv1", 4, 4, 480,
            {{0, 0x90, 60, 100, 1, 2}, {5, 0x90, 60, 90, 2, 1},
             {10, 0x80, 60, 0, 2, 1}, {20, 0x80, 60, 0, 1, 2}}});
        auto overlapEdit = overlapping;
        overlapEdit.elements[0].events[2].tick = 12;
        FidelityLedger overlapLedger{};
        overlapLedger.setSourceTotals(2, 2);
        overlapLedger.addAdaptedEvents(1, "earlier_adaptation", true);
        overlapLedger.addPreservedEvents(1, true);
        reconcileLedgerForReorchestratedStyle(overlapLedger, overlapping, overlapEdit, "adapt");
        TEST("P0-1: overlapping same-pitch note-offs follow provenance IDs",
             overlapLedger.notes_preserved == 0 && overlapLedger.notes_adapted == 2 &&
             validateSourceRoundTrip(overlapLedger).conservation_ok);

        // P1-3: Cross-section CC11 = 40 decrescendo reset (< 100 threshold!)
        StyleDefinition cc40Style{};
        cc40Style.name = "P7_CC11_40_LEAK";
        cc40Style.tempo_bpm = 90;
        cc40Style.resolution = 480;
        {
            SectionDefinition s1{};
            s1.type = SectionType::Main1;
            s1.name = "Main A";
            s1.bars = 1; s1.resolution = 480; s1.beats_per_bar = 4; s1.beat_note = 4;
            s1.tracks.push_back(makeMelodicTrack(14, "60sCl", TrackRole::Chord, 8, 64, 5, 2, 0,
                                                 {{0, 480, 60, 80}}, {{1440, 11, 40}}));
            SectionDefinition s2{};
            s2.type = SectionType::Main2;
            s2.name = "Main B";
            s2.bars = 1; s2.resolution = 480; s2.beats_per_bar = 4; s2.beat_note = 4;
            s2.tracks.push_back(makeMelodicTrack(14, "60sCl", TrackRole::Chord, 8, 64, 5, 2, 0,
                                                 {{0, 480, 64, 80}}));
            cc40Style.sections = {s1, s2};
        }
        const auto ccRes = mapToKorg(cc40Style, MapOptions::reference());
        const Element* v2El = findElem(ccRes.style, "v2cv1");
        bool v2ResetCc11 = false;
        if (v2El) {
            for (const auto& ev : v2El->events) {
                if (ev.tick == 0 && ev.status == (0xB0u | 14u) && ev.d1 == 11u && ev.d2 == 127u) {
                    v2ResetCc11 = true;
                }
            }
        }
        TEST("P1-3: Cross-section CC11=40 decrescendo triggers tick-0 CC11=127 reset on subsequent section",
             ccRes.ok && v2ResetCc11 && ccRes.report.section_boundary_cc11_inits >= 1 &&
             validateSourceRoundTrip(ccRes.report.fidelity_ledger).conservation_ok);
    }

    std::printf("\n%d passed, %d failed\n", passes, failures);
    return failures ? 1 : 0;
}
