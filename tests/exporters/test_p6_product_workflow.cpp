// Phase 6 P6-M4 Product Workflow, Async Conversion, Safe Batch, Concurrency & BUG-P6-01..07 Regression Tests.

#include "exporters/korg/conversion_manifest.h"
#include "exporters/korg/source_chord_normalizer.h"
#include "exporters/korg/style_enhancer.h"
#include "exporters/korg/timbre_profiler.h"
#include "intelligence/quality_intelligence.h"
#include "intelligence/target_capability.h"
#include "ui/studio/style_converter_controller.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

using namespace ai_arranger;
using namespace ai_arranger::exporters::korg;
using namespace ai_arranger::exporters::korg::quality;
using namespace ai_arranger::intelligence;
using namespace ai_arranger::ui::studio;
namespace fs = std::filesystem;

namespace {

int g_passes = 0;
int g_failures = 0;

#define TEST(name, expr) do { \
    if (!(expr)) { std::fprintf(stderr, "  FAIL: %s\n", name); ++g_failures; } \
    else { std::printf("  PASS: %s\n", name); ++g_passes; } } while (0)

std::string readFileStr(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

void addKorgNote(Element& el, uint8_t ch, uint32_t on, uint32_t off, uint8_t pitch, uint8_t vel) {
    el.events.push_back(Event{on, static_cast<uint8_t>(0x90u | ch), pitch, vel});
    el.events.push_back(Event{off, static_cast<uint8_t>(0x80u | ch), pitch, 0u});
}

// Mock AI hook that shifts Bass note onsets by +18 ticks (microtiming collapse probe for BUG-P6-06).
class GrooveShiftAiHook final : public IGenerativeProposalHook {
public:
    explicit GrooveShiftAiHook(const Style& base, uint32_t shift_ticks) : base_(base), shift_(shift_ticks) {}

    GenerativeProposalResult propose(const GenerativeProposalRequest& req) const override {
        GenerativeProposalResult out{};
        if (req.section_marker != "v1cv1" || req.target_channel != kBassCh) return out;
        out.available = true;
        out.model_id = "mock_groove_shift_probe";
        out.confidence = 0.90;
        for (const auto& el : base_.elements) {
            if (el.marker != req.section_marker) continue;
            for (const auto& ev : el.events) {
                if ((ev.status & 0x0Fu) != kBassCh) continue;
                Event shifted = ev;
                const uint8_t hi = ev.status & 0xF0u;
                if (hi == 0x90u || hi == 0x80u) {
                    shifted.tick = std::min(el.length - 2u, ev.tick + shift_);
                }
                out.proposed_channel_events.push_back(shifted);
            }
        }
        return out;
    }

private:
    const Style& base_;
    uint32_t shift_;
};

} // namespace

int main() {
    std::printf("Test: Phase 6 P6-M4 Async Product Workflow, Safe Batch & BUG-P6-01..07 Regressions\n");

    const fs::path repoDir(REPO_DIR);
    const fs::path synthFull = repoDir / "fixtures" / "synthetic" / "SYNTH_FULL_SFF2.sty";
    const fs::path synthPop  = repoDir / "fixtures" / "synthetic" / "SYNTH_POP_SFF2.sty";
    const fs::path tmpRoot   = fs::temp_directory_path() / "aiarranger_p6_m4_workflow_test";
    std::error_code ec;
    fs::remove_all(tmpRoot, ec);
    fs::create_directories(tmpRoot, ec);

    // ── 1. Exact Section 7.1 Mode Labels, Honest Target Labels & korg_pa Alias ──
    {
        TEST("Default StyleConvertRequest mode is ModeA_Faithful with exact Section 7.1 label",
             StyleConvertRequest{}.mode == ArrangementMode::ModeA_Faithful &&
             std::string(conversionModeUiLabel(ArrangementMode::ModeA_Faithful)) ==
                 "Faithful — preserve original arrangement" &&
             std::string(conversionModeUiLabel(ArrangementMode::ModeB_IntelligentAdaptation)) ==
                 "Adaptive — optimize for target instrument" &&
             std::string(conversionModeUiLabel(ArrangementMode::ModeC_CreativeEnhancement)) ==
                 "Creative — optional arrangement enhancement");

        TEST("Target UI labels distinguish Pa5X Gate 3 from unvalidated analysis-only platforms",
             std::string(targetPlatformUiLabel(TargetPlatformId::KorgPa5X)).find("SMF0 Import-Ready") != std::string::npos &&
             std::string(targetPlatformUiLabel(TargetPlatformId::YamahaGenos2)).find("Capability Analysis Only") != std::string::npos &&
             std::string(targetPlatformUiLabel(TargetPlatformId::RolandEA7BK)).find("Not Yet Validated") != std::string::npos);

        TEST("GAP-P6-04 parseTargetPlatformId accepts 'korg_pa' alias cleanly",
             parseTargetPlatformId("korg_pa").has_value() &&
             *parseTargetPlatformId("korg_pa") == TargetPlatformId::KorgPa4XPa1000);
    }

    // ── 2. Async Background Single Conversion, Non-Blocking Dispatch (< 500 ms), Source Immutability ──
    {
        uint64_t srcSizeBefore = 0;
        const std::string srcShaBefore = manifest_detail::sha256FileHex(synthFull, srcSizeBefore);
        const auto det = detectStyleSource(synthFull);
        TEST("detectStyleSource auto-detects Yamaha SFF2 cleanly",
             det.supported && !det.is_batch_folder && det.platform_label.find("SFF2") != std::string::npos);

        const fs::path outA = tmpRoot / "single_mode_a";
        StyleConverterController ctrl;
        StyleConvertRequest req{};
        req.source_path = synthFull;
        req.output_dir = outA;
        // mode intentionally left at default (ModeA_Faithful)

        std::atomic<int> cbCount{0};
        const auto t0 = std::chrono::steady_clock::now();
        std::string err;
        const bool started = ctrl.start(req, [&]() { cbCount.fetch_add(1); }, &err);
        const auto dispatchMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();

        ctrl.waitForCompletion();
        const auto snap = ctrl.snapshot();

        uint64_t srcSizeAfter = 0;
        const std::string srcShaAfter = manifest_detail::sha256FileHex(synthFull, srcSizeAfter);

        TEST("Async single conversion dispatches non-blocking (< 50 ms << 500 ms gate) and completes cleanly",
             started && err.empty() && dispatchMs < 50 && snap.finished && snap.ok && !snap.cancelled &&
             cbCount.load() >= 2 && fs::exists(conv_detail::deriveOutputMidPath(synthFull, outA)) &&
             std::distance(fs::directory_iterator(outA), fs::directory_iterator{}) == 1 &&   // P7.1: Standard Export = ONE file
             !fs::exists(outA / "converted.mid") && !fs::exists(outA / "manifest.json") &&
             snap.status != ExportStatus::None && snap.status != ExportStatus::Rejected);

        TEST("Source file SHA-256 is 100% immutable after conversion",
             !srcShaBefore.empty() && srcShaBefore == srcShaAfter && srcSizeBefore == srcSizeAfter);

        TEST("Status banner & reports preserve L2 OFFLINE PASS + Hardware HOLD + Native .STY/.KST HOLD",
             snap.status_banner.find("L2 OFFLINE PASS") != std::string::npos &&
             snap.status_banner.find("HOLD") != std::string::npos &&
             !snap.hardware_verified && snap.l3_status == "NOT_TESTED" &&
             snap.mode_comparison_text.find("Native .STY/.KST Export") != std::string::npos &&
             snap.track_inspection_text.find("Semantic") != std::string::npos &&
             !snap.style_edit_sheet_text.empty());

        // Safe overwrite prevention (default OFF)
        std::string owErr;
        const bool blockedOverwrite = !ctrl.start(req, {}, &owErr);
        TEST("Safe overwrite prevention refuses clobbering existing output bundle by default",
             blockedOverwrite && owErr.find("overwrite") != std::string::npos);

        // Allowing overwrite explicitly works
        req.allow_overwrite = true;
        const bool allowedOverwrite = ctrl.start(req, {}, &owErr);
        ctrl.waitForCompletion();
        TEST("Explicit allow_overwrite=true permits controlled re-run",
             allowedOverwrite && ctrl.snapshot().ok);

        // Non-Pa5X target honesty stamp
        const fs::path outGenos = tmpRoot / "single_genos2";
        StyleConvertRequest reqG{};
        reqG.source_path = synthPop;
        reqG.output_dir = outGenos;
        reqG.mode = ArrangementMode::ModeB_IntelligentAdaptation;
        reqG.target = TargetPlatformId::YamahaGenos2;
        reqG.diagnostic_export = true;   // the manifest is a diagnostic artifact now
        reqG.diagnostic_dir = tmpRoot / "single_genos2_diag";
        TEST("Non-Pa5X target stamps TARGET_CAPABILITY_PLAN_ONLY in manifest & snapshot",
             ctrl.start(reqG) && (ctrl.waitForCompletion(), ctrl.snapshot().ok) &&
             ctrl.snapshot().target_export_notice.find("TARGET_CAPABILITY_PLAN_ONLY") != std::string::npos &&
             readFileStr(reqG.diagnostic_dir / "manifest.json").find("TARGET_CAPABILITY_PLAN_ONLY") != std::string::npos);
    }

    // ── 3. Safe Batch Conversion with Corrupt .sty & Unsupported .txt Mid-Batch ──
    {
        const fs::path batchIn  = tmpRoot / "batch_in";
        const fs::path batchOut = tmpRoot / "batch_out";
        fs::create_directories(batchIn, ec);
        fs::copy_file(synthFull, batchIn / "01_valid_full.sty", fs::copy_options::overwrite_existing);
        {
            std::ofstream corrupt(batchIn / "02_corrupt_mid.sty", std::ios::binary);
            corrupt << "NOT_A_VALID_MIDI_OR_SFF_STYLE_PAYLOAD";
        }
        fs::copy_file(synthPop, batchIn / "03_valid_pop.sty", fs::copy_options::overwrite_existing);
        {
            std::ofstream unsup(batchIn / "04_notes.txt", std::ios::binary);
            unsup << "unsupported text file\n";
        }

        // Source protection: refuse writing inside source folder (including '..foo' component edge case)!
        StyleConverterController ctrl;
        StyleConvertRequest badReq{};
        badReq.source_path = batchIn;
        badReq.output_dir = batchIn / "nested_out";
        badReq.batch_mode = true;
        std::string protErr;
        TEST("Safe batch refuses output directory inside source directory",
             !ctrl.start(badReq, {}, &protErr) && protErr.find("source protection") != std::string::npos);

        StyleConvertRequest dotDotFooReq = badReq;
        dotDotFooReq.output_dir = batchIn / "..foo";
        std::string dotDotErr;
        TEST("P2-2 path-containment guard refuses '..foo' directory inside source directory (not misclassified as parent)",
             conv_detail::pathEqualsOrInside(batchIn / "..foo", batchIn) &&
             !conv_detail::pathEqualsOrInside(tmpRoot / "batch_in_sibling", batchIn) &&
             !ctrl.start(dotDotFooReq, {}, &dotDotErr) && dotDotErr.find("source protection") != std::string::npos);

        // P2-2 write failure propagation: pre-creating a directory where soundmap.txt must be written
        // forces writeTextFile() to fail -> controller MUST report snap.ok == false with non-empty error!
        {
            const fs::path writeFailOut = tmpRoot / "write_fail_out";
            const fs::path writeFailDiag = tmpRoot / "write_fail_diag";
            fs::create_directories(writeFailDiag / "soundmap.txt", ec);
            StyleConvertRequest wfReq{};
            wfReq.source_path = synthFull;
            wfReq.output_dir = writeFailOut;
            wfReq.allow_overwrite = true;
            wfReq.diagnostic_export = true;
            wfReq.diagnostic_dir = writeFailDiag;
            StyleConverterController wfCtrl;
            const bool wfStarted = wfCtrl.start(wfReq);
            wfCtrl.waitForCompletion();
            const auto wfSnap = wfCtrl.snapshot();
            TEST("P2-2 StyleConverterController propagates writeTextFile I/O failure as snap.ok==false",
                 wfStarted && wfSnap.finished && !wfSnap.ok && !wfSnap.error.empty() &&
                 !wfSnap.diagnostic_ok && wfSnap.stage_text.find("diagnostic bundle FAILED") != std::string::npos);
        }

        // Run real mixed batch in Mode B
        StyleConvertRequest batchReq{};
        batchReq.source_path = batchIn;
        batchReq.output_dir = batchOut;
        batchReq.batch_mode = true;
        batchReq.mode = ArrangementMode::ModeB_IntelligentAdaptation;
        const bool started = ctrl.start(batchReq);
        ctrl.waitForCompletion();
        const auto snap = ctrl.snapshot();
        const std::string sumMd   = snap.batch_summary_text;   // in memory only; nothing is written beside the .mid files

        TEST("Safe batch continues past mid-batch corrupt .sty & reports 2 ok, 1 failed, 1 skipped unsupported",
             started && snap.finished && !snap.cancelled &&
             snap.batch_succeeded == 2u && snap.batch_failed == 1u &&
             snap.batch_skipped_unsupported == 1u &&
             !fs::exists(batchOut / "batch_summary.json") && !fs::exists(batchOut / "BATCH_SUMMARY.md") &&
             fs::exists(batchOut / "01_valid_full.mid") && fs::exists(batchOut / "03_valid_pop.mid") &&
             std::distance(fs::directory_iterator(batchOut), fs::directory_iterator{}) == 2 &&
             sumMd.find("02_corrupt_mid.sty") != std::string::npos &&
             sumMd.find("04_notes.txt") != std::string::npos);

        // Safe overwrite prevention on batch output
        std::string bOwErr;
        const bool rerunStarted = ctrl.start(batchReq, {}, &bOwErr);
        ctrl.waitForCompletion();
        TEST("Safe batch refuses to replace existing <stem>.mid files when allow_overwrite=false",
             rerunStarted && ctrl.snapshot().batch_succeeded == 0u && ctrl.snapshot().batch_failed == 3u &&
             ctrl.snapshot().batch_summary_text.find("Refused to overwrite") != std::string::npos);
    }

    // ── 4. Cooperative Cancellation & Clean Destructor Join + TSan Concurrency Stress ──
    {
        const fs::path cancelIn = tmpRoot / "cancel_in";
        const fs::path cancelOut = tmpRoot / "cancel_out";
        fs::create_directories(cancelIn, ec);
        for (int i = 0; i < 6; ++i) {
            fs::copy_file(synthFull, cancelIn / ("style_" + std::to_string(i) + ".sty"),
                          fs::copy_options::overwrite_existing);
        }
        {
            StyleConverterController ctrl;
            StyleConvertRequest req{};
            req.source_path = cancelIn;
            req.output_dir = cancelOut;
            req.batch_mode = true;
            req.mode = ArrangementMode::ModeB_IntelligentAdaptation;
            const bool started = ctrl.start(req);
            ctrl.cancel();
            ctrl.waitForCompletion();
            const auto snap = ctrl.snapshot();
            TEST("Cooperative mid-run cancel stops cleanly with zero crash/leak",
                 started && snap.finished && !ctrl.isRunning());
        }

        // Concurrent controllers + snapshot polling under TSan (0 races!)
        std::atomic<int> tsanErrs{0};
        std::vector<std::thread> workers;
        for (int t = 0; t < 4; ++t) {
            workers.emplace_back([&, t]() {
                StyleConverterController c;
                StyleConvertRequest r{};
                r.source_path = (t % 2 == 0) ? synthFull : synthPop;
                r.output_dir = tmpRoot / ("tsan_out_" + std::to_string(t));
                r.mode = (t % 2 == 0) ? ArrangementMode::ModeA_Faithful : ArrangementMode::ModeB_IntelligentAdaptation;
                if (!c.start(r)) { tsanErrs.fetch_add(1); return; }
                while (c.isRunning()) {
                    const auto s = c.snapshot();
                    if (s.hardware_verified) tsanErrs.fetch_add(1);
                    std::this_thread::yield();
                }
                c.waitForCompletion();
                if (!c.snapshot().ok) tsanErrs.fetch_add(1);
            });
        }
        for (auto& th : workers) th.join();
        TEST("4-way concurrent StyleConverterController + live snapshot polling passes with 0 races",
             tsanErrs.load() == 0);
    }

    // ── 5. BUG-P6-01 Regression: Misleading Private Bank Names & Non-Bass Channel Octave Guard ──
    {
        // (a) Non-Bass Korg channel (Acc3 = 13) with TrackRole::Bass MUST NOT get Bass [24..55] bounds!
        std::vector<NoteSpan> padNotes = {
            {0, 1500, 48, 80}, {0, 1500, 52, 80}, {0, 1500, 55, 80}, {0, 1500, 60, 80}
        };
        CasmTrackView casm{};
        const auto norm = normalizeTrackToPa5xReference(padNotes, 13u, uasf::TrackRole::Bass, casm);
        TEST("BUG-P6-01 non-Bass channel (Acc3=13) with TrackRole::Bass is NOT octave-dropped into Bass range",
             norm.advice.octave_shift_applied == 0 && !norm.notes.empty() && norm.notes[0].pitch == 48u);

        // (b) Obscure private bank 63/99/118 named "Pad_Aux" on Bass channel playing mono low bass -> fail-closed!
        std::vector<NoteSpan> bassNotes = {
            {0, 350, 36, 98}, {384, 730, 43, 94}, {768, 1110, 36, 96}, {1152, 1500, 40, 92}
        };
        const auto profBass = profileTrackTimbre(63, 99, 118, "Pad_Aux", uasf::TrackRole::Bass, bassNotes, {}, 10, kBassCh);
        const auto profPad  = profileTrackTimbre(63, 97, 121, "BassAlt", uasf::TrackRole::Accompaniment, padNotes, {}, 13, 13u);
        TEST("BUG-P6-01 obscure private banks with signal-contradicting misleading names fail closed (conf <= 35)",
             profBass.confidence <= 35u && profPad.confidence <= 35u);
    }

    // ── 6. BUG-P6-02 & BUG-P6-07 Regressions: Arpeggio/Abstained Piano Deconflict + Abstained Guitar Vel Tame ──
    {
        Style st{};
        st.ppqn = 384; st.mpqn = 500000;
        Element el{"v1cv1", 4, 4, 1536, {}};
        el.events.push_back(Event{0, static_cast<uint8_t>(0xB0u | kBassCh), 0, 121});
        el.events.push_back(Event{0, static_cast<uint8_t>(0xC0u | kBassCh), 33, 0});
        el.events.push_back(Event{0, static_cast<uint8_t>(0xB0u | kAcc1Ch), 0, 121});
        el.events.push_back(Event{0, static_cast<uint8_t>(0xC0u | kAcc1Ch), 0, 0});
        el.events.push_back(Event{0, static_cast<uint8_t>(0xB0u | 12u), 0, 121});
        el.events.push_back(Event{0, static_cast<uint8_t>(0xC0u | 12u), 24, 0});
        el.events.push_back(Event{0, static_cast<uint8_t>(0xB0u | 15u), 0, 121});
        el.events.push_back(Event{0, static_cast<uint8_t>(0xC0u | 15u), 47, 0});

        addKorgNote(el, kBassCh, 0, 700, 36, 100);
        addKorgNote(el, kBassCh, 768, 1450, 43, 96);
        // Acc1 Piano (will be given Arpeggio / UnknownAbstain role): colliding < C3 notes 36, 43
        addKorgNote(el, kAcc1Ch, 0, 700, 36, 86);
        addKorgNote(el, kAcc1Ch, 0, 700, 43, 84);
        // Acc2 Guitar (will be given UnknownAbstain role): vel=126 MegaVoice spike
        addKorgNote(el, 12u, 0, 350, 52, 126);
        addKorgNote(el, 12u, 0, 350, 60, 92);
        // Acc5 Timpani (ch 15): MUST stay exempt < C3!
        addKorgNote(el, 15u, 0, 350, 36, 98);
        reorch_detail::canonicalSortEvents(el.events);
        st.elements.push_back(el);

        Report rep{};
        rep.tracks.push_back(TrackRow{10, kBassCh, "Bass", uasf::TrackRole::Bass, 0, 0, 0, 0, 33, "ElectricBass", "JBass", 0, 0, 0, false, "", "EXACT", 95, "JBass", 121, 29, 33, "DOC"});
        rep.tracks.push_back(TrackRow{11, kAcc1Ch, "GrandPno", uasf::TrackRole::Accompaniment, 0, 0, 0, 0, 0, "Piano", "Grand", 0, 0, 0, false, "", "EXACT", 95, "Grand", 121, 0, 0, "DOC"});
        rep.tracks.push_back(TrackRow{12, 12u, "OverGtr", uasf::TrackRole::Accompaniment, 0, 0, 0, 0, 24, "AcousticGuitar", "Nylon", 0, 0, 0, false, "", "EXACT", 95, "Nylon", 121, 0, 24, "DOC"});
        rep.tracks.push_back(TrackRow{15, 15u, "Timpani", uasf::TrackRole::Accompaniment, 0, 0, 0, 0, 47, "MalletPerc", "Timpani", 0, 0, 0, false, "", "EXACT", 95, "Timpani", 121, 0, 47, "DOC"});

        SemanticArrangementAnalysis sem{};
        sem.style_name = "BUG_P6_02_07";
        TrackRoleDecision d1{}; d1.target_channel = kAcc1Ch; d1.role = MusicalRole::Arpeggio;
        TrackRoleDecision d2{}; d2.target_channel = 12u; d2.role = MusicalRole::UnknownAbstain;
        sem.track_roles = {d1, d2};

        ReorchestrateOptions ro{};
        ro.mode = ArrangementMode::ModeB_IntelligentAdaptation;
        ro.enable_mode_b_base_rules = false; // Isolate Domains 2 & 4 directly!
        const auto res = reorchestrateForTarget(st, rep, sem, targetCapabilityProfile(TargetPlatformId::KorgPa5X), ro);
        const auto gtrAfter = reorch_detail::extractNotes(res.style.elements[0], 12u);
        const auto timpAfter = reorch_detail::extractNotes(res.style.elements[0], 15u);
        uint8_t maxGtrVel = 0;
        for (const auto& n : gtrAfter) maxGtrVel = std::max(maxGtrVel, n.vel);

        TEST("BUG-P6-02 Arpeggio/abstained Piano < C3 collisions resolved while Timpani stays exempt",
             res.ok && res.bass_piano_collisions_before == 2u && res.bass_piano_collisions_after == 0u &&
             !timpAfter.empty() && timpAfter[0].pitch == 36u);
        TEST("BUG-P6-07 abstained Guitar MegaVoice vel=126 spike tamed <= 114",
             maxGtrVel <= 114u);
    }

    // ── 7. BUG-P6-03 & BUG-P6-04 Regressions: Funk Slap Bass Guard + Flat 16th Snare Fill Crescendo ──
    {
        Style funk{};
        funk.ppqn = 384; funk.mpqn = 500000;
        Element v1{"v1cv1", 4, 4, 1536, {}};
        // Funk slap bass: mostly C2 (36) and G2 (43) with a single passing E2 (40) -> ONLY 1 non-root-fifth pc!
        addKorgNote(v1, kBassCh, 0, 180, 36, 108);
        addKorgNote(v1, kBassCh, 288, 360, 36, 98);
        addKorgNote(v1, kBassCh, 576, 700, 40, 100); // Single passing 3rd E2
        addKorgNote(v1, kBassCh, 768, 940, 43, 104);
        addKorgNote(v1, kBassCh, 1152, 1340, 36, 106);
        reorch_detail::canonicalSortEvents(v1.events);
        funk.elements.push_back(v1);

        // Flat 16th-note snare fill (8 x vel=94 in 2nd half) with softer hi-hats (vel=86 in 1st half -> m2 > m1!)
        Element f1{"f1cv1", 4, 4, 1536, {}};
        for (uint32_t k = 0; k < 4u; ++k) {
            addKorgNote(f1, kDrumCh, k * 192u, k * 192u + 60u, 42u, 86u);
        }
        for (uint32_t k = 0; k < 8u; ++k) {
            addKorgNote(f1, kDrumCh, 768u + k * 96u, 768u + k * 96u + 50u, 38u, 94u);
        }
        reorch_detail::canonicalSortEvents(f1.events);
        funk.elements.push_back(f1);

        const auto enh1 = enhanceStyle(funk, EnhanceOptions::recommended());
        const auto enh2 = enhanceStyle(enh1.style, EnhanceOptions::recommended());

        bool hasSpuriousCv2 = false;
        for (const auto& el : enh1.style.elements) {
            if (el.marker == "v1cv2") hasSpuriousCv2 = true;
        }
        std::vector<uint8_t> snareVels;
        for (const auto& el : enh1.style.elements) {
            if (el.marker == "f1cv1") {
                for (const auto& n : reorch_detail::extractNotes(el, kDrumCh)) {
                    if (n.pitch == 38u) snareVels.push_back(n.vel);
                }
            }
        }
        const auto w1 = write(enh1.style);
        const auto w2 = write(enh2.style);
        TEST("BUG-P6-03 Funk slap bass with single passing 3rd does NOT falsely trigger jazz_cv_melody_split",
             enh1.ok && !hasSpuriousCv2);
        TEST("BUG-P6-04 flat 2nd-half 16th snare roll receives bounded crescendo & is strictly Pass-2 idempotent",
             snareVels.size() == 8u && snareVels.back() > snareVels.front() &&
             w1.ok && w2.ok && w1.bytes == w2.bytes);
    }

    // ── 8. BUG-P6-05 & BUG-P6-06 Regressions: Anti-Circular Mode C Gate + Live Drum/Groove Toggles ──
    {
        // Build a clean differentiated style (V1..V4 already naturally rising) with a vel=127 drum ceiling hit
        Style clean{};
        clean.ppqn = 384; clean.mpqn = 500000;
        uasf::StyleDefinition uasf{};
        uasf.name = "BUG_P6_05_06"; uasf.tempo_bpm = 120; uasf.resolution = 480;
        const uint8_t vels[4] = {74, 84, 94, 104};
        const char* marks[4] = {"v1cv1", "v2cv1", "v3cv1", "v4cv1"};
        for (int vi = 0; vi < 4; ++vi) {
            Element el{marks[vi], 4, 4, 1536, {}};
            el.events.push_back(Event{0, static_cast<uint8_t>(0xB0u | kBassCh), 0, 121});
            el.events.push_back(Event{0, static_cast<uint8_t>(0xC0u | kBassCh), 33, 0});
            el.events.push_back(Event{0, static_cast<uint8_t>(0xB0u | kDrumCh), 0, 120});
            el.events.push_back(Event{0, static_cast<uint8_t>(0xC0u | kDrumCh), 0, 0});
            el.events.push_back(Event{0, static_cast<uint8_t>(0xB0u | kAcc1Ch), 0, 121});
            el.events.push_back(Event{0, static_cast<uint8_t>(0xC0u | kAcc1Ch), 88, 0});
            addKorgNote(el, kDrumCh, 0, 90, 36, (vi == 3) ? 127u : static_cast<uint8_t>(vels[vi] + 10));
            addKorgNote(el, kDrumCh, 384, 474, 38, static_cast<uint8_t>(vels[vi] + 4));
            addKorgNote(el, kDrumCh, 768, 858, 36, static_cast<uint8_t>(vels[vi] + 8));
            addKorgNote(el, kDrumCh, 1152, 1242, 38, static_cast<uint8_t>(vels[vi] + 6));
            addKorgNote(el, kBassCh, 0, 350, 36, static_cast<uint8_t>(vels[vi] + 6));
            addKorgNote(el, kBassCh, 768, 1110, 43, static_cast<uint8_t>(vels[vi] + 2));
            addKorgNote(el, kAcc1Ch, 0, 1450, 60, vels[vi]);
            addKorgNote(el, kAcc1Ch, 0, 1450, 64, vels[vi]);
            addKorgNote(el, kAcc1Ch, 0, 1450, 67, vels[vi]);
            reorch_detail::canonicalSortEvents(el.events);
            clean.elements.push_back(std::move(el));

            uasf::SectionDefinition sec{};
            sec.type = static_cast<uasf::SectionType>(static_cast<int>(uasf::SectionType::Main1) + vi);
            sec.name = marks[vi]; sec.bars = 1; sec.resolution = 480; sec.beats_per_bar = 4; sec.beat_note = 4;
            uasf.sections.push_back(std::move(sec));
        }
        Report rep{};
        rep.tracks.push_back(TrackRow{9, kDrumCh, "PopKit", uasf::TrackRole::Drum, 0, 0, 127, 0, 0, "DrumKit", "Pop", 0, 0, 0, false, "", "EXACT", 95, "Pop", 120, 0, 0, "DOC"});
        rep.tracks.push_back(TrackRow{10, kBassCh, "ElecBass", uasf::TrackRole::Bass, 0, 0, 0, 0, 33, "ElectricBass", "JBass", 0, 0, 0, false, "", "EXACT", 95, "JBass", 121, 29, 33, "DOC"});
        rep.tracks.push_back(TrackRow{11, kAcc1Ch, "WarmPad", uasf::TrackRole::Pad, 0, 0, 0, 0, 88, "SynthPad", "Pad", 0, 0, 0, false, "", "EXACT", 95, "Pad", 121, 0, 88, "DOC"});

        const auto sem = analyzeMusicalSemantics(uasf, &clean, &rep);
        const auto& pa5x = targetCapabilityProfile(TargetPlatformId::KorgPa5X);

        // BUG-P6-06a: enable_drum_perc_adaptation true vs false deterministically controls vel=127 taming!
        ReorchestrateOptions roOn{};
        roOn.mode = ArrangementMode::ModeB_IntelligentAdaptation;
        roOn.enable_mode_b_base_rules = false;
        roOn.enable_drum_perc_adaptation = true;
        ReorchestrateOptions roOff = roOn;
        roOff.enable_drum_perc_adaptation = false;
        const auto rOn  = reorchestrateForTarget(clean, rep, sem, pa5x, roOn);
        const auto rOff = reorchestrateForTarget(clean, rep, sem, pa5x, roOff);
        TEST("BUG-P6-06 enable_drum_perc_adaptation toggle deterministically controls drum ceiling adaptation",
             rOn.ok && rOff.ok && !rOn.plan_actions.empty() && rOff.plan_actions.empty());

        // BUG-P6-06b: max_groove_shift_ticks rolls back an AI proposal shifting onsets by 18 ticks (> 2.0)!
        GrooveShiftAiHook shiftHook(clean, 18u);
        ReorchestrateOptions roShift{};
        roShift.mode = ArrangementMode::ModeC_CreativeEnhancement;
        roShift.enable_mode_b_base_rules = false;
        roShift.enable_drum_perc_adaptation = false;
        roShift.enable_ai_proposals = true;
        roShift.ai_hook = &shiftHook;
        roShift.max_groove_shift_ticks = 2.0;
        const auto rShift = reorchestrateForTarget(clean, rep, sem, pa5x, roShift);
        TEST("BUG-P6-06 max_groove_shift_ticks rejects & rolls back AI proposal shifting groove by 18 ticks",
             rShift.rolled_back_to_faithful &&
             rShift.rollback_reason.find("groove microtiming shift") != std::string::npos);

        // BUG-P6-05: Pure Mode C velocity-arc-only nudge on clean style MUST be rejected -> retain Mode A!
        ReorchestrateOptions roC{};
        roC.mode = ArrangementMode::ModeC_CreativeEnhancement;
        roC.enable_mode_b_base_rules = false;
        roC.enable_drum_perc_adaptation = false;
        const auto candC = reorchestrateForTarget(clean, rep, sem, pa5x, roC);
        const auto decC = evaluateCandidateAcceptance(clean, rep, candC, pa5x, {}, nullptr, {}, nullptr, &sem);
        TEST("BUG-P6-05 circular Mode C velocity-arc-only nudge rejected on already-differentiated clean style",
             !decC.accepted && decC.fallback_to_faithful && !decC.rejection_reasons.empty());
    }

    fs::remove_all(tmpRoot, ec);
    std::printf("\n%d passed, %d failed\n", g_passes, g_failures);
    return g_failures ? 1 : 0;
}
