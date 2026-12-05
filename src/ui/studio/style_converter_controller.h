#ifndef AI_ARRANGER_UI_STUDIO_STYLE_CONVERTER_CONTROLLER_H
#define AI_ARRANGER_UI_STUDIO_STYLE_CONVERTER_CONTROLLER_H

// Phase 6 P6-M4: Asynchronous, UI-toolkit-agnostic Style Conversion & Batch Workflow Controller.
//
// Design & Safety Invariants:
//   * Runs the full Phase 3-5 conversion pipeline (--ppqn 384, BreakPolicy::Yamaha1BarCap,
//     Stages 1-6b quality pipeline, P5-M1..M5 semantic analysis, context sound advisory,
//     Mode A/B/C target re-orchestration, 4-layer Quality Intelligence & AI-Rejection Gate)
//     strictly on a dedicated background worker std::thread — ZERO blocking on the GUI
//     message thread and ZERO realtime audio callback touches!
//   * Default mode is ALWAYS Mode A ("Faithful — preserve original arrangement").
//   * Safe overwrite prevention (default OFF): refuses to overwrite source files, write into
//     the source directory, or clobber existing output bundles/directories unless explicitly
//     authorized (allow_overwrite = true).
//   * Clean cooperative cancellation via std::atomic<bool> cancel_requested_ and deterministic
//     worker thread join in destructor (zero leaked threads, 0 TSan races).
//   * Strictly preserves all Phase 6 HOLD & epistemic honesty locks:
//       hardwareVerified=false, l3Status=NOT_TESTED, nativeStyBinaryVerified=false,
//       Native .STY/.KST Export: HOLD.

#include "engine/uasf/serializer.h"
#include "exporters/korg/conversion_manifest.h"
#include "exporters/korg/genos_to_korg.h"
#include "exporters/korg/phase7_bundle.h"
#include "exporters/korg/sff1_route.h"
#include "exporters/korg/sound_map.h"
#include "importers/sff1/sff1_mapper.h"
#include "importers/sff1/sff1_reader.h"
#include "intelligence/quality_intelligence.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cerrno>
#ifdef __APPLE__
#include <stdio.h>   // renamex_np, RENAME_EXCL
#endif
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <functional>
#include <iomanip>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace ai_arranger::ui::studio {

namespace conv_detail {

inline std::string toLowerAscii(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

inline bool isYamahaStyleExt(const std::filesystem::path& p) {
    const std::string ext = toLowerAscii(p.extension().string());
    return ext == ".sty" || ext == ".prs" || ext == ".sst" || ext == ".bcs" || ext == ".pcs" || ext == ".fps";
}

inline bool writeTextFile(const std::filesystem::path& p, const std::string& s) {
    std::ofstream f(p, std::ios::binary);
    if (!f) return false;
    f.write(s.data(), static_cast<std::streamsize>(s.size()));
    f.close();
    return static_cast<bool>(f);
}

inline bool writeBytesFile(const std::filesystem::path& p, const std::vector<uint8_t>& b) {
    std::ofstream f(p, std::ios::binary);
    if (!f) return false;
    if (!b.empty()) {
        f.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
    }
    f.close();
    return static_cast<bool>(f);
}

// Phase 7.1 Standard Export: `<destDir>/<source filename minus ONLY its last extension>.mid`.
// Native path arithmetic keeps internal dots, spaces, Unicode and digits verbatim.
inline std::filesystem::path deriveOutputMidPath(const std::filesystem::path& source,
                                                 const std::filesystem::path& destDir) {
    std::filesystem::path name = source.filename().stem();
    name += ".mid";
    return destDir / name;
}

inline bool samePath(const std::filesystem::path& a, const std::filesystem::path& b) {
    std::error_code ec;
    if (std::filesystem::exists(a, ec) && std::filesystem::exists(b, ec)) {
        std::error_code eq;
        if (std::filesystem::equivalent(a, b, eq) && !eq) return true;
    }
    std::error_code e1, e2;
    const auto ca = std::filesystem::weakly_canonical(a, e1);
    const auto cb = std::filesystem::weakly_canonical(b, e2);
    return !e1 && !e2 && ca.lexically_normal() == cb.lexically_normal();
}

// Same-directory staging + atomic publication. With allow_overwrite=false the final step is a no-clobber
// hard link, so a file created by someone else after our pre-check is never replaced.
inline bool publishFileAtomic(const std::filesystem::path& dest, const std::vector<uint8_t>& bytes,
                              bool allowOverwrite, std::string& err) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path tmp = dest.parent_path() / ("." + dest.filename().string() + ".tmp" +
                                         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) { err = "Cannot create staging file next to the destination"; return false; }
        if (!bytes.empty()) f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        f.flush();
        if (!f) { fs::remove(tmp, ec); err = "Failed while writing the output file"; return false; }
    }
    if (allowOverwrite) {
        fs::rename(tmp, dest, ec);   // atomic replace on POSIX
        if (ec) { std::error_code rc; fs::remove(tmp, rc); err = "Cannot publish output file: " + ec.message(); return false; }
        return true;
    }
    std::error_code rc;
#ifdef __APPLE__
    // Atomic no-replace rename (also on FAT/exFAT sticks that lack hard links). EEXIST: someone created dest first.
    if (::renamex_np(tmp.c_str(), dest.c_str(), RENAME_EXCL) == 0) return true;
    if (errno == EEXIST) { fs::remove(tmp, rc); err = "Refused to overwrite existing " + dest.filename().string(); return false; }
#endif
    fs::create_hard_link(tmp, dest, ec);   // fails with EEXIST if dest exists: never clobbers
    if (ec && ec != std::errc::file_exists) {
        // No atomic no-replace primitive on this volume (e.g. FAT/exFAT): fail closed, never fall back to rename().
        fs::remove(tmp, rc);
        err = "Cannot publish without overwriting: atomic no-replace is unavailable on this volume (" + ec.message() +
              "); choose another folder or confirm overwrite";
        return false;
    }
    fs::remove(tmp, rc);
    if (ec) { err = "Refused to overwrite existing " + dest.filename().string() + " (" + ec.message() + ")"; return false; }
    return true;
}

inline std::string fmtSigned2(double v) {
    std::ostringstream o;
    o.imbue(std::locale::classic());
    o << std::fixed << std::setprecision(2) << (v >= 0.0 ? "+" : "") << v;
    return o.str();
}

inline std::string fmtUnsigned2(double v) {
    std::ostringstream o;
    o.imbue(std::locale::classic());
    o << std::fixed << std::setprecision(2) << v;
    return o.str();
}

inline bool sanitizeStem(const std::filesystem::path& relPath, std::string& outStem) {
    for (const auto& part : relPath) {
        if (part == "..") return false;
    }
    std::filesystem::path withoutExt = relPath;
    withoutExt.replace_extension("");
    const std::string raw = withoutExt.generic_string();
    std::string clean;
    clean.reserve(raw.size() + 4);
    for (unsigned char c : raw) {
        if (c == '/' || c == '\\') {
            clean += "__";
        } else if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                   c == '_' || c == '-' || c == '.') {
            clean.push_back(static_cast<char>(c));
        } else {
            clean.push_back('_');
        }
    }
    while (!clean.empty() && (clean.front() == '.' || clean.front() == '_')) clean.erase(clean.begin());
    while (!clean.empty() && clean.back() == '.') clean.pop_back();
    if (clean.empty() || clean == "." || clean == ".." || clean.find("..") != std::string::npos) {
        return false;
    }
    outStem = std::move(clean);
    return true;
}

inline bool pathEqualsOrInside(const std::filesystem::path& candidate, const std::filesystem::path& base) {
    auto normalize = [](const std::filesystem::path& p) -> std::filesystem::path {
        std::error_code ec;
        const auto canon = std::filesystem::weakly_canonical(p, ec);
        if (!ec && !canon.empty()) return canon.lexically_normal();
        std::error_code aec;
        const auto abs = std::filesystem::absolute(p, aec);
        return (!aec && !abs.empty()) ? abs.lexically_normal() : p.lexically_normal();
    };
    auto components = [](const std::filesystem::path& p) {
        std::vector<std::filesystem::path> out;
        for (const auto& part : p) {
            if (part.empty() || part == ".") continue;
            out.push_back(part);
        }
        return out;
    };
    const auto candParts = components(normalize(candidate));
    const auto baseParts = components(normalize(base));
    if (baseParts.empty() || candParts.size() < baseParts.size()) return false;
    for (size_t i = 0; i < baseParts.size(); ++i) {
        if (candParts[i] != baseParts[i]) return false;
    }
    return true;
}

} // namespace conv_detail

// Exact Section 7.1 conversion mode labels + Phase 7 Mode 0 Reference (Mode A is ALWAYS default!).
inline const char* conversionModeUiLabel(intelligence::ArrangementMode m) noexcept {
    switch (m) {
        case intelligence::ArrangementMode::Mode0_Reference:
            return "Reference — strict faithful (lossless-first)";
        case intelligence::ArrangementMode::ModeA_Faithful:
            return "Faithful — preserve original arrangement";
        case intelligence::ArrangementMode::ModeB_IntelligentAdaptation:
            return "Adaptive — optimize for target instrument";
        case intelligence::ArrangementMode::ModeC_CreativeEnhancement:
            return "Creative — optional arrangement enhancement";
    }
    return "Faithful — preserve original arrangement";
}

// Explicit honest target platform labels (never implies unvalidated native export!).
inline const char* targetPlatformUiLabel(intelligence::TargetPlatformId id) noexcept {
    switch (id) {
        case intelligence::TargetPlatformId::KorgPa5X:
            return "Korg Pa5X (SMF0 Import-Ready — Gate 3)";
        case intelligence::TargetPlatformId::YamahaGenos2:
            return "Yamaha Genos2 (Capability Analysis Only — Not Yet Validated)";
        case intelligence::TargetPlatformId::KorgPa4XPa1000:
            return "Korg Pa4X / Pa1000 (Capability Analysis Only — Not Yet Validated)";
        case intelligence::TargetPlatformId::KetronEvent:
            return "Ketron Event (Capability Analysis Only — Not Yet Validated)";
        case intelligence::TargetPlatformId::RolandEA7BK:
            return "Roland E-A7 / BK (Capability Analysis Only — Not Yet Validated)";
    }
    return "Korg Pa5X (SMF0 Import-Ready — Gate 3)";
}

inline std::string nonPa5xExportNotice(intelligence::TargetPlatformId id) {
    if (id == intelligence::TargetPlatformId::KorgPa5X) return {};
    const auto& prof = intelligence::targetCapabilityProfile(id);
    return "TARGET_CAPABILITY_PLAN_ONLY — PA5X_SMF0_FORMAT_EXPORTED: Capability profile evaluated for " +
           prof.display_name + "; exported SMF0 remains Korg Pa5X marker format (non-Pa5X native exporters not implemented).";
}

struct SourceDetectionResult {
    bool        supported = false;
    bool        is_batch_folder = false;
    bool        cancelled = false;
    std::string platform_label;
    uint32_t    detected_style_files = 0;
    uint32_t    unsupported_files = 0;
};

// Fast read-only source platform & format detector (never modifies source!).
// Supports an optional cooperative cancellation callback for background folder scans.
inline SourceDetectionResult detectStyleSource(
    const std::filesystem::path& path,
    const std::function<bool()>& shouldCancel = {}) {
    SourceDetectionResult res{};
    if (shouldCancel && shouldCancel()) {
        res.cancelled = true;
        return res;
    }
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        res.platform_label = "Source path not found";
        return res;
    }
    if (std::filesystem::is_directory(path, ec)) {
        res.is_batch_folder = true;
        for (const auto& de : std::filesystem::recursive_directory_iterator(
                 path, std::filesystem::directory_options::skip_permission_denied, ec)) {
            if (shouldCancel && shouldCancel()) {
                res.cancelled = true;
                return res;
            }
            std::error_code eec;
            if (de.is_symlink(eec) || !de.is_regular_file(eec)) continue;
            if (conv_detail::isYamahaStyleExt(de.path())) {
                ++res.detected_style_files;
            } else {
                const std::string fn = de.path().filename().string();
                if (!fn.empty() && fn[0] != '.') ++res.unsupported_files;
            }
        }
        res.supported = (res.detected_style_files > 0u);
        res.platform_label =
            "Yamaha Genos/Tyros SFF1/SFF2 Folder (" + std::to_string(res.detected_style_files) +
            " style file(s)" +
            (res.unsupported_files > 0u ? (", " + std::to_string(res.unsupported_files) + " unsupported skipped") : "") +
            ")";
        return res;
    }
    if (!std::filesystem::is_regular_file(path, ec)) {
        res.platform_label = "Not a regular file or folder";
        return res;
    }
    if (!conv_detail::isYamahaStyleExt(path)) {
        res.platform_label = "Unsupported format (" + path.extension().string() +
                             " — expected Yamaha .sty/.prs/.sst/.bcs/.pcs/.fps)";
        return res;
    }
    // Lightweight read-only SFF1 vs SFF2 header scan (first 4 KiB)
    std::ifstream f(path, std::ios::binary);
    std::string head(4096, '\0');
    f.read(head.data(), static_cast<std::streamsize>(head.size()));
    head.resize(static_cast<size_t>(std::max<std::streamsize>(0, f.gcount())));
    res.supported = true;
    res.detected_style_files = 1u;
    if (head.find("SFF2") != std::string::npos) {
        res.platform_label = "Yamaha Genos/Tyros SFF2 (" + path.extension().string() + ")";
    } else if (head.find("SFF1") != std::string::npos) {
        res.platform_label = "Yamaha Genos/Tyros SFF1 (" + path.extension().string() + ")";
    } else if (head.size() >= 4u && head.compare(0, 4, "MThd") == 0) {
        res.platform_label = "Yamaha Genos/Tyros SFF1/SFF2 (" + path.extension().string() + ")";
    } else {
        res.platform_label = "Yamaha Style candidate (" + path.extension().string() + " — header unverified)";
    }
    return res;
}

inline bool parseLockedTracksCsv(std::string_view csv, std::set<uint8_t>& out) {
    out.clear();
    if (csv.empty()) return true;
    std::stringstream ss{std::string(csv)};
    std::string tok;
    while (std::getline(ss, tok, ',')) {
        // Trim ASCII whitespace
        size_t s = 0;
        while (s < tok.size() && std::isspace(static_cast<unsigned char>(tok[s]))) ++s;
        size_t e = tok.size();
        while (e > s && std::isspace(static_cast<unsigned char>(tok[e - 1]))) --e;
        const std::string t = conv_detail::toLowerAscii(tok.substr(s, e - s));
        if (t.empty()) continue;
        if (t == "bass" || t == "8") out.insert(exporters::korg::kBassCh);
        else if (t == "drum" || t == "9") out.insert(exporters::korg::kDrumCh);
        else if (t == "perc" || t == "10") out.insert(exporters::korg::kPercCh);
        else if (t == "acc1" || t == "11") out.insert(11u);
        else if (t == "acc2" || t == "12") out.insert(12u);
        else if (t == "acc3" || t == "13") out.insert(13u);
        else if (t == "acc4" || t == "14") out.insert(14u);
        else if (t == "acc5" || t == "15") out.insert(15u);
        else return false;
    }
    return true;
}

struct StyleConvertRequest {
    std::filesystem::path         source_path;
    std::filesystem::path         output_dir;
    bool                          batch_mode = false;
    bool                          flat_batch = false;
    bool                          allow_overwrite = false; // Safe default: NEVER overwrite existing outputs!
    intelligence::ArrangementMode mode = intelligence::ArrangementMode::ModeA_Faithful; // ALWAYS Mode A default!
    intelligence::TargetPlatformId target = intelligence::TargetPlatformId::KorgPa5X;
    std::set<uint8_t>             locked_channels;
    uint16_t                      ppqn = 384;
    exporters::korg::BreakPolicy  break_policy = exporters::korg::BreakPolicy::Yamaha1BarCap;
    // Phase 7.1: Standard Export writes exactly `<OriginalStem>.mid` into output_dir. Engineering artifacts are
    // written ONLY when diagnostic_export is true, and only into diagnostic_dir (never into output_dir).
    bool                          diagnostic_export = false;
    std::filesystem::path         diagnostic_dir;
};

enum class ExportStatus : uint8_t { None = 0, Success, ReviewRequired, Rejected };
inline const char* exportStatusLabel(ExportStatus s) noexcept {
    switch (s) {
        case ExportStatus::Success: return "SUCCESS";
        case ExportStatus::ReviewRequired: return "REVIEW_REQUIRED";
        case ExportStatus::Rejected: return "REJECTED";
        case ExportStatus::None: break;
    }
    return "NONE";
}

struct StyleConvertSnapshot {
    bool        running = false;
    bool        finished = false;
    bool        cancelled = false;
    bool        ok = false;
    bool        batch_mode = false;
    uint32_t    current_index = 0;
    uint32_t    total_files = 0;
    double      progress_0_1 = 0.0;
    std::string stage_text = "Idle";
    std::string current_file;
    std::string error;

    // Provenance & Honest Epistemic Status
    bool        hardware_verified = false;
    std::string l3_status = "NOT_TESTED";
    std::string status_banner =
        "L2 OFFLINE PASS — Hardware Validation HOLD / NOT_TESTED | Native .STY/.KST Export: HOLD";
    std::string requested_mode_label;
    std::string effective_mode_label;
    std::string gate_decision_label;
    std::string target_label;
    std::string target_export_notice;

    // Report Views for UI inspection
    std::string summary_report_text;
    std::string track_inspection_text;
    std::string mode_comparison_text;
    std::string style_edit_sheet_text;
    std::string batch_summary_text;

    // Phase 7.1 unified result
    ExportStatus             status = ExportStatus::None;
    std::vector<std::string> warnings;           // concise human warnings (also shown in-app)
    bool                     diagnostic_requested = false;
    bool                     diagnostic_ok = false;
    std::string              diagnostic_error;
    std::filesystem::path    diagnostic_dir;

    // Output paths
    std::filesystem::path output_dir;
    std::filesystem::path output_mid_path;
    std::filesystem::path batch_summary_json_path;
    std::filesystem::path batch_summary_md_path;

    // Batch counters
    uint32_t    batch_succeeded = 0;
    uint32_t    batch_failed = 0;
    uint32_t    batch_skipped_unsupported = 0;
    uint32_t    batch_cancelled_remaining = 0;
};

class StyleConverterController {
public:
    using ProgressCallback = std::function<void()>;

    StyleConverterController() = default;
    ~StyleConverterController() {
        cancel();
        joinWorker();
    }

    StyleConverterController(const StyleConverterController&) = delete;
    StyleConverterController& operator=(const StyleConverterController&) = delete;

    bool isRunning() const noexcept {
        return running_.load(std::memory_order_acquire);
    }

    void cancel() noexcept {
        cancel_requested_.store(true, std::memory_order_release);
    }

    // Wait for any active background conversion to finish (used by tests & destructor; NEVER call on UI thread during work!).
    void waitForCompletion() {
        joinWorker();
    }

    StyleConvertSnapshot snapshot() const {
        std::lock_guard<std::mutex> lk(mu_);
        return snap_;
    }

    // Starts single-file or batch conversion strictly off-thread. Returns false immediately if busy or invalid request.
    bool start(const StyleConvertRequest& req, ProgressCallback on_update = {}, std::string* out_error = nullptr) {
        if (running_.exchange(true, std::memory_order_acq_rel)) {
            if (out_error) *out_error = "A conversion is already running; wait for it to finish or cancel it first.";
            return false;
        }
        // Join any previous finished thread before launching the new worker.
        joinWorker();

        // Fast fail-closed validation on caller thread (microseconds; zero heavy I/O).
        std::string preErr;
        if (req.source_path.empty()) {
            preErr = "Select a source Yamaha .sty file or folder first.";
        } else if (req.output_dir.empty()) {
            preErr = "Select an output folder first.";
        } else {
            std::error_code ec;
            if (!std::filesystem::exists(req.source_path, ec)) {
                preErr = "Source path does not exist: " + req.source_path.string();
            } else if (req.batch_mode && !std::filesystem::is_directory(req.source_path, ec)) {
                preErr = "Batch mode requires a source folder: " + req.source_path.string();
            } else if (!req.batch_mode && !std::filesystem::is_regular_file(req.source_path, ec)) {
                preErr = "Single-file mode requires a regular style file: " + req.source_path.string();
            } else if (!req.batch_mode && !conv_detail::isYamahaStyleExt(req.source_path)) {
                preErr = "Unsupported file format (expected Yamaha .sty/.prs/.sst/.bcs/.pcs/.fps): " +
                         req.source_path.filename().string();
            } else if (req.batch_mode && conv_detail::pathEqualsOrInside(req.output_dir, req.source_path)) {
                preErr = "Refused: output folder must not equal or be inside the source folder (source protection).";
            } else if (!req.batch_mode && conv_detail::pathEqualsOrInside(req.output_dir, req.source_path)) {
                preErr = "Refused: output path must not overwrite the source file.";
            } else if (req.diagnostic_export &&
                       (req.diagnostic_dir.empty() ||
                        conv_detail::pathEqualsOrInside(req.diagnostic_dir, req.output_dir) ||
                        conv_detail::pathEqualsOrInside(req.output_dir, req.diagnostic_dir) ||
                        conv_detail::pathEqualsOrInside(req.diagnostic_dir, req.source_path))) {
                preErr = "Diagnostic export needs its own folder, separate from the output folder and the source.";
            } else if (!req.batch_mode) {
                const auto mid = conv_detail::deriveOutputMidPath(req.source_path, req.output_dir);
                if (conv_detail::samePath(mid, req.source_path)) {
                    preErr = "Refused: output file would overwrite the source file.";
                } else if (!req.allow_overwrite && std::filesystem::exists(mid, ec)) {
                    preErr = "OVERWRITE_CONFIRMATION_REQUIRED: " + mid.filename().string() +
                             " already exists in the output folder; confirm overwrite or choose another folder.";
                }
            }
        }

        if (!preErr.empty()) {
            {
                std::lock_guard<std::mutex> lk(mu_);
                snap_ = StyleConvertSnapshot{};
                snap_.running = false;
                snap_.finished = true;
                snap_.ok = false;
                snap_.batch_mode = req.batch_mode;
                snap_.stage_text = "Refused";
                snap_.error = preErr;
                snap_.summary_report_text = "Conversion refused: " + preErr + "\n";
            }
            running_.store(false, std::memory_order_release);
            if (out_error) *out_error = preErr;
            if (on_update) on_update();
            return false;
        }

        cancel_requested_.store(false, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lk(mu_);
            snap_ = StyleConvertSnapshot{};
            snap_.running = true;
            snap_.finished = false;
            snap_.batch_mode = req.batch_mode;
            snap_.stage_text = req.batch_mode ? "Scanning batch folder..." : "Starting conversion...";
            snap_.requested_mode_label = conversionModeUiLabel(req.mode);
            snap_.target_label = targetPlatformUiLabel(req.target);
            snap_.target_export_notice = nonPa5xExportNotice(req.target);
            snap_.output_dir = req.output_dir;
        }
        if (on_update) on_update();

        worker_ = std::thread([this, req, cb = std::move(on_update)]() {
            runWorker(req, cb);
        });
        return true;
    }

private:
    struct SingleExecResult {
        bool ok = false;
        bool cancelled = false;
        std::string error;
        exporters::korg::ConversionManifest manifest;
        std::string summary_text;
        std::string track_text;
        std::string mode_comp_text;
        std::string edit_sheet_text;
        std::filesystem::path mid_path;
        std::string effective_mode_label;
        std::string gate_decision_label;
        ExportStatus status = ExportStatus::None;
        std::vector<std::string> warnings;
        bool diagnostic_ok = true;
        std::string diagnostic_error;
    };

    void joinWorker() {
        if (worker_.joinable()) {
            worker_.join();
        }
    }

    void notifyUpdate(const ProgressCallback& cb) {
        if (cb) cb();
    }

    bool cancelled() const noexcept {
        return cancel_requested_.load(std::memory_order_acquire);
    }

    SingleExecResult executeOne(const std::filesystem::path& inputPath,
                                const std::filesystem::path& destDir,
                                const std::filesystem::path& diagDir,
                                const StyleConvertRequest& req,
                                bool updateDetailedStage,
                                const ProgressCallback& cb) {
        using namespace exporters::korg;
        SingleExecResult out{};
        const std::string baseName = inputPath.filename().string();
        const auto& targetProf = intelligence::targetCapabilityProfile(req.target);
        const std::string targetNotice = nonPa5xExportNotice(req.target);

        auto setStage = [&](const std::string& st, double prog) {
            if (!updateDetailedStage) return;
            {
                std::lock_guard<std::mutex> lk(mu_);
                snap_.stage_text = st;
                snap_.progress_0_1 = prog;
                snap_.current_file = baseName;
            }
            notifyUpdate(cb);
        };

        if (cancelled()) { out.cancelled = true; out.error = "Cancelled by user"; return out; }

        uint64_t inputSize = 0;
        const std::string inputSha = manifest_detail::sha256FileHex(inputPath, inputSize);

        ConversionOptionsRecord optRecord{};
        optRecord.mode = "quality";
        optRecord.ppqn = req.ppqn;
        optRecord.break_policy = (req.break_policy == BreakPolicy::Yamaha1BarCap) ? "cap" : "withhold";
        optRecord.auto_sound_map = true;
        out.manifest.input_filename = baseName;
        out.manifest.input_size_bytes = inputSize;
        out.manifest.input_sha256 = inputSha;
        out.manifest.options = optRecord;

        // Stage 1: Parse SFF1/SFF2
        setStage("Parsing Yamaha style (" + baseName + ")...", 0.15);
        importers::sff1::Sff1Reader reader;
        const auto parsed = reader.parseFile(inputPath.string());
        if (!parsed.success) {
            out.error = "Import failed: " + parsed.error;
            out.manifest.ok = false;
            out.manifest.error = out.error;
            out.manifest.reader_warnings = parsed.warnings;
            return out;
        }
        if (cancelled()) { out.cancelled = true; out.error = "Cancelled by user"; return out; }

        importers::sff1::Sff1ToUasfMapper toUasf;
        const auto canon = toUasf.map(parsed);
        if (!canon.success) {
            out.error = "UASF mapping failed: " + canon.error;
            out.manifest.ok = false;
            out.manifest.error = out.error;
            return out;
        }
        if (cancelled()) { out.cancelled = true; out.error = "Cancelled by user"; return out; }

        // Stage 2: Deterministic Conversion (Mode 0 Reference OR REFERENCE_TRANSLATOR_V1 default)
        const bool isReferenceMode = (req.mode == intelligence::ArrangementMode::Mode0_Reference);
        setStage(isReferenceMode ? "Converting (Mode 0 Reference — strict faithful)..."
                                 : "Converting (REFERENCE_TRANSLATOR_V1)...", 0.38);
        MapOptions mapOpt = isReferenceMode ? MapOptions::reference() : MapOptions::referenceTranslatorV1();
        mapOpt.ppqn = req.ppqn;
        mapOpt.break_policy = req.break_policy;
        mapOpt.route = routeFromCasm(parsed);
        if (!isReferenceMode) {
            mapOpt.section_tempos = sectionTemposFromSff1(parsed);
        }
        mapOpt.capture_soundmap_dump = true;
        mapOpt.capture_style_edit_sheet = true;
        mapOpt.soundmap_style_name = baseName;

        const auto mapped = mapToKorg(canon.style, mapOpt);
        if (!mapped.ok) {
            out.error = "Conversion failed: " + mapped.error;
            out.manifest.ok = false;
            out.manifest.error = out.error;
            return out;
        }
        if (cancelled()) { out.cancelled = true; out.error = "Cancelled by user"; return out; }

        // Stage 3: Phase 5 Musical Intelligence (P5-M1..M5)
        setStage("Running Phase 5 Semantic & Quality Intelligence...", 0.62);
        intelligence::SemanticAnalyzeOptions semOpt{};
        semOpt.target_platform = req.target;
        const auto sem = intelligence::analyzeMusicalSemantics(canon.style, &mapped.style, &mapped.report, semOpt);

        intelligence::ContextSoundMatchOptions csmOpt{};
        csmOpt.target_platform = req.target;
        csmOpt.enabled = false; // Advisory only; Stage-5 verified soundmap untouched
        const auto csm = intelligence::matchSoundsInContext(sem, targetProf, mapOpt.sounds, nullptr, csmOpt);

        if (cancelled()) { out.cancelled = true; out.error = "Cancelled by user"; return out; }

        intelligence::ReorchestrateOptions roOpt{};
        roOpt.mode = req.mode;
        roOpt.target_platform = req.target;
        roOpt.locked_channels = req.locked_channels;
        roOpt.context_sounds = &csm;
        const auto reorch = intelligence::reorchestrateForTarget(mapped.style, mapped.report, sem, targetProf, roOpt);

        const Style* styleToWrite = &mapped.style;
        intelligence::QualityIntelligenceReport qiReport{};
        std::optional<intelligence::CandidateGateDecision> gateDec;
        std::string effModeStr = intelligence::arrangementModeName(
            isReferenceMode ? intelligence::ArrangementMode::Mode0_Reference
                            : intelligence::ArrangementMode::ModeA_Faithful);
        std::string gateStr = isReferenceMode ? "BASELINE_MODE_0_REFERENCE" : "BASELINE_MODE_A";

        if (isReferenceMode || req.mode == intelligence::ArrangementMode::ModeA_Faithful) {
            qiReport = intelligence::evaluateQualityIntelligence(
                mapped.style, mapped.report, targetProf, req.mode,
                &mapped.style, req.locked_channels, nullptr, nullptr, &sem);
        } else {
            gateDec = intelligence::evaluateCandidateAcceptance(
                mapped.style, mapped.report, reorch, targetProf, {}, nullptr,
                req.locked_channels, nullptr, &sem);
            if (gateDec->accepted) {
                styleToWrite = &reorch.style;
                qiReport = gateDec->candidate_report;
                effModeStr = intelligence::arrangementModeName(reorch.effective_mode);
                gateStr = "ACCEPTED";
            } else {
                styleToWrite = &mapped.style;
                qiReport = gateDec->baseline_report;
                effModeStr = intelligence::arrangementModeName(intelligence::ArrangementMode::ModeA_Faithful);
                gateStr = "REJECTED_FALLBACK_TO_MODE_A";
            }
        }
        if (cancelled()) { out.cancelled = true; out.error = "Cancelled by user"; return out; }

        // Stage 4: Write -> Re-Parse -> Independent Korg Validator
        setStage("Validating & writing output bundle...", 0.85);
        const auto written = write(*styleToWrite);
        if (!written.ok) {
            out.error = "SMF write failed: " + written.error;
            out.manifest.ok = false;
            out.manifest.error = out.error;
            return out;
        }
        const auto reparsed = parse(written.bytes);
        const auto errs = reparsed.ok ? validate(reparsed.style) : std::vector<std::string>{reparsed.error};
        if (!errs.empty()) {
            out.error = "SMF validation failed: " + errs.front();
            out.manifest.ok = false;
            out.manifest.error = out.error;
            return out;
        }

        const bool diag = req.diagnostic_export && !diagDir.empty();
        std::string diagErr;
        std::error_code ec;
        std::filesystem::path p5Dir = diagDir / "p5_intelligence";
        if (diag) {
            std::filesystem::create_directories(p5Dir, ec);
            if (ec) diagErr = "Cannot create diagnostic folder: " + ec.message();
        }
        auto dtext = [&](const std::filesystem::path& p, const std::string& t) {
            if (!diag || !diagErr.empty()) return;
            if (!conv_detail::writeTextFile(p, t)) diagErr = "Failed to write diagnostic file: " + p.filename().string();
        };

        std::vector<ArtifactEntry> artifacts;
        auto addMemArt = [&](const std::string& role, const std::string& rel, const std::vector<uint8_t>& b) {
            artifacts.push_back({role, rel, static_cast<uint64_t>(b.size()), manifest_detail::sha256Hex(b.data(), b.size())});
        };
        auto addTextArt = [&](const std::string& role, const std::string& rel, const std::string& t) {
            artifacts.push_back({role, rel, static_cast<uint64_t>(t.size()), manifest_detail::sha256Hex(t)});
        };
        addMemArt("smf", "converted.mid", written.bytes);

        uasf::UasfSerializer uasfSer;
        const auto serRes = uasfSer.serialize(canon.style);
        if (serRes.success) {
            if (diag && diagErr.empty() && !conv_detail::writeBytesFile(diagDir / "style.uasf", serRes.data))
                diagErr = "Failed to write diagnostic file: style.uasf";
            addMemArt("uasf", "style.uasf", serRes.data);
        }

        // Phase 7 P7-M2: Deterministic Event Provenance Ledger & Round-Trip Validation
        auto ledgerToWrite = mapped.report.fidelity_ledger;
        ledgerToWrite.style_name = baseName;
        if (gateDec.has_value() && gateDec->accepted) {
            const std::string effMode =
                (reorch.effective_mode == intelligence::ArrangementMode::ModeC_CreativeEnhancement)
                    ? "enhance"
                    : "adapt";
            exporters::korg::quality::reconcileLedgerForReorchestratedStyle(
                ledgerToWrite, mapped.style, *styleToWrite, effMode);
        }
        // Phase 7 P7-M7/M8: independent validator + 13-dimension acceptance gate on the bytes actually written.
        const std::string effTok = isReferenceMode ? "reference"
            : (effModeStr.find("ModeB") == 0 ? "adapt" : effModeStr.find("ModeC") == 0 ? "enhance" : "faithful");
        exporters::korg::quality::Phase7BundleInputs bIn;
        Report gateReport = mapped.report;
        gateReport.fidelity_ledger = ledgerToWrite;
        bIn.gate.source = &canon.style;
        // CCR-05 R3 P2-2: Pass the post-serialization parsed `reparsed.style` so any serialization
        // pitch/event drift is caught by the acceptance gate's output cross-check!
        bIn.gate.final_style = reparsed.ok ? &reparsed.style : styleToWrite;
        bIn.gate.report = &gateReport;
        bIn.gate.requested_mode = isReferenceMode ? "reference" : std::string(intelligence::arrangementModeName(req.mode));
        bIn.gate.effective_mode = effTok;
        bIn.gate.genre_evidence = exporters::korg::quality::genreEvidenceName(intelligence::genreEvidenceFrom(sem));
        bIn.gate.break_withheld_by_policy = req.break_policy == BreakPolicy::Withhold;
        if (gateDec.has_value() && gateDec->accepted)
            for (const auto& act : reorch.plan_actions) bIn.gate.mode_b_rule_ids.push_back(act.action_id + "/" + act.domain);
        bIn.baseline = &mapped.style;
        bIn.smf_bytes = &written.bytes;
        bIn.gate_decision = gateStr;
        bIn.style_name = baseName;
        const auto p7 = exporters::korg::quality::buildPhase7Bundle(bIn);

        // Unified fail-closed status: a REJECTED candidate is never published as a validated .mid.
        ExportStatus status = ExportStatus::Success;
        if (p7.smf.verdict == "FAIL" || p7.gate.verdict == "REJECT") {
            status = ExportStatus::Rejected;
            out.error = std::string("Rejected (never published): validator ") + p7.smf.verdict + ", gate " + p7.gate.verdict;
            for (const auto& rr : p7.gate.reject_reasons) out.error += "; " + rr;
        } else if (p7.smf.verdict != "PASS" || p7.gate.verdict != "ACCEPT") {
            status = ExportStatus::ReviewRequired;
        }
        for (const auto& d : p7.gate.dimensions)
            if (d.verdict != "PASS") out.warnings.push_back(d.verdict + ": " + d.id + " - " + d.detail);
        for (const auto& c : p7.smf.checks)
            if (c.applicable && c.status != "PASS")
                out.warnings.push_back(c.status + ": " + c.id + " " + c.name);
        {
            size_t unresolved = 0;
            for (const auto& t : mapped.report.tracks)
                if (t.korg_ch != 0xFF && (t.match_status == "UNRESOLVED_LOW_CONFIDENCE" || t.target == "UNRESOLVED")) ++unresolved;
            if (unresolved) out.warnings.push_back(std::to_string(unresolved) + " track(s) need a sound chosen by hand on the instrument");
            if (!mapped.report.allocation_compromises.empty())
                out.warnings.push_back(std::to_string(mapped.report.allocation_compromises.size()) +
                                       " part(s) could not fit the 8 Korg style tracks");
        }
        out.status = status;

        const std::string soundmapText = mapped.report.soundmap_dump.empty()
                                             ? soundMapTemplate(mapped.report, baseName)
                                             : mapped.report.soundmap_dump;
        const std::string soundmapOut = soundmapText + p7.soundmap_addendum;
        dtext(diagDir / "soundmap.txt", soundmapOut);
        addTextArt("soundmap", "soundmap.txt", soundmapOut);

        const std::string editSheetFinal = exporters::korg::quality::stampTierStatus(
            mapped.report.style_edit_sheet_md + p7.edit_sheet_addendum, p7, true);
        dtext(diagDir / "style_edit_sheet.md", editSheetFinal);
        addTextArt("style_edit_sheet", "style_edit_sheet.md", editSheetFinal);
        dtext(diagDir / "pa5x_smf_validation.json", p7.smf_json);
        addTextArt("pa5x_smf_validation", "pa5x_smf_validation.json", p7.smf_json);
        dtext(diagDir / "acceptance_report.json", p7.gate_json);
        addTextArt("independent_acceptance", "acceptance_report.json", p7.gate_json);

        std::string reportMd = "Input: " + baseName + "\nTarget: " + std::string(targetPlatformUiLabel(req.target)) + "\n";
        if (!targetNotice.empty()) reportMd += "Notice: " + targetNotice + "\n";
        reportMd += "Mode Requested: " + std::string(conversionModeUiLabel(req.mode)) + "\n";
        reportMd += "Mode Effective: " + effModeStr + " (" + gateStr + ")\n";
        reportMd += "Status: L2 OFFLINE PASS — Hardware Validation HOLD / NOT_TESTED | Native .STY/.KST Export: HOLD\n\n";
        reportMd += formatReport(mapped.report, *styleToWrite);
        reportMd += "\nValidator: PASS (" + std::to_string(reparsed.style.elements.size()) + " elements)\n";
        reportMd += "\n" + p7.gate_md + "\n" + p7.smf_md;
        dtext(diagDir / "report.md", reportMd);
        addTextArt("report", "report.md", reportMd);

        const auto prelim = buildConversionManifest(
            baseName, inputSize, inputSha, optRecord, mapped.report, *styleToWrite,
            parsed.warnings, parsed.xg_sysex.malformed_count, {});
        const std::string unresMd = formatUnresolvedSoundsMd(prelim);
        dtext(diagDir / "unresolved_sounds.md", unresMd);
        addTextArt("unresolved_sounds", "unresolved_sounds.md", unresMd);

        const std::string ledgerJson = exporters::korg::quality::formatFidelityLedgerJson(ledgerToWrite);
        dtext(diagDir / "fidelity_ledger.json", ledgerJson);
        addTextArt("fidelity_ledger", "fidelity_ledger.json", ledgerJson);

        // Phase 5 reports
        const std::string semJson = intelligence::formatSemanticAnalysisJson(sem);
        const std::string semMd   = intelligence::formatSemanticAnalysisMd(sem);
        const std::string csmJson = intelligence::formatContextSoundMatchJson(csm);
        const std::string csmMd   = intelligence::formatContextSoundMatchMd(csm);
        const std::string roJson  = intelligence::formatReorchestrationAuditJson(reorch);
        const std::string qiJson  = intelligence::formatQualityIntelligenceJson(qiReport);
        const std::string qiMd    = intelligence::formatQualityIntelligenceMd(qiReport);
        dtext(p5Dir / "semantic_analysis.json", semJson);
        dtext(p5Dir / "semantic_analysis.md", semMd);
        dtext(p5Dir / "context_sound_match.json", csmJson);
        dtext(p5Dir / "context_sound_match.md", csmMd);
        dtext(p5Dir / "reorchestration_audit.json", roJson);
        dtext(p5Dir / "quality_intelligence.json", qiJson);
        dtext(p5Dir / "quality_intelligence.md", qiMd);
        addTextArt("p5_semantic_json", "p5_intelligence/semantic_analysis.json", semJson);
        addTextArt("p5_semantic_md", "p5_intelligence/semantic_analysis.md", semMd);
        addTextArt("p5_context_sound_json", "p5_intelligence/context_sound_match.json", csmJson);
        addTextArt("p5_context_sound_md", "p5_intelligence/context_sound_match.md", csmMd);
        addTextArt("p5_reorchestration_json", "p5_intelligence/reorchestration_audit.json", roJson);
        addTextArt("p5_quality_intelligence_json", "p5_intelligence/quality_intelligence.json", qiJson);
        addTextArt("p5_quality_intelligence_md", "p5_intelligence/quality_intelligence.md", qiMd);

        std::ostringstream gateMd;
        gateMd << "# Mode A vs. Selected Candidate & AI-Rejection Gate\n\n";
        gateMd << "- **Status Banner:** `L2 OFFLINE PASS — Hardware Validation HOLD / NOT_TESTED`\n";
        gateMd << "- **Native .STY/.KST Export:** `HOLD (Gate 4 / NATIVE_SOUND_WRITE_HOLD)`\n";
        gateMd << "- **Requested Mode:** " << conversionModeUiLabel(req.mode) << " (`"
               << intelligence::arrangementModeName(req.mode) << "`)\n";
        gateMd << "- **Effective Output Mode:** `" << effModeStr << "` (`" << gateStr << "`)\n";
        gateMd << "- **Target Platform:** " << targetPlatformUiLabel(req.target) << "\n";
        if (!targetNotice.empty()) {
            gateMd << "- **Target Export Notice:** " << targetNotice << "\n";
        }
        gateMd << "- **Layer 1 Technical Integrity:** "
               << (qiReport.layer1_technical.passed ? "PASS (0 hard violations)" : "FAIL") << "\n";
        gateMd << "- **Layer 2 Musical Integrity (Offline Diagnostic):** "
               << conv_detail::fmtUnsigned2(qiReport.layer2_musical.decompressed_musical_score) << " / 100\n";
        gateMd << "- **Layer 3 Target Suitability (Offline Estimate):** "
               << conv_detail::fmtUnsigned2(qiReport.layer3_target.score_0_100) << " / 100\n";
        gateMd << "- **Layer 4 Human / Hardware Verification:** `NOT_TESTED` (`hardwareVerified: false`)\n";
        if (gateDec.has_value()) {
            gateMd << "- **Mode A Baseline Offline Composite:** "
                   << conv_detail::fmtUnsigned2(gateDec->baseline_report.offline_composite) << "\n";
            gateMd << "- **Candidate Offline Composite:** "
                   << conv_detail::fmtUnsigned2(gateDec->candidate_report.offline_composite) << "\n";
            gateMd << "- **Layer 2 Delta:** `" << conv_detail::fmtSigned2(gateDec->musical_delta)
                   << "` | **Layer 3 Delta:** `" << conv_detail::fmtSigned2(gateDec->target_delta)
                   << "` | **Identity Preservation:** `"
                   << conv_detail::fmtUnsigned2(gateDec->identity_preservation_score) << "%`\n";
            if (!gateDec->rejection_reasons.empty()) {
                gateMd << "\n### Rejection / Fallback Explanation (Kept Mode A Faithful)\n";
                for (const auto& rr : gateDec->rejection_reasons) {
                    gateMd << "- " << rr << "\n";
                }
            }
            if (!reorch.plan_actions.empty()) {
                gateMd << "\n### Re-Orchestration Actions (" << reorch.plan_actions.size() << ")\n";
                for (const auto& a : reorch.plan_actions) {
                    gateMd << "- `[" << a.section_marker << "] " << a.action_id << "`: "
                           << a.description << " (" << a.before_metric << " -> " << a.after_metric << ")\n";
                }
            }
        }
        const std::string gateText = gateMd.str();
        dtext(p5Dir / "candidate_gate_summary.md", gateText);
        addTextArt("p5_candidate_gate_md", "p5_intelligence/candidate_gate_summary.md", gateText);

        out.manifest = buildConversionManifest(
            baseName, inputSize, inputSha, optRecord, mapped.report, *styleToWrite,
            parsed.warnings, parsed.xg_sysex.malformed_count, artifacts);
        out.manifest.accepted_mode = effTok;
        out.manifest.uasf_scope = "parsed-source-ir (mode-independent; converted.mid is the accepted style)";
        out.manifest.p5_enabled = true;
        out.manifest.p5_requested_mode = intelligence::arrangementModeName(req.mode);
        out.manifest.p5_effective_mode = effModeStr;
        out.manifest.p5_target_platform = targetProf.key;
        out.manifest.p5_target_export_notice = targetNotice;
        out.manifest.p5_gate_decision = gateStr;
        for (uint8_t ch : req.locked_channels) {
            const char* tk = soundMapKey(ch);
            out.manifest.p5_locked_tracks.push_back(tk ? std::string(tk) : ("ch" + std::to_string(ch)));
        }
        if (!targetNotice.empty()) {
            out.manifest.output_format = "TARGET_CAPABILITY_PLAN_ONLY — PA5X_SMF0_FORMAT_EXPORTED";
        }
        dtext(diagDir / "manifest.json", formatConversionManifestJson(out.manifest));
        {   // authoritative KSV-020 on the exact sidecar text (in memory; identical to what a diagnostic bundle writes)
            const std::string parity = exporters::korg::quality::validateWrittenSidecars(
                written.bytes, editSheetFinal, formatConversionManifestJson(out.manifest));
            if (!parity.empty()) {
                out.ok = false;
                out.status = ExportStatus::Rejected;
                out.error = parity;
                out.manifest.ok = false;
                out.manifest.error = parity;
                out.diagnostic_ok = diagErr.empty();
                out.diagnostic_error = diagErr;
                return out;
            }
        }
        out.diagnostic_ok = diagErr.empty();
        out.diagnostic_error = diagErr;
        if (diag && diagErr.empty() && status != ExportStatus::Rejected &&
            !conv_detail::writeBytesFile(diagDir / "converted.mid", written.bytes)) {
            out.diagnostic_ok = false;
            out.diagnostic_error = "Failed to write diagnostic file: converted.mid";
        }

        // Build clean UI inspection views
        // Build clean UI inspection views
        out.effective_mode_label = effModeStr;
        out.gate_decision_label = gateStr;
        out.mode_comp_text = gateText + "\n" + qiMd;
        out.track_text = semMd + "\n---\n\n" + unresMd + "\n---\n\n" + csmMd;
        out.edit_sheet_text = editSheetFinal;
        out.summary_text = gateText + "\n---\n\n" + reportMd;
        if (status == ExportStatus::Rejected) {
            out.ok = false;
            out.manifest.ok = false;
            out.manifest.error = out.error;
            return out;
        }
        // Standard Export: the ONE user-facing file, staged beside the destination and atomically published.
        std::filesystem::create_directories(destDir, ec);
        out.mid_path = conv_detail::deriveOutputMidPath(inputPath, destDir);
        std::string pubErr;
        if (ec || conv_detail::samePath(out.mid_path, inputPath) ||
            !conv_detail::publishFileAtomic(out.mid_path, written.bytes, req.allow_overwrite, pubErr)) {
            out.ok = false;
            out.status = ExportStatus::Rejected;
            out.error = ec ? "Cannot create output directory: " + ec.message()
                           : (pubErr.empty() ? "Refused: output file would overwrite the source file." : pubErr);
            out.mid_path.clear();
            out.manifest.ok = false;
            out.manifest.error = out.error;
            return out;
        }
        out.ok = true;
        return out;
    }

    void runWorker(const StyleConvertRequest& req, const ProgressCallback& cb) {
        using namespace exporters::korg;
        const auto& targetProf = intelligence::targetCapabilityProfile(req.target);
        const std::string targetNotice = nonPa5xExportNotice(req.target);

        if (!req.batch_mode) {
            const auto res = executeOne(req.source_path, req.output_dir, req.diagnostic_dir, req, true, cb);
            {
                std::lock_guard<std::mutex> lk(mu_);
                snap_.running = false;
                snap_.finished = true;
                snap_.cancelled = res.cancelled;
                snap_.ok = res.ok && (!req.diagnostic_export || res.diagnostic_ok);
                snap_.current_index = 1u;
                snap_.total_files = 1u;
                snap_.progress_0_1 = res.ok ? 1.0 : snap_.progress_0_1;
                snap_.stage_text = res.cancelled ? "Cancelled" : (res.ok ? "Complete (L2 OFFLINE PASS)" : "Failed");
                snap_.current_file = req.source_path.filename().string();
                snap_.error = !res.error.empty() ? res.error : (res.ok ? res.diagnostic_error : std::string{});
                snap_.effective_mode_label = res.effective_mode_label;
                snap_.gate_decision_label = res.gate_decision_label;
                snap_.summary_report_text = res.ok ? res.summary_text : ("Conversion failed: " + res.error + "\n");
                snap_.track_inspection_text = res.track_text;
                snap_.mode_comparison_text = res.mode_comp_text;
                snap_.style_edit_sheet_text = res.edit_sheet_text;
                snap_.output_mid_path = res.mid_path;
                snap_.status = res.cancelled ? ExportStatus::None
                                             : (res.ok ? res.status : ExportStatus::Rejected);
                snap_.warnings = res.warnings;
                snap_.diagnostic_requested = req.diagnostic_export;
                snap_.diagnostic_ok = req.diagnostic_export && res.diagnostic_ok;
                snap_.diagnostic_error = res.diagnostic_error;
                snap_.diagnostic_dir = req.diagnostic_export ? req.diagnostic_dir : std::filesystem::path{};
                if (res.ok && req.diagnostic_export && !res.diagnostic_ok)
                    snap_.stage_text = "Complete — " + std::string(exportStatusLabel(snap_.status)) +
                                       " (diagnostic bundle FAILED: " + res.diagnostic_error + ")";
                else if (res.ok)
                    snap_.stage_text = std::string("Complete — ") + exportStatusLabel(snap_.status);
            }
            running_.store(false, std::memory_order_release);
            notifyUpdate(cb);
            return;
        }

        // ── Safe Offline Batch Folder Mode ──
        std::error_code ec;
        std::vector<std::pair<std::string, std::filesystem::path>> discovered;
        std::vector<BatchUnsupportedFile> unsupported;
        auto scanEntry = [&](const std::filesystem::directory_entry& de) {
            std::error_code eec;
            if (de.is_symlink(eec) || !de.is_regular_file(eec)) return;
            const auto rel = std::filesystem::relative(de.path(), req.source_path, eec);
            if (eec) return;
            if (conv_detail::isYamahaStyleExt(de.path())) {
                discovered.emplace_back(rel.generic_string(), de.path());
            } else {
                const std::string fn = de.path().filename().string();
                if (!fn.empty() && fn[0] != '.') {
                    unsupported.push_back({
                        rel.generic_string(),
                        conv_detail::toLowerAscii(de.path().extension().string()),
                        "Unsupported file format (expected Yamaha .sty/.prs/.sst/.bcs/.pcs/.fps)"
                    });
                }
            }
        };
        if (req.flat_batch) {
            for (const auto& de : std::filesystem::directory_iterator(req.source_path, ec)) scanEntry(de);
        } else {
            for (const auto& de : std::filesystem::recursive_directory_iterator(
                     req.source_path, std::filesystem::directory_options::skip_permission_denied, ec)) {
                scanEntry(de);
            }
        }
        std::sort(discovered.begin(), discovered.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        std::sort(unsupported.begin(), unsupported.end(),
                  [](const auto& a, const auto& b) { return a.input_relative_path < b.input_relative_path; });

        if (discovered.empty()) {
            {
                std::lock_guard<std::mutex> lk(mu_);
                snap_.running = false;
                snap_.finished = true;
                snap_.ok = false;
                snap_.stage_text = "No style files found";
                snap_.error = "No Yamaha style files (.sty/.prs/.sst/.bcs/.pcs/.fps) found in " + req.source_path.string();
                snap_.batch_skipped_unsupported = static_cast<uint32_t>(unsupported.size());
                snap_.summary_report_text = snap_.error + "\n";
            }
            running_.store(false, std::memory_order_release);
            notifyUpdate(cb);
            return;
        }

        std::filesystem::create_directories(req.output_dir, ec);
        if (ec) {
            {
                std::lock_guard<std::mutex> lk(mu_);
                snap_.running = false;
                snap_.finished = true;
                snap_.ok = false;
                snap_.stage_text = "Failed";
                snap_.error = "Cannot create output directory: " + ec.message();
                snap_.summary_report_text = snap_.error + "\n";
            }
            running_.store(false, std::memory_order_release);
            notifyUpdate(cb);
            return;
        }

        ConversionOptionsRecord optRec{};
        optRec.mode = "quality";
        optRec.ppqn = req.ppqn;
        optRec.break_policy = (req.break_policy == BreakPolicy::Yamaha1BarCap) ? "cap" : "withhold";
        optRec.auto_sound_map = true;

        // Standard Export: every source maps to `<stem>.mid` in ONE flat folder, so two sources with the same
        // output stem cannot both be published. Fail closed before converting anything.
        {
            std::map<std::string, std::string> seen;
            for (const auto& [relStr, fullPath] : discovered) {
                std::string key = conv_detail::deriveOutputMidPath(fullPath, {}).string();
                // Case-folded (ASCII): APFS/exFAT are case-insensitive, so "A.mid" and "a.mid" are one file there.
                for (auto& c : key) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                auto ins = seen.emplace(key, relStr);
                if (!ins.second) {
                    {
                        std::lock_guard<std::mutex> lk(mu_);
                        snap_.running = false;
                        snap_.finished = true;
                        snap_.ok = false;
                        snap_.status = ExportStatus::Rejected;
                        snap_.stage_text = "Refused: duplicate output names";
                        snap_.error = "Refused: '" + ins.first->second + "' and '" + relStr + "' would both export as " + key;
                        snap_.summary_report_text = snap_.error + "\n";
                    }
                    running_.store(false, std::memory_order_release);
                    notifyUpdate(cb);
                    return;
                }
            }
        }

        BatchManifest batch{};
        std::string batchItemDiagErr;
        batch.options = optRec;
        batch.total_files = static_cast<uint32_t>(discovered.size());
        batch.skipped_unsupported_count = static_cast<uint32_t>(unsupported.size());
        batch.unsupported_files = unsupported;
        batch.p5_enabled = true;
        batch.p5_requested_mode = intelligence::arrangementModeName(req.mode);
        batch.p5_target_platform = targetProf.key;
        batch.p5_target_export_notice = targetNotice;
        if (!targetNotice.empty()) {
            batch.output_format = "TARGET_CAPABILITY_PLAN_ONLY — PA5X_SMF0_FORMAT_EXPORTED";
        }

        std::set<std::string> usedStems;
        uint32_t cancelledRemaining = 0;
        std::string lastTrackText, lastModeText, lastEditSheet;
        ExportStatus worstItem = ExportStatus::Success;   // REJECTED > REVIEW_REQUIRED > SUCCESS
        std::vector<std::string> batchWarnings;

        for (size_t i = 0; i < discovered.size(); ++i) {
            if (cancelled()) {
                cancelledRemaining = static_cast<uint32_t>(discovered.size() - i);
                break;
            }
            const auto& [relStr, fullPath] = discovered[i];
            {
                std::lock_guard<std::mutex> lk(mu_);
                snap_.current_index = static_cast<uint32_t>(i + 1u);
                snap_.total_files = static_cast<uint32_t>(discovered.size());
                snap_.progress_0_1 = static_cast<double>(i) / static_cast<double>(discovered.size());
                snap_.current_file = relStr;
                snap_.stage_text = "Converting [" + std::to_string(i + 1u) + "/" +
                                   std::to_string(discovered.size()) + "]: " + relStr;
            }
            notifyUpdate(cb);

            std::string stem;
            if (!conv_detail::sanitizeStem(std::filesystem::path(relStr), stem)) {
                BatchItemSummary item{};
                item.input_relative_path = relStr;
                item.ok = false;
                item.error = "Rejected unsafe relative path stem";
                ++batch.failed;
                batch.items.push_back(std::move(item));
                continue;
            }
            std::string uniqueStem = stem;
            for (int suf = 2; !usedStems.insert(uniqueStem).second; ++suf) {
                uniqueStem = stem + "_" + std::to_string(suf);
            }
            const std::filesystem::path itemDiagDir = req.diagnostic_dir / uniqueStem;
            const auto itemMid = conv_detail::deriveOutputMidPath(fullPath, req.output_dir);
            if (!req.allow_overwrite && std::filesystem::exists(itemMid, ec)) {
                BatchItemSummary item{};
                item.input_relative_path = relStr;
                item.output_subdir = itemMid.filename().string();
                item.ok = false;
                item.error = "Refused to overwrite existing " + itemMid.filename().string();
                ++batch.failed;
                batch.items.push_back(std::move(item));
                continue;
            }

            const auto res = executeOne(fullPath, req.output_dir, itemDiagDir, req, false, cb);
            if (res.cancelled) {
                cancelledRemaining = static_cast<uint32_t>(discovered.size() - i);
                break;
            }

            if (res.status == ExportStatus::Rejected) worstItem = ExportStatus::Rejected;
            else if (res.status == ExportStatus::ReviewRequired && worstItem == ExportStatus::Success)
                worstItem = ExportStatus::ReviewRequired;
            for (const auto& w : res.warnings) batchWarnings.push_back(relStr + ": " + w);

            BatchItemSummary item{};
            item.input_relative_path = relStr;
            item.output_subdir = itemMid.filename().string();
            item.input_size_bytes = res.manifest.input_size_bytes;
            item.input_sha256 = res.manifest.input_sha256;
            item.ok = res.ok;
            item.error = res.error;
            if (req.diagnostic_export && !res.diagnostic_ok && batchItemDiagErr.empty())
                batchItemDiagErr = "Diagnostic files for " + relStr + " could not be written: " + res.diagnostic_error;
            item.elements_exported = res.manifest.elements_exported;
            item.warning_count = static_cast<uint32_t>(
                res.manifest.warnings.size() + res.manifest.reader_warnings.size());
            item.p5_requested_mode = intelligence::arrangementModeName(req.mode);
            item.p5_effective_mode = res.effective_mode_label;
            item.p5_gate_decision = res.gate_decision_label;

            for (const auto& tr : res.manifest.track_resolutions) {
                if (tr.status == "USER_OVERRIDE" || tr.status == "EXACT" || tr.status == "APPROX") {
                    ++item.resolved_tracks;
                } else if (tr.status == "UNSUPPORTED") {
                    ++item.unsupported_tracks;
                } else {
                    ++item.unresolved_tracks;
                }
            }
            batch.total_unresolved_tracks += item.unresolved_tracks + item.unsupported_tracks;

            if (item.ok) {
                ++batch.succeeded;
                if (req.diagnostic_export) item.manifest_relative_path = uniqueStem + "/manifest.json";
                lastTrackText = res.track_text;
                lastModeText = res.mode_comp_text;
                lastEditSheet = res.edit_sheet_text;
            } else {
                ++batch.failed;
                if (req.diagnostic_export) {
                    std::error_code dec;
                    std::filesystem::create_directories(itemDiagDir, dec);
                    if (!dec && conv_detail::writeTextFile(itemDiagDir / "manifest.json", formatConversionManifestJson(res.manifest)))
                        item.manifest_relative_path = uniqueStem + "/manifest.json";
                }
            }
            batch.items.push_back(std::move(item));
        }

        const std::string batchJson = formatBatchManifestJson(batch);
        const std::string batchMd   = formatBatchSummaryMd(batch);
        // Batch summaries are diagnostics: they exist on disk only in the isolated diagnostic folder.
        std::filesystem::path sumJsonPath, manJsonPath, sumMdPath;
        std::string batchWriteErr;
        if (req.diagnostic_export) {
            std::error_code dec;
            std::filesystem::create_directories(req.diagnostic_dir, dec);
            sumJsonPath = req.diagnostic_dir / "batch_summary.json";
            manJsonPath = req.diagnostic_dir / "batch_manifest.json";
            sumMdPath   = req.diagnostic_dir / "BATCH_SUMMARY.md";
            if (dec || !conv_detail::writeTextFile(manJsonPath, batchJson) ||
                !conv_detail::writeTextFile(sumJsonPath, batchJson) ||
                !conv_detail::writeTextFile(sumMdPath, batchMd))
                batchWriteErr = "Diagnostic batch summary could not be written";
        }

        const bool wasCancelled = (cancelledRemaining > 0u) || cancelled();
        {
            std::lock_guard<std::mutex> lk(mu_);
            snap_.running = false;
            snap_.finished = true;
            snap_.cancelled = wasCancelled;
            snap_.ok = (!wasCancelled && batchWriteErr.empty() && batchItemDiagErr.empty() && batch.failed == 0u && batch.succeeded > 0u);
            snap_.error = batchWriteErr.empty() ? batchItemDiagErr : batchWriteErr;
            snap_.progress_0_1 = (wasCancelled || !batchWriteErr.empty()) ? snap_.progress_0_1 : 1.0;
            snap_.stage_text = !batchWriteErr.empty()
                                   ? "Failed (batch summary write error)"
                                   : wasCancelled
                                   ? ("Cancelled (" + std::to_string(batch.succeeded) + " done, " +
                                      std::to_string(cancelledRemaining) + " remaining)")
                                   : ("Batch complete: " + std::to_string(batch.succeeded) + "/" +
                                      std::to_string(batch.total_files) + " succeeded, " +
                                      std::to_string(batch.failed) + " failed");
            snap_.batch_succeeded = batch.succeeded;
            snap_.batch_failed = batch.failed;
            snap_.batch_skipped_unsupported = batch.skipped_unsupported_count;
            snap_.batch_cancelled_remaining = cancelledRemaining;
            snap_.warnings = batchWarnings;
            snap_.status = batch.succeeded == 0u && !wasCancelled ? ExportStatus::Rejected
                           : (batch.failed > 0u || wasCancelled || worstItem != ExportStatus::Success)
                               ? (worstItem == ExportStatus::Rejected ? ExportStatus::Rejected : ExportStatus::ReviewRequired)
                               : ExportStatus::Success;
            snap_.diagnostic_requested = req.diagnostic_export;
            snap_.diagnostic_ok = req.diagnostic_export && batchWriteErr.empty() && batchItemDiagErr.empty();
            snap_.diagnostic_error = batchWriteErr.empty() ? batchItemDiagErr : batchWriteErr;
            snap_.batch_summary_json_path = sumJsonPath;
            snap_.batch_summary_md_path = sumMdPath;
            snap_.batch_summary_text = batchMd;
            snap_.summary_report_text = batchMd;
            snap_.track_inspection_text = lastTrackText;
            snap_.mode_comparison_text = lastModeText;
            snap_.style_edit_sheet_text = lastEditSheet;
        }
        running_.store(false, std::memory_order_release);
        notifyUpdate(cb);
    }

    mutable std::mutex mu_;
    StyleConvertSnapshot snap_;
    std::atomic<bool> running_{false};
    std::atomic<bool> cancel_requested_{false};
    std::thread worker_;
};

} // namespace ai_arranger::ui::studio

#endif // AI_ARRANGER_UI_STUDIO_STYLE_CONVERTER_CONTROLLER_H
