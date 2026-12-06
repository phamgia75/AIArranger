// Mission NF-12A Stream 2: Controlled Pa5X .stg Differential Reference Analyzer CLI.
//
// Strictly read-only on input .stg files, zero hardware communication, NATIVE_SOUND_WRITE_HOLD=ACTIVE,
// honest epistemic separation (CONFIRMED_OBSERVATION vs ENGINEERING_HYPOTHESIS), zero local path leaks
// in saved reports, and exclusive symlink-safe transactional atomic output publication.

#include "media/panative/root_tree.h"
#include "media/panative/stg_differential_analyzer.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <sys/stat.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#ifdef __APPLE__
#include <stdio.h> // renamex_np, RENAME_EXCL
#endif

namespace fs = std::filesystem;
using namespace ai_arranger::media::panative;

namespace {

std::atomic<uint64_t>& stagingCounter() noexcept {
    static std::atomic<uint64_t> c{0};
    return c;
}

long currentPid() noexcept {
#ifdef _WIN32
    return static_cast<long>(::_getpid());
#else
    return static_cast<long>(::getpid());
#endif
}

bool samePath(const fs::path& a, const fs::path& b) {
    std::error_code ec;
    if (fs::exists(a, ec) && fs::exists(b, ec)) {
        std::error_code eq;
        if (fs::equivalent(a, b, eq) && !eq) {
            return true;
        }
    }
    std::error_code e1, e2;
    const auto ca = fs::weakly_canonical(a, e1);
    const auto cb = fs::weakly_canonical(b, e2);
    return !e1 && !e2 && ca.lexically_normal() == cb.lexically_normal();
}

fs::path makeUniqueSiblingPath(const fs::path& dest, std::string_view tag) {
    const uint64_t seq = stagingCounter().fetch_add(1u, std::memory_order_relaxed);
    const auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
    const long pid = currentPid();
    const std::string name = "." + dest.filename().string() + "." + std::string(tag) + "." +
                             std::to_string(pid) + "." + std::to_string(seq) + "." + std::to_string(ts);
    const auto parent = dest.parent_path();
    return parent.empty() ? fs::path(name) : (parent / name);
}

bool writeExclusiveStagingFile(
    const fs::path& dest,
    const std::string& content,
    fs::path& outStagePath,
    std::string& err) {
    outStagePath.clear();
    if (dest.filename().empty()) {
        err = "Invalid empty destination filename";
        return false;
    }

    constexpr int kMaxAttempts = 64;
    int fd = -1;
    fs::path candidate;
    int lastErrno = 0;

    for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
        candidate = makeUniqueSiblingPath(dest, "tmp");
#ifdef _WIN32
        fd = ::_open(candidate.string().c_str(),
                     _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY,
                     _S_IREAD | _S_IWRITE);
#else
        fd = ::open(candidate.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, static_cast<mode_t>(0600));
#endif
        if (fd >= 0) {
            break;
        }
        lastErrno = errno;
        if (lastErrno == EEXIST
#ifndef _WIN32
            || lastErrno == ELOOP
#endif
        ) {
            continue;
        }
        err = "Cannot create exclusive staging file next to " + dest.filename().string() + ": " +
              std::string(std::strerror(lastErrno));
        return false;
    }

    if (fd < 0) {
        err = "Exhausted unique staging file attempts next to " + dest.filename().string() + ": " +
              std::string(std::strerror(lastErrno));
        return false;
    }

    outStagePath = candidate;

    auto failAfterCreate = [&](std::string baseErr) -> bool {
        err = std::move(baseErr);
        std::error_code rmEc;
        fs::remove(candidate, rmEc);
        std::error_code exEc;
        const auto st = fs::symlink_status(candidate, exEc);
        const bool stillExists = (!exEc && st.type() != fs::file_type::not_found);
        if (rmEc || stillExists) {
            err += " [ROLLBACK_INCOMPLETE: temporary staging file could not be removed]";
        } else {
            outStagePath.clear();
        }
        return false;
    };

    const auto* data = reinterpret_cast<const uint8_t*>(content.data());
    const size_t size = content.size();
    size_t written = 0;
    while (written < size) {
#ifdef _WIN32
        const unsigned int chunk = static_cast<unsigned int>(std::min<size_t>(size - written, 0x40000000u));
        const int n = ::_write(fd, data + written, chunk);
#else
        const ssize_t n = ::write(fd, data + written, size - written);
#endif
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            const int werr = errno;
#ifdef _WIN32
            (void)::_close(fd);
#else
            (void)::close(fd);
#endif
            return failAfterCreate("Failed writing staging file: " + std::string(std::strerror(werr)));
        }
        if (n == 0) {
#ifdef _WIN32
            (void)::_close(fd);
#else
            (void)::close(fd);
#endif
            return failAfterCreate("Unexpected zero-byte write while staging output");
        }
        written += static_cast<size_t>(n);
    }

#ifdef _WIN32
    const int closeRc = ::_close(fd);
#else
    const int closeRc = ::close(fd);
#endif
    if (closeRc != 0) {
        const int cerr = errno;
        return failAfterCreate("Failed closing staging file: " + std::string(std::strerror(cerr)));
    }
    return true;
}

bool replaceFileAtomic(const fs::path& src, const fs::path& dst, std::string& err) {
#ifdef _WIN32
    if (::MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING) != 0) {
        return true;
    }
    err = "MoveFileExW failed for " + dst.filename().string();
    return false;
#else
    std::error_code ec;
    fs::rename(src, dst, ec);
    if (ec) {
        err = "rename failed for " + dst.filename().string() + ": " + ec.message();
        return false;
    }
    return true;
#endif
}

bool moveExistingToExclusiveBackup(const fs::path& dest, fs::path& outBackupPath, std::string& err) {
    outBackupPath.clear();
    constexpr int kMaxAttempts = 64;
    for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
        const fs::path bak = makeUniqueSiblingPath(dest, "bak");
#ifdef __APPLE__
        if (::renamex_np(dest.c_str(), bak.c_str(), RENAME_EXCL) == 0) {
            outBackupPath = bak;
            return true;
        }
        if (errno == EEXIST) {
            continue;
        }
        err = "Cannot create rollback backup for " + dest.filename().string() + ": " +
              std::string(std::strerror(errno));
        return false;
#else
        std::error_code ec;
        fs::create_hard_link(dest, bak, ec);
        if (!ec) {
            std::error_code rmEc;
            fs::remove(dest, rmEc);
            if (rmEc) {
                err = "Cannot detach original file for rollback backup: " + rmEc.message();
                std::error_code clEc;
                fs::remove(bak, clEc);
                return false;
            }
            outBackupPath = bak;
            return true;
        }
        if (ec == std::errc::file_exists) {
            continue;
        }
        std::error_code stEc;
        const auto st = fs::symlink_status(bak, stEc);
        if (!stEc && fs::exists(st)) {
            continue;
        }
        fs::rename(dest, bak, ec);
        if (!ec) {
            outBackupPath = bak;
            return true;
        }
        err = "Cannot move existing " + dest.filename().string() + " to backup: " + ec.message();
        return false;
#endif
    }
    err = "Exhausted unique backup attempts for " + dest.filename().string();
    return false;
}

bool publishStagedFile(const fs::path& stagePath, const fs::path& dest, bool allowOverwrite, std::string& err) {
    if (allowOverwrite) {
        if (!replaceFileAtomic(stagePath, dest, err)) {
            err = "Cannot publish output file " + dest.filename().string() + ": " + err;
            return false;
        }
        return true;
    }
#ifdef __APPLE__
    if (::renamex_np(stagePath.c_str(), dest.c_str(), RENAME_EXCL) == 0) {
        return true;
    }
    if (errno == EEXIST) {
        err = "Refused to overwrite existing " + dest.filename().string() + " (pass --overwrite to replace)";
        return false;
    }
#endif
    std::error_code ec;
    fs::create_hard_link(stagePath, dest, ec);
    if (ec) {
        if (ec == std::errc::file_exists) {
            err = "Refused to overwrite existing " + dest.filename().string() + " (pass --overwrite to replace)";
        } else {
            err = "Cannot publish without overwriting " + dest.filename().string() + ": " + ec.message();
        }
        return false;
    }
    std::error_code rmEc;
    fs::remove(stagePath, rmEc);
    return true;
}

struct PendingOutput {
    fs::path dest;
    std::string content;
    fs::path stagePath;
    fs::path backupPath;
    bool published = false;
};

bool publishOutputsTransactional(
    std::vector<PendingOutput>& outputs,
    const std::vector<fs::path>& protectedPaths,
    bool allowOverwrite,
    std::string& err) {
    if (outputs.empty()) {
        return true;
    }

    // Phase 1: pre-validate every target and stage all outputs to exclusive same-directory temp files.
    for (size_t i = 0; i < outputs.size(); ++i) {
        const fs::path& dest = outputs[i].dest;
        if (dest.empty() || dest.filename().empty()) {
            err = "Invalid empty output path";
            return false;
        }
        for (const auto& prot : protectedPaths) {
            if (!prot.empty() && samePath(dest, prot)) {
                err = "Refused to overwrite protected input file: " + dest.filename().string();
                return false;
            }
        }
        for (size_t j = 0; j < i; ++j) {
            if (samePath(dest, outputs[j].dest)) {
                err = "Duplicate output target path: " + dest.filename().string();
                return false;
            }
        }
        std::error_code stEc;
        const auto st = fs::symlink_status(dest, stEc);
        const bool existsSym = (!stEc && st.type() != fs::file_type::not_found);
        if (existsSym && fs::is_directory(st)) {
            err = "Refused: output target is a directory: " + dest.filename().string();
            return false;
        }
        std::error_code tgtEc;
        const auto tgtSt = fs::status(dest, tgtEc);
        if (!tgtEc && fs::is_directory(tgtSt)) {
            err = "Refused: output target points to a directory: " + dest.filename().string();
            return false;
        }
        if (existsSym && !allowOverwrite) {
            err = "Refused to overwrite existing " + dest.filename().string() + " (pass --overwrite to replace)";
            return false;
        }
        const fs::path parent = dest.parent_path();
        if (!parent.empty()) {
            std::error_code pEc;
            if (!fs::exists(parent, pEc) || !fs::is_directory(parent, pEc)) {
                err = "Output parent directory does not exist for " + dest.filename().string();
                return false;
            }
        }
    }

    auto cleanupStaged = [&]() {
        for (auto& o : outputs) {
            if (!o.stagePath.empty()) {
                std::error_code rc;
                fs::remove(o.stagePath, rc);
                o.stagePath.clear();
            }
        }
    };

    for (auto& o : outputs) {
        if (!writeExclusiveStagingFile(o.dest, o.content, o.stagePath, err)) {
            cleanupStaged();
            return false;
        }
    }

    // Phase 2: commit all staged outputs with checked rollback on any error.
    auto rollback = [&](const std::string& cause) -> bool {
        std::string rbIssues;
        for (auto it = outputs.rbegin(); it != outputs.rend(); ++it) {
            if (!it->stagePath.empty()) {
                std::error_code rc;
                fs::remove(it->stagePath, rc);
                it->stagePath.clear();
            }
            if (!it->backupPath.empty()) {
                std::string restoreErr;
                if (!replaceFileAtomic(it->backupPath, it->dest, restoreErr)) {
                    if (!rbIssues.empty()) {
                        rbIssues += "; ";
                    }
                    rbIssues += "restore " + it->dest.filename().string() + " failed (" + restoreErr + ")";
                } else {
                    it->backupPath.clear();
                }
            } else if (it->published) {
                std::error_code rc;
                fs::remove(it->dest, rc);
                if (rc) {
                    if (!rbIssues.empty()) {
                        rbIssues += "; ";
                    }
                    rbIssues += "remove newly published " + it->dest.filename().string() + " failed (" + rc.message() + ")";
                }
            }
        }
        err = cause;
        if (!rbIssues.empty()) {
            err += " [ROLLBACK_INCOMPLETE: " + rbIssues + "]";
        }
        return false;
    };

    for (auto& o : outputs) {
        if (allowOverwrite) {
            std::error_code stEc;
            const auto st = fs::symlink_status(o.dest, stEc);
            if (!stEc && st.type() != fs::file_type::not_found) {
                std::string bakErr;
                if (!moveExistingToExclusiveBackup(o.dest, o.backupPath, bakErr)) {
                    return rollback(bakErr);
                }
            }
        }
        std::string pubErr;
        if (!publishStagedFile(o.stagePath, o.dest, allowOverwrite, pubErr)) {
            return rollback(pubErr);
        }
        o.stagePath.clear();
        o.published = true;
    }

    // All outputs published cleanly; remove rollback backups.
    for (auto& o : outputs) {
        if (!o.backupPath.empty()) {
            std::error_code rc;
            fs::remove(o.backupPath, rc);
            o.backupPath.clear();
        }
    }
    return true;
}

void printUsage(std::ostream& os) {
    os << "Usage: aiarranger-stg-diff --baseline <a.stg> --variant <b.stg> [options]\n"
       << "\n"
       << "Controlled Pa5X .stg differential analyzer (NF-12A Section 5, read-only).\n"
       << "Epistemic status: NF-12A DIFFERENTIAL EVIDENCE ONLY (hardwareVerified=false, l3Status=NOT_TESTED).\n"
       << "NATIVE_SOUND_WRITE_HOLD=ACTIVE (User-bank and forbidden sound/sample artifacts always fail closed).\n"
       << "\n"
       << "Options:\n"
       << "  --baseline <file.stg>      Baseline .stg file (required, read-only)\n"
       << "  --variant <file.stg>       Variant .stg file (required, read-only)\n"
       << "  --label <pair_id>          Pair identifier for the evidence report\n"
       << "  --property <name>          Single controlled property changed between baseline and variant\n"
       << "  --hypothesis <text>        Optional caller-supplied ENGINEERING_HYPOTHESIS (repeatable)\n"
       << "  --json-out <file.json>     Write deterministic JSON evidence report atomically\n"
       << "  --md-out <file.md>         Write concise Markdown evidence report atomically\n"
       << "  --overwrite                Allow atomic replacement of existing output files\n"
       << "  --allow-unvalidated        Allow inputs that fail strict validateStgBytes() structural checks\n"
       << "                             (RootTree parse errors and NATIVE_SOUND_WRITE_HOLD violations\n"
       << "                              STILL fail closed unconditionally)\n"
       << "  -h, --help                 Show this help message\n";
}

} // namespace

int main(int argc, char** argv) {
    fs::path baselinePath;
    fs::path variantPath;
    fs::path jsonOutPath;
    fs::path mdOutPath;
    StgDiffOptions opts;
    bool labelExplicit = false;
    bool overwrite = false;
    bool allowUnvalidated = false;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto needVal = [&](const char* flag, std::string& dst) -> bool {
            if (i + 1 >= argc) {
                std::cerr << "Error: missing argument for " << flag << "\n";
                return false;
            }
            dst = argv[++i];
            return true;
        };

        if (arg == "-h" || arg == "--help") {
            printUsage(std::cout);
            return 0;
        } else if (arg == "--baseline") {
            std::string v;
            if (!needVal("--baseline", v)) {
                return 2;
            }
            baselinePath = v;
        } else if (arg == "--variant") {
            std::string v;
            if (!needVal("--variant", v)) {
                return 2;
            }
            variantPath = v;
        } else if (arg == "--label") {
            if (!needVal("--label", opts.pairLabel)) {
                return 2;
            }
            labelExplicit = true;
        } else if (arg == "--property") {
            if (!needVal("--property", opts.changedProperty)) {
                return 2;
            }
        } else if (arg == "--hypothesis") {
            std::string h;
            if (!needVal("--hypothesis", h)) {
                return 2;
            }
            opts.engineeringHypotheses.push_back(std::move(h));
        } else if (arg == "--json-out") {
            std::string v;
            if (!needVal("--json-out", v)) {
                return 2;
            }
            jsonOutPath = v;
        } else if (arg == "--md-out") {
            std::string v;
            if (!needVal("--md-out", v)) {
                return 2;
            }
            mdOutPath = v;
        } else if (arg == "--overwrite") {
            overwrite = true;
        } else if (arg == "--allow-unvalidated") {
            allowUnvalidated = true;
        } else {
            std::cerr << "Error: unknown option: " << arg << "\n";
            printUsage(std::cerr);
            return 2;
        }
    }

    if (baselinePath.empty() || variantPath.empty()) {
        std::cerr << "Error: both --baseline and --variant are required.\n";
        printUsage(std::cerr);
        return 2;
    }

    std::string baselineBytes;
    std::string variantBytes;
    std::string readErr;
    if (!roottree::readBytes(baselinePath, baselineBytes, readErr)) {
        std::cerr << "Error: failed to read baseline (" << baselinePath.filename().string()
                  << "): " << readErr << "\n";
        return 1;
    }
    if (!roottree::readBytes(variantPath, variantBytes, readErr)) {
        std::cerr << "Error: failed to read variant (" << variantPath.filename().string()
                  << "): " << readErr << "\n";
        return 1;
    }

    // Sanitize labels to basenames so saved evidence reports NEVER leak local directory paths.
    opts.baselineLabel = sanitizeReportLabel(baselinePath.filename().string(), "baseline.stg");
    opts.variantLabel = sanitizeReportLabel(variantPath.filename().string(), "variant.stg");
    if (!labelExplicit) {
        opts.pairLabel = sanitizeReportLabel(
            baselinePath.stem().string() + "__vs__" + variantPath.stem().string(),
            "unnamed-pair");
    }

    const StgDiffReport report = diffStgBytes(baselineBytes, variantBytes, opts);

    // Unconditional fail-closed gate #1: both inputs MUST parse cleanly as RootTree.
    if (!report.validation.baseline.rootTreeParseOk || !report.validation.variant.rootTreeParseOk) {
        std::cerr << "Error (fail-closed): RootTree parse failed (zero output files written).\n";
        if (!report.validation.baseline.rootTreeParseOk) {
            std::cerr << "  baseline (" << report.baselineLabel << "): "
                      << report.validation.baseline.rootTreeParseError << "\n";
        }
        if (!report.validation.variant.rootTreeParseOk) {
            std::cerr << "  variant (" << report.variantLabel << "): "
                      << report.validation.variant.rootTreeParseError << "\n";
        }
        return 3;
    }

    // Unconditional fail-closed gate #2: NATIVE_SOUND_WRITE_HOLD fixture hygiene (NEVER bypassable).
    if (!report.hygiene.clean) {
        std::cerr << "Error (fail-closed): NATIVE_SOUND_WRITE_HOLD fixture hygiene violation detected ("
                  << report.hygiene.violations.size() << " finding(s); zero output files written).\n";
        for (const auto& v : report.hygiene.violations) {
            std::cerr << "  [" << v.side << "][" << v.category << "] " << v.path << ": " << v.detail << "\n";
        }
        return 4;
    }

    // Default fail-closed gate #3: independent validateStgBytes() + round-trip verification.
    const bool baselineValidated =
        report.validation.baseline.validateStgOk && report.validation.baseline.roundTripByteExact;
    const bool variantValidated =
        report.validation.variant.validateStgOk && report.validation.variant.roundTripByteExact;
    if (!allowUnvalidated && (!baselineValidated || !variantValidated)) {
        std::cerr << "Error (fail-closed): input validation failed (pass --allow-unvalidated only for "
                     "clean-hygiene experimental .stg inspection; zero output files written).\n";
        if (!baselineValidated) {
            std::cerr << "  baseline (" << report.baselineLabel << "): code="
                      << report.validation.baseline.validationCodeName
                      << " roundTrip=" << (report.validation.baseline.roundTripByteExact ? "EXACT" : "FAIL")
                      << " detail=" << report.validation.baseline.validationError << "\n";
        }
        if (!variantValidated) {
            std::cerr << "  variant (" << report.variantLabel << "): code="
                      << report.validation.variant.validationCodeName
                      << " roundTrip=" << (report.validation.variant.roundTripByteExact ? "EXACT" : "FAIL")
                      << " detail=" << report.validation.variant.validationError << "\n";
        }
        return 5;
    }

    if (allowUnvalidated && (!baselineValidated || !variantValidated)) {
        std::cerr << "Warning: proceeding under --allow-unvalidated (hygiene CLEAN, RootTree parse PASS, "
                     "validateStgBytes baseline=" << report.validation.baseline.validationCodeName
                  << " variant=" << report.validation.variant.validationCodeName << ").\n";
    }

    std::vector<PendingOutput> outputs;
    if (!jsonOutPath.empty()) {
        outputs.push_back({jsonOutPath, formatStgDiffJson(report), {}, {}, false});
    }
    if (!mdOutPath.empty()) {
        outputs.push_back({mdOutPath, formatStgDiffMarkdown(report), {}, {}, false});
    }

    if (outputs.empty()) {
        std::cout << formatStgDiffMarkdown(report);
        return 0;
    }

    std::string pubErr;
    if (!publishOutputsTransactional(outputs, {baselinePath, variantPath}, overwrite, pubErr)) {
        std::cerr << "Error: " << pubErr << "\n";
        return 6;
    }

    std::cout << "NF-12A differential report written (" << report.pairLabel
              << "): totalDiffCount=" << report.summary.totalDiffCount
              << ", hygiene=" << (report.hygiene.clean ? "CLEAN" : "VIOLATION")
              << ", hardwareVerified=false, l3Status=NOT_TESTED\n";
    return 0;
}
