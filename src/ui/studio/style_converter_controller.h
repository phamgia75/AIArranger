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
#include "media/panative/ccr_canonical_stg_bridge.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cerrno>
#include <cstring>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <sys/stat.h>
#else
#include <fcntl.h>
#include <stdlib.h>    // mkdtemp
#include <sys/stat.h>
#include <unistd.h>
#endif
#ifdef __APPLE__
#include <stdio.h>   // renamex_np, RENAME_EXCL
#endif
#include <cstdint>
#include <cstdio>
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

inline std::string replaceAllCopy(std::string s, std::string_view from, std::string_view to) {
    if (from.empty()) return s;
    for (size_t pos = s.find(from); pos != std::string::npos; pos = s.find(from, pos + to.size())) {
        s.replace(pos, from.size(), to);
    }
    return s;
}

// Path -> UTF-8 std::string. POSIX: identical to path::string(). Windows: never the narrow ANSI conversion, which
// throws std::system_error for names outside the active code page (e.g. 夜.stg on a CP1252 system).
inline std::string pathStr(const std::filesystem::path& p) {
#ifdef _WIN32
    const auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
#else
    return p.string();
#endif
}

inline std::string pathGenericStr(const std::filesystem::path& p) {
#ifdef _WIN32
    const auto u8 = p.generic_u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
#else
    return p.generic_string();
#endif
}

inline std::string toLowerAscii(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

inline bool isYamahaStyleExt(const std::filesystem::path& p) {
    const std::string ext = toLowerAscii(pathStr(p.extension()));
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

inline bool hasStgExtension(const std::filesystem::path& p) {
    return toLowerAscii(pathStr(p.extension())) == ".stg";
}

inline bool hasMidExtension(const std::filesystem::path& p) {
    const std::string ext = toLowerAscii(pathStr(p.extension()));
    return ext == ".mid" || ext == ".midi";
}

// NF-10 Native Pa5X .stg export: `<destDir>/<source filename minus ONLY its last extension>.stg`.
inline std::filesystem::path deriveOutputStgPath(const std::filesystem::path& source,
                                                 const std::filesystem::path& destDir) {
    std::filesystem::path name = source.filename().stem();
    name += ".stg";
    return destDir / name;
}

inline std::filesystem::path deriveOutputSidecarPath(const std::filesystem::path& source,
                                                     const std::filesystem::path& destDir,
                                                     std::string_view suffix) {
    std::filesystem::path name = source.filename().stem();
    name += std::string(suffix);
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

// P2: Exclusive, symlink-safe same-directory temp-file staging writer.
// Uses O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW (0600) with PID + atomic sequence + timestamp retries on EEXIST/ELOOP,
// full EINTR-safe short-write loop, checked close(), and automatic unlink on any error.
inline std::atomic<uint64_t>& stagingSequenceCounter() noexcept {
    static std::atomic<uint64_t> counter{0};
    return counter;
}

inline long currentProcessIdForStaging() noexcept {
#ifdef _WIN32
    return static_cast<long>(::_getpid());
#else
    return static_cast<long>(::getpid());
#endif
}

inline std::filesystem::path makeUniqueSiblingPath(const std::filesystem::path& dest,
                                                   std::string_view tag) {
    const uint64_t seq = stagingSequenceCounter().fetch_add(1u, std::memory_order_relaxed);
    const auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
    const long pid = currentProcessIdForStaging();
    const std::string name = "." + pathStr(dest.filename()) + "." + std::string(tag) + "." +
                             std::to_string(pid) + "." + std::to_string(seq) + "." + std::to_string(ts);
    const auto parent = dest.parent_path();
#ifdef _WIN32
    // path(std::string) would decode `name` with the ANSI code page; it is UTF-8 (pathStr), so decode it as UTF-8.
    const std::filesystem::path leaf(std::u8string(reinterpret_cast<const char8_t*>(name.data()), name.size()));
#else
    const std::filesystem::path leaf(name);
#endif
    return parent.empty() ? leaf : (parent / leaf);
}

inline bool writeExclusiveStagingFile(
    const std::filesystem::path& dest,
    const uint8_t* data,
    size_t size,
    std::filesystem::path& outStagePath,
    std::string& err,
    const std::function<std::string(const std::filesystem::path& stagedPath)>& injectWriteError = {}) {
    namespace fs = std::filesystem;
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
        fd = ::_wopen(candidate.c_str(), _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE);
#else
        fd = ::open(candidate.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, static_cast<mode_t>(0600));
#endif
        if (fd >= 0) break;
        lastErrno = errno;
        if (lastErrno == EEXIST
#ifndef _WIN32
            || lastErrno == ELOOP
#endif
        ) {
            continue;
        }
        err = "Cannot create exclusive staging file next to the destination: " + std::string(std::strerror(lastErrno));
        return false;
    }
    if (fd < 0) {
        err = "Exhausted unique staging file attempts next to the destination: " + std::string(std::strerror(lastErrno));
        return false;
    }

    // Immediately record the created staging path so callers and error handling never lose track of it.
    outStagePath = candidate;

    auto failAfterCreate = [&](std::string baseErr) -> bool {
        err = std::move(baseErr);
        std::error_code rmEc;
        fs::remove(candidate, rmEc);
        std::error_code exEc;
        const auto st = fs::symlink_status(candidate, exEc);
        const bool stillExists = (!exEc && st.type() != fs::file_type::not_found);
        if (rmEc || stillExists) {
            outStagePath = candidate;
            err += " [ROLLBACK_INCOMPLETE: partial or temporary files may remain; retained temp(s): " +
                   pathStr(candidate) + "; details: remove staged temp " + pathStr(candidate) +
                   " failed (" + (rmEc ? rmEc.message() : std::string("file still exists after remove")) + ")]";
        } else {
            outStagePath.clear();
        }
        return false;
    };

    if (injectWriteError) {
        const std::string injected = injectWriteError(candidate);
        if (!injected.empty()) {
#ifdef _WIN32
            (void)::_close(fd);
#else
            (void)::close(fd);
#endif
            return failAfterCreate(injected);
        }
    }

    size_t written = 0;
    while (written < size) {
#ifdef _WIN32
        const unsigned int chunk = static_cast<unsigned int>(std::min<size_t>(size - written, 0x40000000u));
        const int n = ::_write(fd, data + written, chunk);
#else
        const ssize_t n = ::write(fd, data + written, size - written);
#endif
        if (n < 0) {
            if (errno == EINTR) continue;
            const int werr = errno;
#ifdef _WIN32
            (void)::_close(fd);
#else
            (void)::close(fd);
#endif
            return failAfterCreate("Failed while writing staging file: " + std::string(std::strerror(werr)));
        }
        if (n == 0) {
#ifdef _WIN32
            (void)::_close(fd);
#else
            (void)::close(fd);
#endif
            return failAfterCreate("Unexpected zero-byte write while writing staging file");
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
        return failAfterCreate("Failed while closing staging file: " + std::string(std::strerror(cerr)));
    }

    return true;
}

// Atomically moves an existing regular file/symlink to a unique, non-clobbering same-directory backup path.
inline bool moveExistingToExclusiveBackup(const std::filesystem::path& dest,
                                          std::filesystem::path& outBackupPath,
                                          std::string& err) {
    namespace fs = std::filesystem;
    outBackupPath.clear();
    constexpr int kMaxAttempts = 64;
    for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
        const fs::path bak = makeUniqueSiblingPath(dest, "bak");
#ifdef __APPLE__
        if (::renamex_np(dest.c_str(), bak.c_str(), RENAME_EXCL) == 0) {
            outBackupPath = bak;
            return true;
        }
        if (errno == EEXIST) continue;
        err = "Cannot create rollback backup for " + pathStr(dest.filename()) + ": " + std::string(std::strerror(errno));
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
                std::error_code exEc;
                const auto exSt = fs::symlink_status(bak, exEc);
                const bool bakStillExists = (!exEc && exSt.type() != fs::file_type::not_found);
                if (clEc || bakStillExists) {
                    outBackupPath = bak;
                    err += " [ROLLBACK_INCOMPLETE: partial or temporary files may remain; retained backup(s): " +
                           pathStr(bak) + "; details: remove backup link failed (" +
                           (clEc ? clEc.message() : std::string("file still exists after remove")) + ")]";
                }
                return false;
            }
            outBackupPath = bak;
            return true;
        }
        if (ec == std::errc::file_exists) continue;
        // Fallback for filesystems without hard-link support (e.g. FAT/exFAT on non-Apple hosts).
        std::error_code stEc;
        const auto st = fs::symlink_status(bak, stEc);
        if (!stEc && fs::exists(st)) continue;
        fs::rename(dest, bak, ec);
        if (!ec) {
            outBackupPath = bak;
            return true;
        }
        err = "Cannot move existing " + pathStr(dest.filename()) + " to backup: " + ec.message();
        return false;
#endif
    }
    err = "Exhausted unique backup attempts for " + pathStr(dest.filename());
    return false;
}

// Platform-correct atomic file replacement (handles Windows overwrite semantics via MoveFileExW
// and POSIX atomic rename via std::filesystem::rename) for both commit and rollback restoration.
inline bool replaceFileAtomic(const std::filesystem::path& src,
                              const std::filesystem::path& dst,
                              std::string& err) {
#ifdef _WIN32
    if (::MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING) != 0) {
        return true;
    }
    const unsigned long code = static_cast<unsigned long>(::GetLastError());
    err = "MoveFileExW failed for " + pathStr(dst.filename()) + " (Win32 error " + std::to_string(code) + ")";
    return false;
#else
    std::error_code ec;
    std::filesystem::rename(src, dst, ec);
    if (ec) {
        err = "rename failed for " + pathStr(dst.filename()) + ": " + ec.message();
        return false;
    }
    return true;
#endif
}

// Publishes a pre-staged file to dest with atomic no-clobber (when !allowOverwrite) or atomic replace.
// Consumes stagePath on success (caller must remove stagePath only if this returns false and stagePath still exists).
inline bool publishStagedFile(const std::filesystem::path& stagePath,
                              const std::filesystem::path& dest,
                              bool allowOverwrite,
                              std::string& err) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (allowOverwrite) {
        if (!replaceFileAtomic(stagePath, dest, err)) {
            err = "Cannot publish output file " + pathStr(dest.filename()) + ": " + err;
            return false;
        }
        return true;
    }
    std::error_code rc;
#ifdef __APPLE__
    // Atomic no-replace rename (also on FAT/exFAT sticks that lack hard links). EEXIST: someone created dest first.
    if (::renamex_np(stagePath.c_str(), dest.c_str(), RENAME_EXCL) == 0) return true;
    if (errno == EEXIST) {
        err = "Refused to overwrite existing " + pathStr(dest.filename());
        return false;
    }
#endif
    fs::create_hard_link(stagePath, dest, ec);   // fails with EEXIST if dest exists: never clobbers
    if (ec && ec != std::errc::file_exists) {
        // No atomic no-replace primitive on this volume (e.g. FAT/exFAT): fail closed, never fall back to rename().
        err = "Cannot publish without overwriting: atomic no-replace is unavailable on this volume (" + ec.message() +
              "); choose another folder or confirm overwrite";
        return false;
    }
    if (ec) {
        err = "Refused to overwrite existing " + pathStr(dest.filename()) + " (" + ec.message() + ")";
        return false;
    }
    fs::remove(stagePath, rc);
    return true;
}

// Structured rollback evidence: callers never infer rollback status from error text.
struct PublishOutcome {
    bool rollbackIncomplete = false;                  // a failed publish left files behind (backup, temp or output)
    std::vector<std::string> retainedRecoveryPaths;   // exact paths left on disk for manual recovery
};

inline void markRollbackIncomplete(PublishOutcome* outcome, const std::vector<std::string>& paths) {
    if (outcome == nullptr) return;
    outcome->rollbackIncomplete = true;
    outcome->retainedRecoveryPaths.insert(outcome->retainedRecoveryPaths.end(), paths.begin(), paths.end());
}

// Same-directory exclusive staging + atomic publication. With allow_overwrite=false the final step is a no-clobber
// rename/hard-link, so a file created by someone else after our pre-check is never replaced.
inline bool publishFileAtomic(const std::filesystem::path& dest, const std::vector<uint8_t>& bytes,
                              bool allowOverwrite, std::string& err, PublishOutcome* outcome = nullptr) {
    namespace fs = std::filesystem;
    // Hard anti-disguise defense-in-depth: NEVER allow raw SMF/MIDI bytes to be published to any .stg path.
    if (hasStgExtension(dest) && bytes.size() >= 4u &&
        bytes[0] == 'M' && bytes[1] == 'T' && bytes[2] == 'h' && bytes[3] == 'd') {
        err = "Refused: anti-disguise guard forbids writing raw SMF/MIDI bytes to a .stg path";
        return false;
    }
    std::error_code stEc;
    const auto st = fs::symlink_status(dest, stEc);
    if (!stEc && fs::is_directory(st)) {
        err = "Refused: destination path is a directory: " + pathStr(dest);
        return false;
    }
    std::error_code tgtEc;
    const auto tgtSt = fs::status(dest, tgtEc);
    if (!tgtEc && fs::is_directory(tgtSt)) {
        err = "Refused: destination path points to a directory: " + pathStr(dest);
        return false;
    }
    fs::path tmp;
    if (!writeExclusiveStagingFile(dest, bytes.data(), bytes.size(), tmp, err)) {
        if (!tmp.empty()) markRollbackIncomplete(outcome, {pathStr(tmp)});   // staging temp survived its removal
        return false;
    }
    if (!publishStagedFile(tmp, dest, allowOverwrite, err)) {
        std::error_code rc;
        fs::remove(tmp, rc);
        std::error_code exEc;
        const auto exSt = fs::symlink_status(tmp, exEc);
        const bool stillExists = (!exEc && exSt.type() != fs::file_type::not_found);
        if (rc || stillExists) {
            markRollbackIncomplete(outcome, {pathStr(tmp)});
            err += " [ROLLBACK_INCOMPLETE: partial or temporary files may remain; retained temp(s): " +
                   pathStr(tmp) + "; details: remove staged temp failed (" +
                   (rc ? rc.message() : std::string("file still exists after remove")) + ")]";
        }
        return false;
    }
    return true;
}

// Hard anti-disguise publisher for SMF/MIDI output: unconditionally refuses any .stg path (case-insensitive).
inline bool publishSmfFileAtomic(const std::filesystem::path& dest, const std::vector<uint8_t>& bytes,
                                 bool allowOverwrite, std::string& err, PublishOutcome* outcome = nullptr) {
    if (hasStgExtension(dest)) {
        err = "Refused: anti-disguise guard forbids writing raw SMF/MIDI bytes to a .stg path; use Native Pa5X .stg export";
        return false;
    }
    return publishFileAtomic(dest, bytes, allowOverwrite, err, outcome);
}

// Fail-closed atomic publisher for validated Native Pa5X .stg output (NF-07 + HOLD validation mandatory).
inline bool publishNativeStgFileAtomic(const std::filesystem::path& dest, const std::string& stgBytes,
                                       bool allowOverwrite, std::string& err, PublishOutcome* outcome = nullptr) {
    if (!hasStgExtension(dest)) {
        err = "Refused: Native Pa5X .stg output path must end with .stg";
        return false;
    }
    if (stgBytes.empty()) {
        err = "Refused: empty native .stg payload";
        return false;
    }
    const auto val = media::panative::validateStgBytes(stgBytes);
    if (!val.ok()) {
        err = "Refused: native .stg validation failed (" + val.error + ")";
        return false;
    }
    const std::vector<uint8_t> raw(
        reinterpret_cast<const uint8_t*>(stgBytes.data()),
        reinterpret_cast<const uint8_t*>(stgBytes.data()) + stgBytes.size());
    return publishFileAtomic(dest, raw, allowOverwrite, err, outcome);
}

// P1: Strict two-phase transactional all-or-nothing multi-file publisher.
//   Phase 1: Validate every destination (anti-disguise, format, forbidden overwrite, directory collision,
//            duplicate destination, non-overwrite existence) and stage ALL files into exclusive same-directory
//            temp files BEFORE modifying any destination file. Any failure unlinks all staged files and leaves
//            every destination 100% untouched.
//   Phase 2: Back up any pre-existing target file (when allowOverwrite=true) to an exclusive same-directory
//            backup path, then publish each staged file atomically. If ANY step fails, immediately restore all
//            backed-up targets, delete any newly published targets, and unlink all remaining temp files.
//            Backups are removed ONLY after ALL requested outputs succeed.
enum class PublishFileKind : uint8_t {
    NativeStg = 0,
    SmfMidi = 1,
    Generic = 2
};

struct PublishFileSpec {
    std::filesystem::path dest;
    std::vector<uint8_t>  bytes;
    PublishFileKind       kind = PublishFileKind::Generic;
};

struct TransactionalPublishHooks {
    // Optional test hook: if set and returns non-empty error string, Phase-1 staging fails for `index`
    // before staging `dest` (exercising Phase-1 cleanup of earlier staged temp files 0..index-1).
    std::function<std::string(size_t index, const std::filesystem::path& dest)> injectStageError;
    // Optional test hook: if set and returns non-empty error string, writeExclusiveStagingFile fails right
    // after exclusive temp file creation for `index` (exercising cleanup/retention of the currently-written temp).
    std::function<std::string(size_t index, const std::filesystem::path& dest, const std::filesystem::path& stagedPath)> injectStageWriteError;
    // Optional test hook: if set and returns non-empty error string, Phase-2 commit fails for `index`
    // before publishing `dest` (exercising real post-publish rollback of earlier items 0..index-1).
    std::function<std::string(size_t index, const std::filesystem::path& dest)> injectCommitError;
    // Optional test hook: if set and returns non-empty error string, rollback restoration/removal of `dest`
    // fails cleanly without deleting `backup` (exercising incomplete-rollback reporting and backup retention).
    std::function<std::string(const std::filesystem::path& dest, const std::filesystem::path& backup)> injectRollbackError;
};

inline bool publishFilesTransactional(
    const std::vector<PublishFileSpec>& specs,
    bool allowOverwrite,
    std::string& err,
    const std::vector<std::filesystem::path>& forbiddenOverwritePaths = {},
    const TransactionalPublishHooks& hooks = {},
    std::vector<std::string>* postCommitWarnings = nullptr,
    PublishOutcome* outcome = nullptr) {
    namespace fs = std::filesystem;
    if (specs.empty()) {
        err = "Refused: empty transactional publish list";
        return false;
    }

    // ── Phase 1a: Validate ALL destinations and payloads before touching the filesystem ──
    for (size_t i = 0; i < specs.size(); ++i) {
        const auto& sp = specs[i];
        if (sp.dest.empty() || sp.dest.filename().empty()) {
            err = "Refused: empty destination path in transactional publish";
            return false;
        }
        // Check duplicate destination paths within this transaction.
        for (size_t j = 0; j < i; ++j) {
            if (samePath(sp.dest, specs[j].dest)) {
                err = "Refused: duplicate destination path in transactional publish: " + pathStr(sp.dest.filename());
                return false;
            }
        }
        // Protect source / template files from ever being overwritten.
        for (const auto& forbidden : forbiddenOverwritePaths) {
            if (!forbidden.empty() && samePath(sp.dest, forbidden)) {
                err = "Refused: output path would overwrite a protected input or already-published output: " +
                      pathStr(sp.dest.filename());
                return false;
            }
        }
        // Enforce format & anti-disguise invariants on every file.
        if (sp.kind == PublishFileKind::NativeStg) {
            if (!hasStgExtension(sp.dest)) {
                err = "Refused: Native Pa5X .stg output path must end with .stg";
                return false;
            }
            if (sp.bytes.empty()) {
                err = "Refused: empty native .stg payload";
                return false;
            }
            const std::string stgStr(reinterpret_cast<const char*>(sp.bytes.data()), sp.bytes.size());
            const auto val = media::panative::validateStgBytes(stgStr);
            if (!val.ok()) {
                err = "Refused: native .stg validation failed (" + val.error + ")";
                return false;
            }
        } else if (sp.kind == PublishFileKind::SmfMidi) {
            if (hasStgExtension(sp.dest)) {
                err = "Refused: anti-disguise guard forbids writing raw SMF/MIDI bytes to a .stg path; use Native Pa5X .stg export";
                return false;
            }
            if (sp.bytes.empty()) {
                err = "Refused: empty diagnostic SMF/MIDI payload";
                return false;
            }
        } else {
            if (hasStgExtension(sp.dest) && sp.bytes.size() >= 4u &&
                sp.bytes[0] == 'M' && sp.bytes[1] == 'T' && sp.bytes[2] == 'h' && sp.bytes[3] == 'd') {
                err = "Refused: anti-disguise guard forbids writing raw SMF/MIDI bytes to a .stg path";
                return false;
            }
        }

        // Check destination filesystem state (directories, symlinks to directories, non-overwrite conflicts).
        std::error_code lstatEc;
        const auto lstat = fs::symlink_status(sp.dest, lstatEc);
        const bool entryExists = (!lstatEc && lstat.type() != fs::file_type::not_found);
        if (entryExists) {
            if (fs::is_directory(lstat)) {
                err = "Refused: destination path is an existing directory: " + pathStr(sp.dest);
                return false;
            }
            std::error_code statEc;
            const auto targetStat = fs::status(sp.dest, statEc);
            if (!statEc && fs::is_directory(targetStat)) {
                err = "Refused: destination path points to a directory: " + pathStr(sp.dest);
                return false;
            }
            if (!allowOverwrite) {
                err = "Refused to overwrite existing " + pathStr(sp.dest.filename());
                return false;
            }
        }

        const auto parent = sp.dest.parent_path();
        if (!parent.empty()) {
            std::error_code pec;
            const auto pst = fs::status(parent, pec);
            if (!pec && pst.type() != fs::file_type::not_found && !fs::is_directory(pst)) {
                err = "Refused: parent path exists and is not a directory: " + pathStr(parent);
                return false;
            }
        }
    }

    // ── Phase 1b: Create parent directories and stage ALL files into exclusive temp files ──
    std::vector<fs::path> stagePaths(specs.size());
    auto cleanupStagedRange = [&](size_t count,
                                  std::vector<std::string>& retainedTemps,
                                  std::vector<std::string>& cleanupFailures) {
        const size_t limit = std::min(count, stagePaths.size());
        for (size_t k = 0; k < limit; ++k) {
            auto& sp = stagePaths[k];
            if (sp.empty()) continue;
            std::error_code rc;
            fs::remove(sp, rc);
            std::error_code exEc;
            const auto st = fs::symlink_status(sp, exEc);
            const bool stillExists = (!exEc && st.type() != fs::file_type::not_found);
            if (rc || stillExists) {
                // Retain the path (do not clear sp) and report the surviving temp file honestly.
                retainedTemps.push_back(pathStr(sp));
                cleanupFailures.push_back(
                    "remove staged temp " + pathStr(sp) + " failed (" +
                    (rc ? rc.message() : std::string("file still exists after remove")) + ")");
            } else {
                sp.clear();
            }
        }
    };
    auto appendRollbackIncomplete = [&](const std::vector<std::string>& retainedBackups,
                                        const std::vector<std::string>& retainedTemps,
                                        const std::vector<std::string>& failures) {
        if (failures.empty() && retainedBackups.empty() && retainedTemps.empty()) return;
        std::vector<std::string> retained = retainedBackups;
        retained.insert(retained.end(), retainedTemps.begin(), retainedTemps.end());
        markRollbackIncomplete(outcome, retained);
        std::string rbReport = " [ROLLBACK_INCOMPLETE: partial or temporary files may remain";
        if (!retainedBackups.empty()) {
            rbReport += "; retained backup(s): ";
            for (size_t bi = 0; bi < retainedBackups.size(); ++bi) {
                if (bi > 0u) rbReport += ", ";
                rbReport += retainedBackups[bi];
            }
        }
        if (!retainedTemps.empty()) {
            rbReport += "; retained temp(s): ";
            for (size_t ti = 0; ti < retainedTemps.size(); ++ti) {
                if (ti > 0u) rbReport += ", ";
                rbReport += retainedTemps[ti];
            }
        }
        if (!failures.empty()) {
            rbReport += "; details: ";
            for (size_t fi = 0; fi < failures.size(); ++fi) {
                if (fi > 0u) rbReport += "; ";
                rbReport += failures[fi];
            }
        }
        rbReport += "]";
        err += rbReport;
    };

    for (size_t i = 0; i < specs.size(); ++i) {
        if (hooks.injectStageError) {
            const std::string injected = hooks.injectStageError(i, specs[i].dest);
            if (!injected.empty()) {
                err = injected;
                std::vector<std::string> retainedTemps;
                std::vector<std::string> cleanupFailures;
                cleanupStagedRange(i, retainedTemps, cleanupFailures);
                appendRollbackIncomplete({}, retainedTemps, cleanupFailures);
                return false;
            }
        }
        const auto parent = specs[i].dest.parent_path();
        if (!parent.empty()) {
            std::error_code pec;
            fs::create_directories(parent, pec);
            if (pec) {
                err = "Cannot create output directory " + pathStr(parent) + ": " + pec.message();
                std::vector<std::string> retainedTemps;
                std::vector<std::string> cleanupFailures;
                cleanupStagedRange(i, retainedTemps, cleanupFailures);
                appendRollbackIncomplete({}, retainedTemps, cleanupFailures);
                return false;
            }
        }
        std::function<std::string(const fs::path&)> writeHook;
        if (hooks.injectStageWriteError) {
            writeHook = [&, i](const fs::path& stagedPath) -> std::string {
                return hooks.injectStageWriteError(i, specs[i].dest, stagedPath);
            };
        }
        if (!writeExclusiveStagingFile(specs[i].dest, specs[i].bytes.data(), specs[i].bytes.size(),
                                       stagePaths[i], err, writeHook)) {
            // Note: writeExclusiveStagingFile already attempted removal of stagePaths[i], kept
            // stagePaths[i] non-empty if it survived, and appended ROLLBACK_INCOMPLETE + its path.
            // Clean up any earlier staged temp files 0..i-1 as well.
            if (!stagePaths[i].empty()) markRollbackIncomplete(outcome, {pathStr(stagePaths[i])});
            std::vector<std::string> retainedTemps;
            std::vector<std::string> cleanupFailures;
            cleanupStagedRange(i, retainedTemps, cleanupFailures);
            appendRollbackIncomplete({}, retainedTemps, cleanupFailures);
            return false;
        }
    }

    // ── Phase 2: Atomic publish with full backup & rollback on ANY failure ──
    struct CommitRecord {
        fs::path dest;
        fs::path backup;
        bool hadPreExisting = false;
        bool published = false;
    };
    std::vector<CommitRecord> records(specs.size());
    for (size_t i = 0; i < specs.size(); ++i) {
        records[i].dest = specs[i].dest;
    }

    auto rollbackAll = [&]() {
        std::vector<std::string> rollbackFailures;
        std::vector<std::string> retainedBackups;
        std::vector<std::string> retainedTemps;
        for (size_t idx = records.size(); idx > 0u; --idx) {
            auto& rec = records[idx - 1u];
            if (rec.hadPreExisting && !rec.backup.empty()) {
                std::string rbErr;
                if (hooks.injectRollbackError) {
                    rbErr = hooks.injectRollbackError(rec.dest, rec.backup);
                }
                const bool restored = rbErr.empty() && replaceFileAtomic(rec.backup, rec.dest, rbErr);
                if (restored) {
                    rec.backup.clear();
                    rec.published = false;
                } else {
                    // Never delete or discard the backup when restoration fails; surface its exact path.
                    retainedBackups.push_back(pathStr(rec.backup));
                    rollbackFailures.push_back("restore " + pathStr(rec.dest) +
                                               " from backup " + pathStr(rec.backup) +
                                               " failed (" + rbErr + ")");
                }
            } else if (rec.published) {
                std::string rbErr;
                if (hooks.injectRollbackError) {
                    rbErr = hooks.injectRollbackError(rec.dest, {});
                }
                if (!rbErr.empty()) {
                    retainedTemps.push_back(pathStr(rec.dest));
                    rollbackFailures.push_back("remove newly published " + pathStr(rec.dest) +
                                               " failed (" + rbErr + ")");
                } else {
                    std::error_code rc;
                    fs::remove(rec.dest, rc);
                    if (rc) {
                        retainedTemps.push_back(pathStr(rec.dest));
                        rollbackFailures.push_back("remove newly published " + pathStr(rec.dest) +
                                                   " failed (" + rc.message() + ")");
                    } else {
                        rec.published = false;
                    }
                }
            }
        }
        cleanupStagedRange(stagePaths.size(), retainedTemps, rollbackFailures);
        appendRollbackIncomplete(retainedBackups, retainedTemps, rollbackFailures);
    };

    for (size_t i = 0; i < specs.size(); ++i) {
        if (hooks.injectCommitError) {
            const std::string injected = hooks.injectCommitError(i, specs[i].dest);
            if (!injected.empty()) {
                err = injected;
                rollbackAll();
                return false;
            }
        }
        if (allowOverwrite) {
            std::error_code lstatEc;
            const auto lstat = fs::symlink_status(specs[i].dest, lstatEc);
            const bool existsNow = (!lstatEc && lstat.type() != fs::file_type::not_found);
            if (existsNow) {
                if (fs::is_directory(lstat)) {
                    err = "Refused: destination path is a directory: " + pathStr(specs[i].dest);
                    rollbackAll();
                    return false;
                }
                if (!moveExistingToExclusiveBackup(specs[i].dest, records[i].backup, err)) {
                    if (!records[i].backup.empty()) markRollbackIncomplete(outcome, {pathStr(records[i].backup)});
                    rollbackAll();
                    return false;
                }
                records[i].hadPreExisting = true;
            }
        }

        if (!publishStagedFile(stagePaths[i], specs[i].dest, allowOverwrite, err)) {
            rollbackAll();
            return false;
        }
        stagePaths[i].clear();
        records[i].published = true;
    }

    // All files committed cleanly: remove pre-existing backups (non-fatal warning if a backup cannot be unlinked).
    for (auto& rec : records) {
        if (rec.backup.empty()) continue;
        std::error_code rc;
        fs::remove(rec.backup, rc);
        std::error_code exEc;
        const auto exSt = fs::symlink_status(rec.backup, exEc);
        const bool stillExists = (!exEc && exSt.type() != fs::file_type::not_found);
        if (rc || stillExists) {
            if (postCommitWarnings != nullptr) {
                postCommitWarnings->push_back(
                    "Post-commit backup cleanup left " + pathStr(rec.backup) + " (" +
                    (rc ? rc.message() : std::string("file still exists after remove")) + ")");
            }
        } else {
            rec.backup.clear();
        }
    }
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
    const std::string raw = pathGenericStr(withoutExt);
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
    if (baseParts.empty()) return false;
    if (candParts.size() >= baseParts.size() && std::equal(baseParts.begin(), baseParts.end(), candParts.begin())) {
        return true;
    }
    // Case-insensitive volumes: another spelling of `base` is the same directory while the strings differ. Compare
    // filesystem identity of `base` with `candidate` and every existing ancestor; any identity-check error fails closed.
    std::error_code bec;
    const bool baseExists = std::filesystem::exists(base, bec);
    if (bec) return true;
    if (!baseExists) return false;
    for (std::filesystem::path p = normalize(candidate);; p = p.parent_path()) {
        std::error_code eec;
        const bool exists = std::filesystem::exists(p, eec);
        if (eec) return true;
        if (exists) {
            std::error_code qec;
            const bool same = std::filesystem::equivalent(p, base, qec);
            if (qec || same) return true;
        }
        if (!p.has_relative_path()) break;   // reached the root
    }
    return false;
}

// A primary output leaf only has to be a single, safe directory entry; any other UTF-8 name is kept verbatim.
inline bool isSafeOutputLeaf(const std::string& leaf) {
    if (leaf.empty() || leaf == "." || leaf == "..") return false;
    for (unsigned char c : leaf) {
        if (c == '/' || c == '\\' || c < 0x20u || c == 0x7Fu) return false;
    }
#ifdef _WIN32
    // Windows-only rules: forbidden characters (':' would address an NTFS alternate data stream), trailing space/dot
    // (silently stripped by Win32, so the file would land under a different name), and reserved device names.
    for (unsigned char c : leaf) {
        if (c == '<' || c == '>' || c == ':' || c == '"' || c == '|' || c == '?' || c == '*') return false;
    }
    if (leaf.back() == ' ' || leaf.back() == '.') return false;
    // Conservative: a stem ending in space/dot ("name .stg") is trimmed or mis-handled by many Windows shells/tools.
    const size_t lastDot = leaf.rfind('.');
    if (lastDot != std::string::npos && lastDot > 0u && (leaf[lastDot - 1u] == ' ' || leaf[lastDot - 1u] == '.')) {
        return false;
    }
    const std::string stem = toLowerAscii(leaf.substr(0, leaf.find('.')));
    std::string base = stem;
    while (!base.empty() && base.back() == ' ') base.pop_back();   // "CON .stg" also opens the device
    if (base == "con" || base == "prn" || base == "aux" || base == "nul") return false;
    if (base.size() == 4u && (base.compare(0, 3, "com") == 0 || base.compare(0, 3, "lpt") == 0) &&
        base[3] >= '1' && base[3] <= '9') {
        return false;
    }
#endif
    return true;
}

// Asks the destination filesystem itself whether two planned leaf names are one directory entry (case folding,
// Unicode normalization): each leaf is created exclusively in a fresh scratch folder inside destDir, then removed.
// Returns false with `err` set on an alias or on any probe error (fail closed).
#ifndef _WIN32
// One name-probe entry this invocation created, with the identity it had at creation.
struct ProbeEntry {
    std::string name;
    dev_t       dev = 0;
    ino_t       ino = 0;
    bool        haveId = false;
};

// Removes only probe entries whose current (dev, ino, regular-file) identity still matches what this invocation
// created, then rmdirs the scratch dir. Anything unexpected is preserved and reported in cleanupErr.
// Returns true on an identity mismatch (moved/replaced scratch dir or swapped entry): the pathnames may then name
// something unrelated, so callers must not recommend removing them.
inline bool cleanupNameProbeEntries(int dfd, const std::string& probePath, const struct stat& probeId,
                                    const std::vector<ProbeEntry>& created, std::string& cleanupErr) {
    struct stat nowId {};
    const bool sameDir = ::lstat(probePath.c_str(), &nowId) == 0 && S_ISDIR(nowId.st_mode) &&
                         nowId.st_dev == probeId.st_dev && nowId.st_ino == probeId.st_ino;
    if (!sameDir) {
        cleanupErr += "; name-probe folder moved or replaced, nothing removed; uncertain residue:";
        for (const auto& c : created) cleanupErr += " " + probePath + "/" + c.name;
        return true;
    }
    bool allRemoved = true, mismatch = false;
    for (const auto& c : created) {
        struct stat st {};
        if (::fstatat(dfd, c.name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) {
            if (errno == ENOENT) continue;   // already gone
            allRemoved = false;
            cleanupErr += "; cannot verify " + probePath + "/" + c.name + " (" + std::strerror(errno) + "), preserved";
            continue;
        }
        if (!c.haveId || !S_ISREG(st.st_mode) || st.st_dev != c.dev || st.st_ino != c.ino) {
            allRemoved = false;
            mismatch = true;
            cleanupErr += "; unexpected entry " + probePath + "/" + c.name + " (identity changed), preserved";
            continue;
        }
        if (::unlinkat(dfd, c.name.c_str(), 0) != 0 && errno != ENOENT) {
            allRemoved = false;
            cleanupErr += "; unlink " + probePath + "/" + c.name + " failed (" + std::strerror(errno) + ")";
        }
    }
    if (allRemoved && ::rmdir(probePath.c_str()) != 0) {
        cleanupErr += "; rmdir failed (" + std::string(std::strerror(errno)) + ")";
    }
    return mismatch;
}
#endif

inline bool probeDestinationNameAliases(const std::filesystem::path& destDir,
                                        const std::vector<std::filesystem::path>& leafPaths, std::string& err,
                                        const std::function<void(const std::string& probePath)>& beforeCleanupForTesting = {}) {
    namespace fs = std::filesystem;
    // POSIX: private scratch dir; only entries this call created are removed, each identity-verified first. Windows: no
    // disk access at all (in-memory ordinal case-folded comparison). No pathname remove_all anywhere.
    bool ok = true;
    bool identityMismatch = false;   // never recommend removing a pathname that may now name something else
    std::string cleanupErr;
#ifdef _WIN32
    // No scratch directory on Windows (no create->open provenance gap, no residue). Names stay native UTF-16 end to end
    // (path::wstring, never a narrow/ANSI round-trip) and are compared with the OS's ordinal case-insensitive
    // comparison, which matches NTFS/FAT/exFAT name aliasing. Comparator errors fail closed.
    (void)beforeCleanupForTesting;
    (void)identityMismatch;
    const std::string probePath;
    const auto u8 = [](const std::filesystem::path& p) { return pathStr(p); };
    std::vector<std::wstring> wide;
    for (const auto& lp : leafPaths) wide.push_back(lp.filename().wstring());
    for (size_t i = 0; i < wide.size() && ok; ++i) {
        // 8.3 short names (e.g. FILENA~1.STG) can alias a different long name in the same folder without any case
        // match; '~' is required in every generated short name, so refuse it whenever names could collide.
        if (wide.size() >= 2u && wide[i].find(L'~') != std::wstring::npos) {
            ok = false;
            err = "Refused: output name '" + u8(leafPaths[i]) +
                  "' contains '~' and could be a Windows 8.3 short-name alias of another output in this batch";
            break;
        }
        for (size_t j = 0; j < i; ++j) {
            const int cmp = ::CompareStringOrdinal(wide[j].c_str(), -1, wide[i].c_str(), -1, TRUE);
            const DWORD cmpErr = ::GetLastError();   // captured before any allocation can reset it
            if (cmp == 0) {
                ok = false;
                err = "Refused: cannot compare output names '" + u8(leafPaths[j]) + "' and '" + u8(leafPaths[i]) +
                      "' (Win32 error " + std::to_string(cmpErr) + ")";
                break;
            }
            if (cmp != CSTR_LESS_THAN && cmp != CSTR_GREATER_THAN) {   // CSTR_EQUAL or anything unexpected
                ok = false;
                err = "Refused: '" + u8(leafPaths[j]) + "' and '" + u8(leafPaths[i]) +
                      "' are the same file name on the destination volume (case/Unicode alias)";
                break;
            }
            // Existing entries: two planned names that already resolve to one file are aliases however they are spelled.
            std::error_code e1, e2, eq;
            const fs::path pj = destDir / leafPaths[j].filename(), pi = destDir / leafPaths[i].filename();
            if (fs::exists(pj, e1) && fs::exists(pi, e2) && fs::equivalent(pj, pi, eq) && !eq) {
                ok = false;
                err = "Refused: '" + u8(leafPaths[j]) + "' and '" + u8(leafPaths[i]) +
                      "' already name the same file on the destination volume (alias)";
                break;
            }
        }
    }
#else
    std::vector<std::string> leaves;
    for (const auto& lp : leafPaths) leaves.push_back(lp.string());
    std::string tmpl = (destDir / ".aiarr_name_probe_XXXXXX").string();
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    if (::mkdtemp(buf.data()) == nullptr) {   // mkdtemp creates exclusively with mode 0700
        err = "Refused: cannot create a name-probe folder in " + pathStr(destDir) + ": " + std::strerror(errno);
        return false;
    }
    const std::string probePath(buf.data());
    struct stat probeId {};
    const int dfd = ::open(probePath.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dfd < 0 || ::fstat(dfd, &probeId) != 0) {
        const int e = errno;
        if (dfd >= 0) ::close(dfd);
        err = "Refused: cannot open name-probe folder: " + std::string(std::strerror(e)) +
              " [probe cleanup incomplete; former scratch path unverified (inspect contents manually; do not blindly"
              " remove): " + probePath + "]";
        return false;
    }
    std::vector<ProbeEntry> created;   // only names this invocation created
    for (size_t i = 0; i < leaves.size() && ok; ++i) {
        const int fd = ::openat(dfd, leaves[i].c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd >= 0) {
            struct stat st {};
            ProbeEntry pe;
            pe.name = leaves[i];
            pe.haveId = ::fstat(fd, &st) == 0;
            const int se = errno;
            ::close(fd);
            if (pe.haveId) {
                pe.dev = st.st_dev;
                pe.ino = st.st_ino;
            } else {
                ok = false;
                err = "Refused: cannot stat probe entry '" + leaves[i] + "': " + std::strerror(se);
            }
            created.push_back(pe);
            continue;
        }
        const int e = errno;
        ok = false;
        if (e == EEXIST) {
            std::string other = "an earlier output";
            struct stat st {};
            if (::fstatat(dfd, leaves[i].c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0) {
                for (const auto& c : created) {
                    if (c.haveId && c.dev == st.st_dev && c.ino == st.st_ino) { other = c.name; break; }
                }
            }
            err = "Refused: '" + other + "' and '" + leaves[i] +
                  "' are the same file name on the destination volume (case/Unicode alias)";
        } else {
            err = "Refused: cannot probe output name '" + leaves[i] + "': " + std::strerror(e);
        }
    }
    if (beforeCleanupForTesting) beforeCleanupForTesting(probePath);
    identityMismatch = cleanupNameProbeEntries(dfd, probePath, probeId, created, cleanupErr);
    ::close(dfd);
#endif
    if (!cleanupErr.empty()) {
        if (ok) err = "Refused: cannot remove name-probe folder";
        // Never advise deleting the scratch path: its contents/ownership are unverified once cleanup fails.
        err += " [name-probe cleanup failed" + cleanupErr + "; probe cleanup incomplete; former scratch path unverified" +
               (identityMismatch ? std::string(" (identity mismatch)") : std::string()) +
               " (inspect contents manually; do not blindly remove): " + probePath + "]";
        ok = false;
    }
    return ok;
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

enum class ExportOutputFormat : uint8_t {
    Pa5xSmfMidi = 0,
    NativePa5xStg = 1
};

inline const char* exportOutputFormatUiLabel(ExportOutputFormat fmt) noexcept {
    switch (fmt) {
        case ExportOutputFormat::Pa5xSmfMidi:
            return "Korg Pa5X Style SMF (.mid — Import SMF)";
        case ExportOutputFormat::NativePa5xStg:
            return "Native Pa5X Style (.stg — Structurally Validated Offline, Not Pa5X Verified)";
    }
    return "Korg Pa5X Style SMF (.mid — Import SMF)";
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
    // NF-10: First-class Native Pa5X .stg export options (default stays Pa5xSmfMidi for 100% backwards compatibility).
    ExportOutputFormat            output_format = ExportOutputFormat::Pa5xSmfMidi;
    std::filesystem::path         explicit_output_path;     // Optional single-file explicit output path (strictly extension-checked)
    std::filesystem::path         stg_template_path;        // Optional .stg template for opaque-preserving TemplatePatcher mode
    bool                          emit_diagnostic_midi = false;      // Opt-in diagnostic .mid sidecar in NativePa5xStg mode (default OFF)
    bool                          emit_resource_manifest = false;    // Opt-in NF-06 resource manifest JSON in NativePa5xStg mode (default OFF)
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

// Native .stg status labels. The structural-success label is reserved for an actual validated publication.
inline constexpr const char* kNativeLabelRequested = "NATIVE_PA5X_STG_REQUESTED";
inline constexpr const char* kNativeLabelCancelled = "CANCELLED";
inline constexpr const char* kNativeLabelRejected = "REJECTED / NOT_PUBLISHED";
inline constexpr const char* kNativeLabelRollbackIncomplete = "FAILED / ROLLBACK_INCOMPLETE";

// Per-item native batch evidence, parallel to StyleConvertSnapshot::batch_items.
struct NativeBatchItemEvidence {
    bool        nf06_executed = false;       // NF-06 resource resolution actually ran for this item
    std::string native_error_code;           // bridge error name when the native gate rejected the item
    bool        rollback_incomplete = false; // structured publisher outcome: a failed rollback left files behind
    std::vector<std::string> retained_recovery_paths;  // exact files left on disk for manual recovery
};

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
    ExportOutputFormat       output_format = ExportOutputFormat::Pa5xSmfMidi;
    std::filesystem::path    output_dir;
    std::filesystem::path    output_mid_path;
    std::filesystem::path    output_stg_path;
    std::filesystem::path    diagnostic_midi_path;
    std::filesystem::path    resource_manifest_path;
    std::filesystem::path    batch_summary_json_path;
    std::filesystem::path    batch_summary_md_path;

    // NF-09 / NF-10 Native Pa5X .stg epistemic & resource resolution telemetry
    std::string              epistemic_label;
    bool                     native_sound_write_hold_active = true;
    std::vector<std::string> unresolved_blockers;
    std::string              resource_manifest_json;
    std::string              resource_manifest_text;
    size_t                   factory_catalog_tracks = 0;
    size_t                   gm2_fallback_tracks = 0;
    size_t                   blocked_user_bank_tracks = 0;
    size_t                   invalid_sound_tracks = 0;
    // True only when NF-06 resource resolution actually ran; false means the counts above are from a stage never reached.
    bool                     nf06_executed = false;

    // NF-12A Section 4 Template Compatibility Audit telemetry
    bool                     template_compatibility_audited = false;
    bool                     template_compatibility_ok = false;
    std::string              template_compatibility_summary;
    std::string              template_compatibility_json;
    std::vector<std::string> template_blocked_families;
    std::vector<std::string> template_blocking_reasons;

    // Batch counters
    uint32_t    batch_succeeded = 0;
    uint32_t    batch_failed = 0;
    uint32_t    batch_skipped_unsupported = 0;
    uint32_t    batch_cancelled_remaining = 0;
    std::vector<exporters::korg::BatchItemSummary> batch_items;   // per-item outcome, in sorted discovery order
    std::vector<NativeBatchItemEvidence> batch_item_evidence;     // parallel to batch_items
    bool        rollback_incomplete = false;                      // any publication left files after a failed rollback
    std::vector<std::string> rollback_retained_paths;             // files left on disk by an incomplete rollback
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

    // Test-only fault injection for the native transactional publisher; never set in production. Synchronized
    // under mu_; refused (returns false) while a run is active. start() captures a per-run copy for the worker.
    bool setPublishHooksForTesting(conv_detail::TransactionalPublishHooks hooks) {
        std::lock_guard<std::mutex> lk(mu_);
        if (running_.load(std::memory_order_acquire)) return false;
        publish_hooks_ = std::move(hooks);
        return true;
    }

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

    // NF-10 convenience synchronous entrypoint for Native Pa5X .stg export (runs off-thread via start() + waitForCompletion()).
    StyleConvertSnapshot exportNativeStg(StyleConvertRequest req, std::string* out_error = nullptr) {
        req.output_format = ExportOutputFormat::NativePa5xStg;
        if (!start(req, {}, out_error)) {
            return snapshot();
        }
        waitForCompletion();
        return snapshot();
    }

    // Starts single-file or batch conversion strictly off-thread. Returns false immediately if busy or invalid request.
    bool start(const StyleConvertRequest& req, ProgressCallback on_update = {}, std::string* out_error = nullptr) {
        if (running_.exchange(true, std::memory_order_acq_rel)) {
            if (out_error) *out_error = "A conversion is already running; wait for it to finish or cancel it first.";
            return false;
        }
        // Join any previous finished thread before launching the new worker.
        joinWorker();

        const bool isNativeStg = (req.output_format == ExportOutputFormat::NativePa5xStg);
        StyleConvertRequest effReq = req;
        if (effReq.output_dir.empty() && !effReq.explicit_output_path.empty()) {
            const auto parent = effReq.explicit_output_path.parent_path();
            effReq.output_dir = parent.empty() ? std::filesystem::path(".") : parent;
        }

        // Fast fail-closed validation on caller thread (microseconds; zero heavy I/O).
        std::string preErr;
        if (effReq.source_path.empty()) {
            preErr = "Select a source Yamaha .sty file or folder first.";
        } else if (effReq.output_dir.empty()) {
            preErr = "Select an output folder first.";
        } else if (effReq.batch_mode && !effReq.explicit_output_path.empty()) {
            preErr = "Refused: explicit_output_path is only supported for single-file conversion.";
        } else if (!isNativeStg && !effReq.explicit_output_path.empty() &&
                   conv_detail::hasStgExtension(effReq.explicit_output_path)) {
            preErr = "Refused: anti-disguise guard forbids writing raw SMF/MIDI bytes to a .stg path; use NativePa5xStg format.";
        } else if (!isNativeStg && !effReq.stg_template_path.empty()) {
            preErr = "Refused: stg_template_path requires NativePa5xStg output format.";
        } else if (isNativeStg && effReq.target != intelligence::TargetPlatformId::KorgPa5X) {
            preErr = "Refused: Native Pa5X .stg export only supports Korg Pa5X target.";
        } else if (isNativeStg && !effReq.explicit_output_path.empty() &&
                   !conv_detail::hasStgExtension(effReq.explicit_output_path)) {
            preErr = "Refused: Native Pa5X .stg export output path must end with .stg.";
        } else {
            std::error_code ec;
            if (!std::filesystem::exists(effReq.source_path, ec)) {
                preErr = "Source path does not exist: " + effReq.source_path.string();
            } else if (effReq.batch_mode && !std::filesystem::is_directory(effReq.source_path, ec)) {
                preErr = "Batch mode requires a source folder: " + effReq.source_path.string();
            } else if (!effReq.batch_mode && !std::filesystem::is_regular_file(effReq.source_path, ec)) {
                preErr = "Single-file mode requires a regular style file: " + effReq.source_path.string();
            } else if (!effReq.batch_mode && !conv_detail::isYamahaStyleExt(effReq.source_path)) {
                preErr = "Unsupported file format (expected Yamaha .sty/.prs/.sst/.bcs/.pcs/.fps): " +
                         effReq.source_path.filename().string();
            } else if (isNativeStg && !effReq.stg_template_path.empty() &&
                       (!std::filesystem::exists(effReq.stg_template_path, ec) ||
                        !std::filesystem::is_regular_file(effReq.stg_template_path, ec) ||
                        !conv_detail::hasStgExtension(effReq.stg_template_path))) {
                preErr = "Refused: .stg template must be an existing regular .stg file: " + effReq.stg_template_path.string();
            } else if (effReq.batch_mode && conv_detail::pathEqualsOrInside(effReq.output_dir, effReq.source_path)) {
                preErr = "Refused: output folder must not equal or be inside the source folder (source protection).";
            } else if (!effReq.batch_mode && conv_detail::pathEqualsOrInside(effReq.output_dir, effReq.source_path)) {
                preErr = "Refused: output path must not overwrite the source file.";
            } else if (effReq.diagnostic_export &&
                       (effReq.diagnostic_dir.empty() ||
                        conv_detail::pathEqualsOrInside(effReq.diagnostic_dir, effReq.output_dir) ||
                        conv_detail::pathEqualsOrInside(effReq.output_dir, effReq.diagnostic_dir) ||
                        conv_detail::pathEqualsOrInside(effReq.diagnostic_dir, effReq.source_path))) {
                preErr = "Diagnostic export needs its own folder, separate from the output folder and the source.";
            } else if (!effReq.batch_mode) {
                const auto targetOut = !effReq.explicit_output_path.empty()
                                           ? effReq.explicit_output_path
                                           : (isNativeStg
                                                  ? conv_detail::deriveOutputStgPath(effReq.source_path, effReq.output_dir)
                                                  : conv_detail::deriveOutputMidPath(effReq.source_path, effReq.output_dir));
                if (conv_detail::samePath(targetOut, effReq.source_path)) {
                    preErr = "Refused: output file would overwrite the source file.";
                } else if (isNativeStg && !effReq.stg_template_path.empty() &&
                           conv_detail::samePath(targetOut, effReq.stg_template_path)) {
                    preErr = "Refused: output .stg file would overwrite the input .stg template.";
                } else if (!effReq.allow_overwrite && std::filesystem::exists(targetOut, ec)) {
                    preErr = "OVERWRITE_CONFIRMATION_REQUIRED: " + targetOut.filename().string() +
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
                snap_.batch_mode = effReq.batch_mode;
                snap_.output_format = effReq.output_format;
                snap_.status = ExportStatus::Rejected;
                snap_.stage_text = "Refused";
                snap_.error = preErr;
                snap_.summary_report_text = "Conversion refused: " + preErr + "\n";
                if (isNativeStg) {
                    snap_.epistemic_label = kNativeLabelRejected;
                    snap_.status_banner = std::string(kNativeLabelRejected) +
                                          " | hardwareVerified=false | l3Status=NOT_TESTED | NATIVE_SOUND_WRITE_HOLD=ACTIVE";
                    snap_.hardware_verified = false;
                    snap_.l3_status = media::panative::kBridgeL3Status;
                    snap_.native_sound_write_hold_active = true;
                }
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
            run_hooks_ = publish_hooks_;   // immutable per-run copy, published to the worker by thread creation
            snap_.running = true;
            snap_.finished = false;
            snap_.batch_mode = effReq.batch_mode;
            snap_.output_format = effReq.output_format;
            snap_.stage_text = effReq.batch_mode ? "Scanning batch folder..."
                                                 : (isNativeStg ? "Starting native .stg conversion..." : "Starting conversion...");
            snap_.requested_mode_label = conversionModeUiLabel(effReq.mode);
            snap_.target_label = targetPlatformUiLabel(effReq.target);
            snap_.target_export_notice = nonPa5xExportNotice(effReq.target);
            snap_.output_dir = effReq.output_dir;
            if (isNativeStg) {
                snap_.epistemic_label = kNativeLabelRequested;
                snap_.hardware_verified = false;
                snap_.l3_status = media::panative::kBridgeL3Status;
                snap_.native_sound_write_hold_active = true;
                snap_.status_banner =
                    "IN_PROGRESS | hardwareVerified=false | l3Status=NOT_TESTED | NATIVE_SOUND_WRITE_HOLD=ACTIVE";
            }
        }
        if (on_update) on_update();

        worker_ = std::thread([this, effReq, cb = std::move(on_update)]() {
            runWorker(effReq, cb);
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
        std::filesystem::path stg_path;
        std::filesystem::path diagnostic_midi_path;
        std::filesystem::path resource_manifest_path;
        std::string effective_mode_label;
        std::string gate_decision_label;
        ExportStatus status = ExportStatus::None;
        std::vector<std::string> warnings;
        bool diagnostic_ok = true;
        std::string diagnostic_error;
        std::string epistemic_label;
        bool native_sound_write_hold_active = true;
        std::vector<std::string> unresolved_blockers;
        std::string resource_manifest_json;
        std::string resource_manifest_text;
        size_t factory_catalog_tracks = 0;
        size_t gm2_fallback_tracks = 0;
        size_t blocked_user_bank_tracks = 0;
        size_t invalid_sound_tracks = 0;
        bool nf06_executed = false;
        std::string native_error_code;
        bool rollback_incomplete = false;
        std::vector<std::string> retained_recovery_paths;
        bool template_compatibility_audited = false;
        bool template_compatibility_ok = false;
        std::string template_compatibility_summary;
        std::string template_compatibility_json;
        std::vector<std::string> template_blocked_families;
        std::vector<std::string> template_blocking_reasons;
    };

    // Caller holds mu_. The structural-success label is stamped only when at least one item was actually published.
    void setNativeBatchLabelLocked(const StyleConvertRequest& req, uint32_t succeeded, bool cancelled, bool rollbackIncomplete) {
        if (req.output_format != ExportOutputFormat::NativePa5xStg) return;
        // A cancelled batch is CANCELLED in aggregate even if some items were published (per-item records keep detail).
        const char* label = rollbackIncomplete && (cancelled || succeeded == 0u) ? kNativeLabelRollbackIncomplete
                            : cancelled                                         ? kNativeLabelCancelled
                            : succeeded > 0u                                    ? media::panative::kBridgeEpistemicLabel
                                                                                : kNativeLabelRejected;
        snap_.epistemic_label = label;
        snap_.rollback_incomplete = rollbackIncomplete;
        const bool rbHidden = rollbackIncomplete && !cancelled && succeeded > 0u;
        snap_.status_banner = std::string(label) + (rbHidden ? " | ROLLBACK_INCOMPLETE on some items" : "") +
                              (cancelled && succeeded > 0u ? " | " + std::to_string(succeeded) + " item(s) published before cancel" : "") +
                              " | hardwareVerified=false | l3Status=NOT_TESTED | NATIVE_SOUND_WRITE_HOLD=ACTIVE";
    }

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
                                const ProgressCallback& cb,
                                const std::vector<std::filesystem::path>& publishedEarlierInBatch = {}) {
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

        if (req.output_format == ExportOutputFormat::NativePa5xStg) {
            setStage("Resolving factory sounds & building Native Pa5X .stg...", 0.80);
            out.epistemic_label = kNativeLabelRequested;
            out.native_sound_write_hold_active = true;
            out.effective_mode_label = effModeStr;
            out.gate_decision_label = gateStr;

            media::panative::NativeStgBridgeOptions bridgeOpts;
            bridgeOpts.canonical.identity = inputPath.filename().stem().string();
            bridgeOpts.canonical.provenance = isReferenceMode ? "MODE_0_REFERENCE" : "REFERENCE_TRANSLATOR_V1";
            bridgeOpts.canonical.source = media::panative::SourceKind::YamahaSff;
            bridgeOpts.canonical.require384Ppqn = (req.ppqn == 384);
            bridgeOpts.emitDiagnosticSmf = req.emit_diagnostic_midi || req.diagnostic_export;

            if (!req.stg_template_path.empty()) {
                std::ifstream tf(req.stg_template_path, std::ios::binary);
                if (!tf) {
                    out.ok = false;
                    out.status = ExportStatus::Rejected;
                    out.error = "Cannot read .stg template: " + req.stg_template_path.string();
                    return out;
                }
                bridgeOpts.templateBytes.assign((std::istreambuf_iterator<char>(tf)), std::istreambuf_iterator<char>());
                if (tf.bad() || bridgeOpts.templateBytes.empty()) {
                    out.ok = false;
                    out.status = ExportStatus::Rejected;
                    out.error = "Empty or unreadable .stg template: " + req.stg_template_path.string();
                    return out;
                }
            }

            const auto bridgeRes = media::panative::exportKorgStyleToNativeStg(*styleToWrite, mapped.report, bridgeOpts);
            out.epistemic_label = bridgeRes.ok() ? bridgeRes.summary.epistemicLabel : std::string(kNativeLabelRejected);
            out.native_sound_write_hold_active = bridgeRes.summary.nativeSoundWriteHoldActive;
            out.unresolved_blockers = bridgeRes.summary.unresolvedBlockers;
            out.resource_manifest_json = bridgeRes.resourceManifestJson;
            out.resource_manifest_text = bridgeRes.resourceManifestText;
            out.factory_catalog_tracks = bridgeRes.resourceManifest.factoryCatalogCount;
            out.gm2_fallback_tracks = bridgeRes.resourceManifest.gm2FallbackCount;
            out.blocked_user_bank_tracks = bridgeRes.resourceManifest.blockedUserBankCount;
            out.invalid_sound_tracks = bridgeRes.resourceManifest.invalidCount;
            out.nf06_executed = bridgeRes.resourceManifest.totalActiveTracks > 0u;
            out.template_compatibility_audited = bridgeRes.templateCompatibility.audited;
            out.template_compatibility_ok = bridgeRes.templateCompatibility.compatible;
            if (bridgeRes.templateCompatibility.audited) {
                out.template_compatibility_summary =
                    media::panative::formatTemplateCompatibilityOneLineSummary(bridgeRes.templateCompatibility);
                out.template_compatibility_json = bridgeRes.templateCompatibilityJson;
                out.template_blocked_families = bridgeRes.templateCompatibility.blockedFamilyNames;
                out.template_blocking_reasons = bridgeRes.templateCompatibility.blockingReasons;
            }
            // Reports embed the structural label even when the bridge rejects: never surface it then.
            auto scrubRejected = [](std::string t) {
                return conv_detail::replaceAllCopy(conv_detail::replaceAllCopy(std::move(t), media::panative::kBridgeEpistemicLabel,
                                                                               kNativeLabelRejected),
                                                   "STRUCTURALLY VALID", kNativeLabelRejected);
            };
            if (!bridgeRes.ok()) {
                for (std::string* t : {&out.resource_manifest_json, &out.resource_manifest_text,
                                       &out.template_compatibility_summary, &out.template_compatibility_json}) {
                    *t = scrubRejected(std::move(*t));
                }
            }

            // Status line is chosen per outcome: a rejected/unpublished export never carries the structural-success label.
            // out.epistemic_label holds the outcome label (structural label only after a validated publication).
            auto nsumHead = [&]() {
                return "# Native Pa5X .stg Export Summary\n\n- **Input:** `" + baseName + "`\n- **Epistemic Status:** `" +
                       out.epistemic_label + "`\n";
            };
            std::ostringstream nsum;
            nsum << "- **Hardware Verified:** `false` | **L3 Status:** `NOT_TESTED` | **NATIVE_SOUND_WRITE_HOLD:** `ACTIVE`\n";
            nsum << "- **Emit Mode:** `"
                 << (bridgeRes.summary.emitMode == media::panative::NativeStgEmitMode::TemplatePatcher
                         ? "TemplatePatcher (NF-12A strict compatibility enforced)"
                         : "StructuralBuilder")
                 << "`\n";
            if (out.nf06_executed) {
                nsum << "- **NF-06 Resource Resolution:** activeTracks=" << bridgeRes.resourceManifest.totalActiveTracks
                     << ", factoryCatalog=" << out.factory_catalog_tracks
                     << ", gm2Fallback=" << out.gm2_fallback_tracks
                     << ", blockedUserBank=" << out.blocked_user_bank_tracks
                     << ", invalid=" << out.invalid_sound_tracks << "\n";
            } else {
                nsum << "- **NF-06 Resource Resolution:** not reached — rejected earlier (`nf06Executed=false`)\n";
            }
            nsum << "- **Musical Acceptance Gate:** `NOT_RUN` (native .stg path reports structural validation only)\n";
            if (bridgeRes.templateCompatibility.audited) {
                nsum << "- **NF-12A Template Compatibility Audit:** `" << out.template_compatibility_summary << "`\n";
                for (const auto& br : out.template_blocking_reasons) {
                    nsum << "  - BLOCKED: " << br << "\n";
                }
            }
            nsum << "- **Unresolved Native Blockers:** ";
            for (size_t bi = 0; bi < out.unresolved_blockers.size(); ++bi) {
                if (bi > 0u) nsum << ", ";
                nsum << "`" << out.unresolved_blockers[bi] << "`";
            }
            nsum << "\n";

            if (!bridgeRes.ok()) {
                out.ok = false;
                out.status = ExportStatus::Rejected;
                out.native_error_code = media::panative::bridgeErrorName(bridgeRes.error);
                out.error = std::string("Native .stg export failed (") +
                            media::panative::bridgeErrorName(bridgeRes.error) + "): " + bridgeRes.message;
                nsum << "\n**Status:** REJECTED — " << out.error << " (zero .stg file written)\n";
                out.summary_text = nsumHead() + nsum.str();
                out.track_text = out.resource_manifest_text;
                out.mode_comp_text = out.summary_text;
                out.edit_sheet_text = scrubRejected(mapped.report.style_edit_sheet_md);
                out.manifest.ok = false;
                out.manifest.error = out.error;
                return out;
            }

            const auto stgTarget = !req.explicit_output_path.empty()
                                       ? req.explicit_output_path
                                       : conv_detail::deriveOutputStgPath(inputPath, destDir);
            const auto stgParent = stgTarget.parent_path();
            const bool useDiagDir = req.diagnostic_export && !diagDir.empty();
            const auto sidecarBaseDir = useDiagDir ? diagDir : (stgParent.empty() ? destDir : stgParent);

            std::filesystem::path plannedDiagMidPath;
            std::filesystem::path plannedResManPath;

            // Prepare complete summary text before transactional publish so any diagnostic summary matches exact outputs.
            std::ostringstream nsumFinal;
            nsumFinal << nsumHead() << nsum.str();
            nsumFinal << "- **Output File:** `" << stgTarget.filename().string() << "` (" << bridgeRes.stgBytes.size() << " bytes)\n";
            if (req.emit_diagnostic_midi) {
                plannedDiagMidPath = conv_detail::deriveOutputSidecarPath(inputPath, sidecarBaseDir, ".diagnostic.mid");
                nsumFinal << "- **Diagnostic MIDI Sidecar:** `" << plannedDiagMidPath.filename().string() << "`\n";
            }
            if (req.emit_resource_manifest) {
                plannedResManPath = conv_detail::deriveOutputSidecarPath(inputPath, sidecarBaseDir, ".resource_manifest.json");
                nsumFinal << "- **Resource Manifest Sidecar:** `" << plannedResManPath.filename().string() << "`\n";
            }
            nsumFinal << "\n" << formatReport(mapped.report, *styleToWrite);
            const std::string finalSummaryText = nsumFinal.str();

            // P1: Build the complete all-or-nothing transactional publish list (primary .stg + all enabled sidecars).
            std::vector<conv_detail::PublishFileSpec> txFiles;
            {
                conv_detail::PublishFileSpec stgSpec;
                stgSpec.dest = stgTarget;
                stgSpec.bytes.assign(
                    reinterpret_cast<const uint8_t*>(bridgeRes.stgBytes.data()),
                    reinterpret_cast<const uint8_t*>(bridgeRes.stgBytes.data()) + bridgeRes.stgBytes.size());
                stgSpec.kind = conv_detail::PublishFileKind::NativeStg;
                txFiles.push_back(std::move(stgSpec));
            }
            if (req.emit_diagnostic_midi) {
                if (bridgeRes.diagnosticSmfBytes.empty()) {
                    out.ok = false;
                    out.status = ExportStatus::Rejected;
                    out.error = "Diagnostic MIDI serialization produced empty bytes (zero files written)";
                    out.epistemic_label = kNativeLabelRejected;
                    out.stg_path.clear();
                    out.summary_text = nsumHead() + nsum.str() + "\n**Status:** REJECTED — " + out.error + "\n";
                    out.manifest.ok = false;
                    out.manifest.error = out.error;
                    return out;
                }
                conv_detail::PublishFileSpec midSpec;
                midSpec.dest = plannedDiagMidPath;
                midSpec.bytes = bridgeRes.diagnosticSmfBytes;
                midSpec.kind = conv_detail::PublishFileKind::SmfMidi;
                txFiles.push_back(std::move(midSpec));
            }
            if (req.emit_resource_manifest) {
                conv_detail::PublishFileSpec manSpec;
                manSpec.dest = plannedResManPath;
                manSpec.bytes.assign(
                    reinterpret_cast<const uint8_t*>(out.resource_manifest_json.data()),
                    reinterpret_cast<const uint8_t*>(out.resource_manifest_json.data()) + out.resource_manifest_json.size());
                manSpec.kind = conv_detail::PublishFileKind::Generic;
                txFiles.push_back(std::move(manSpec));
            }
            if (useDiagDir) {
                conv_detail::PublishFileSpec dManSpec;
                dManSpec.dest = diagDir / "resource_manifest.json";
                dManSpec.bytes.assign(
                    reinterpret_cast<const uint8_t*>(out.resource_manifest_json.data()),
                    reinterpret_cast<const uint8_t*>(out.resource_manifest_json.data()) + out.resource_manifest_json.size());
                dManSpec.kind = conv_detail::PublishFileKind::Generic;
                txFiles.push_back(std::move(dManSpec));

                conv_detail::PublishFileSpec dSumSpec;
                dSumSpec.dest = diagDir / "native_stg_summary.md";
                dSumSpec.bytes.assign(
                    reinterpret_cast<const uint8_t*>(finalSummaryText.data()),
                    reinterpret_cast<const uint8_t*>(finalSummaryText.data()) + finalSummaryText.size());
                dSumSpec.kind = conv_detail::PublishFileKind::Generic;
                txFiles.push_back(std::move(dSumSpec));
            }

            std::vector<std::filesystem::path> protectedInputs = {inputPath};
            if (!req.stg_template_path.empty()) {
                protectedInputs.push_back(req.stg_template_path);
            }
            // Never replace an artifact this batch already published, even with allow_overwrite (identity-checked).
            protectedInputs.insert(protectedInputs.end(), publishedEarlierInBatch.begin(), publishedEarlierInBatch.end());

            std::string pubErr;
            std::vector<std::string> postCommitWarnings;
            conv_detail::PublishOutcome pubOutcome;
            if (!conv_detail::publishFilesTransactional(txFiles, req.allow_overwrite, pubErr, protectedInputs, run_hooks_, &postCommitWarnings, &pubOutcome)) {
                out.ok = false;
                out.status = ExportStatus::Rejected;
                out.error = pubErr.empty() ? "Transactional native .stg publish failed" : pubErr;
                // Retained backups/temps make the outcome uncertain: never report it as a clean NOT_PUBLISHED.
                out.rollback_incomplete = pubOutcome.rollbackIncomplete;
                out.retained_recovery_paths = pubOutcome.retainedRecoveryPaths;
                out.epistemic_label = out.rollback_incomplete ? kNativeLabelRollbackIncomplete : kNativeLabelRejected;
                out.stg_path.clear();
                out.diagnostic_midi_path.clear();
                out.resource_manifest_path.clear();
                out.diagnostic_ok = false;
                out.diagnostic_error = out.error;
                out.summary_text = nsumHead() + nsum.str() + "\n**Status:** " +
                                   (out.rollback_incomplete ? "FAILED / ROLLBACK_INCOMPLETE" : "REJECTED") + " — " + out.error + "\n";
                out.manifest.ok = false;
                out.manifest.error = out.error;
                return out;
            }
            for (const auto& w : postCommitWarnings) {
                out.warnings.push_back(w);
            }

            out.stg_path = stgTarget;
            out.diagnostic_midi_path = plannedDiagMidPath;
            out.resource_manifest_path = plannedResManPath;
            out.diagnostic_ok = true;
            out.diagnostic_error.clear();
            out.status = ExportStatus::Success;
            out.summary_text = finalSummaryText;
            out.mode_comp_text = out.summary_text;
            out.track_text = out.resource_manifest_text;
            out.edit_sheet_text = mapped.report.style_edit_sheet_md;
            out.manifest.ok = true;
            out.manifest.elements_exported = static_cast<uint32_t>(bridgeRes.summary.activeElementCount);
            out.ok = true;
            return out;
        }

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
        const auto midTarget = !req.explicit_output_path.empty()
                                   ? req.explicit_output_path
                                   : conv_detail::deriveOutputMidPath(inputPath, destDir);
        const auto midParent = midTarget.parent_path();
        if (!midParent.empty()) {
            std::filesystem::create_directories(midParent, ec);
        }
        out.mid_path = midTarget;
        std::string pubErr;
        if (ec || conv_detail::samePath(out.mid_path, inputPath) ||
            !conv_detail::publishSmfFileAtomic(out.mid_path, written.bytes, req.allow_overwrite, pubErr)) {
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
                snap_.summary_report_text = !res.summary_text.empty()
                                                ? res.summary_text
                                                : ("Conversion failed: " + res.error + "\n");
                snap_.track_inspection_text = res.track_text;
                snap_.mode_comparison_text = res.mode_comp_text;
                snap_.style_edit_sheet_text = res.edit_sheet_text;
                snap_.output_format = req.output_format;
                snap_.output_mid_path = res.mid_path;
                snap_.output_stg_path = res.stg_path;
                snap_.diagnostic_midi_path = res.diagnostic_midi_path;
                snap_.resource_manifest_path = res.resource_manifest_path;
                const bool isNative = req.output_format == ExportOutputFormat::NativePa5xStg;
                const char* nativeLabel = res.cancelled ? kNativeLabelCancelled
                                          : res.ok ? media::panative::kBridgeEpistemicLabel
                                          : res.rollback_incomplete ? kNativeLabelRollbackIncomplete
                                                                    : kNativeLabelRejected;
                snap_.epistemic_label = isNative ? std::string(nativeLabel) : res.epistemic_label;
                snap_.rollback_incomplete = res.rollback_incomplete;
                snap_.rollback_retained_paths = res.retained_recovery_paths;
                snap_.native_sound_write_hold_active = res.native_sound_write_hold_active;
                snap_.unresolved_blockers = res.unresolved_blockers;
                snap_.resource_manifest_json = res.resource_manifest_json;
                snap_.resource_manifest_text = res.resource_manifest_text;
                snap_.factory_catalog_tracks = res.factory_catalog_tracks;
                snap_.gm2_fallback_tracks = res.gm2_fallback_tracks;
                snap_.blocked_user_bank_tracks = res.blocked_user_bank_tracks;
                snap_.invalid_sound_tracks = res.invalid_sound_tracks;
                snap_.nf06_executed = res.nf06_executed;
                snap_.template_compatibility_audited = res.template_compatibility_audited;
                snap_.template_compatibility_ok = res.template_compatibility_ok;
                snap_.template_compatibility_summary = res.template_compatibility_summary;
                snap_.template_compatibility_json = res.template_compatibility_json;
                snap_.template_blocked_families = res.template_blocked_families;
                snap_.template_blocking_reasons = res.template_blocking_reasons;
                if (req.output_format == ExportOutputFormat::NativePa5xStg) {
                    snap_.hardware_verified = false;
                    snap_.l3_status = media::panative::kBridgeL3Status;
                    snap_.status_banner =
                        std::string(nativeLabel) + " | hardwareVerified=false | l3Status=NOT_TESTED | NATIVE_SOUND_WRITE_HOLD=ACTIVE";
                }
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
        // Uncached, error-checked stat of every entry: any entry-level error (e.g. a listable but non-searchable
        // folder) is returned so discovery refuses instead of silently skipping the entry.
        std::vector<std::filesystem::path> pending{req.source_path};
        auto scanEntry = [&](const std::filesystem::directory_entry& de) -> std::string {
            std::error_code eec;
            const auto lst = std::filesystem::symlink_status(de.path(), eec);
            if (eec) return de.path().string() + ": " + eec.message();
            if (std::filesystem::is_symlink(lst)) return {};   // symlinks are never followed (as before)
            if (std::filesystem::is_directory(lst)) {
                if (!req.flat_batch) pending.push_back(de.path());
                return {};
            }
            const auto st = std::filesystem::status(de.path(), eec);
            if (eec) return de.path().string() + ": " + eec.message();
            if (!std::filesystem::is_regular_file(st)) return {};
            const auto rel = std::filesystem::relative(de.path(), req.source_path, eec);
            if (eec) return de.path().string() + ": " + eec.message();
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
            return {};
        };
        // Any batch refusal before conversion: zero files written, honest native label.
        auto finishRefused = [&](const std::string& stage, const std::string& error) {
            {
                std::lock_guard<std::mutex> lk(mu_);
                snap_.running = false;
                snap_.finished = true;
                snap_.ok = false;
                snap_.status = ExportStatus::Rejected;
                snap_.stage_text = stage;
                snap_.error = error;
                snap_.batch_skipped_unsupported = static_cast<uint32_t>(unsupported.size());
                snap_.summary_report_text = error + "\n";
                setNativeBatchLabelLocked(req, 0u, false, false);
            }
            running_.store(false, std::memory_order_release);
            notifyUpdate(cb);
        };
        // Explicit error-checked traversal: an unreadable folder makes discovery incomplete, which refuses the batch
        // instead of silently converting a subset. Directory symlinks are not followed (as before).
        std::string discoveryErr;
        while (!pending.empty() && discoveryErr.empty()) {
            const auto dir = pending.back();
            pending.pop_back();
            std::error_code dec;
            std::filesystem::directory_iterator it(dir, dec);
            for (const std::filesystem::directory_iterator end; !dec && it != end; it.increment(dec)) {
                discoveryErr = scanEntry(*it);
                if (!discoveryErr.empty()) break;
            }
            if (dec && discoveryErr.empty()) discoveryErr = dir.string() + ": " + dec.message();
        }
        if (!discoveryErr.empty()) {
            finishRefused("Refused: incomplete folder scan",
                          "Refused: source folder discovery incomplete (" + discoveryErr + "); zero files written");
            return;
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
                setNativeBatchLabelLocked(req, 0u, false, false);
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
                setNativeBatchLabelLocked(req, 0u, false, false);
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

        // Standard Export: every source maps to `<stem>.mid` (or `<stem>.stg`) in ONE flat folder, so two sources with the same
        // output stem cannot both be published. Fail closed before converting anything.
        const bool batchNativeStg = (req.output_format == ExportOutputFormat::NativePa5xStg);
        {
            std::map<std::string, std::string> seen;
            for (const auto& [relStr, fullPath] : discovered) {
                std::string key = (batchNativeStg
                                       ? conv_detail::deriveOutputStgPath(fullPath, {})
                                       : conv_detail::deriveOutputMidPath(fullPath, {}))
                                      .string();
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
                        setNativeBatchLabelLocked(req, 0u, false, false);
                    }
                    running_.store(false, std::memory_order_release);
                    notifyUpdate(cb);
                    return;
                }
            }
            // The ASCII fold above misses non-ASCII case and Unicode-normalization aliases: ask the destination volume.
            std::vector<std::filesystem::path> leaves;
            for (const auto& entry : discovered) {
                leaves.push_back(batchNativeStg ? conv_detail::deriveOutputStgPath(entry.second, {})
                                                : conv_detail::deriveOutputMidPath(entry.second, {}));
            }
            std::string aliasErr;
            if (!conv_detail::probeDestinationNameAliases(req.output_dir, leaves, aliasErr)) {
                finishRefused("Refused: duplicate output names", aliasErr);
                return;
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
        if (batchNativeStg) {
            batch.output_format = "NATIVE_PA5X_STG_REQUESTED";   // final value is set from the outcome after the loop
        } else if (!targetNotice.empty()) {
            batch.output_format = "TARGET_CAPABILITY_PLAN_ONLY — PA5X_SMF0_FORMAT_EXPORTED";
        }

        std::set<std::string> usedStems;
        std::vector<std::filesystem::path> publishedInBatch;   // every file this batch has published so far
        std::vector<NativeBatchItemEvidence> batchEvidence;   // parallel to batch.items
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

            const auto itemOut = batchNativeStg
                                     ? conv_detail::deriveOutputStgPath(fullPath, req.output_dir)
                                     : conv_detail::deriveOutputMidPath(fullPath, req.output_dir);
            // The primary output keeps the source name verbatim; it only has to be one safe directory entry.
            if (!conv_detail::isSafeOutputLeaf(conv_detail::pathStr(itemOut.filename()))) {
                BatchItemSummary item{};
                item.input_relative_path = relStr;
                item.ok = false;
                item.error = "Rejected unsafe output file name";
                ++batch.failed;
                batch.items.push_back(std::move(item));
                batchEvidence.emplace_back();
                continue;
            }
            // Restricted ASCII sanitization applies only to diagnostic subfolder names.
            std::string uniqueStem;
            std::filesystem::path itemDiagDir;
            if (req.diagnostic_export) {
                std::string stem;
                if (!conv_detail::sanitizeStem(std::filesystem::path(relStr), stem)) stem = "item_" + std::to_string(i + 1u);
                uniqueStem = stem;
                // Reserved by ASCII-lowercased key: case-insensitive volumes must never merge two items' folders.
                for (int suf = 2; !usedStems.insert(conv_detail::toLowerAscii(uniqueStem)).second; ++suf) {
                    uniqueStem = stem + "_" + std::to_string(suf);
                }
                itemDiagDir = req.diagnostic_dir / uniqueStem;
            }
            if (!req.allow_overwrite && std::filesystem::exists(itemOut, ec)) {
                BatchItemSummary item{};
                item.input_relative_path = relStr;
                item.output_subdir = itemOut.filename().string();
                item.ok = false;
                item.error = "Refused to overwrite existing " + itemOut.filename().string();
                ++batch.failed;
                batch.items.push_back(std::move(item));
                batchEvidence.emplace_back();
                continue;
            }

            // Same-batch identity guard (all formats): refuse an item whose output resolves to a file published
            // earlier in this batch (e.g. a Windows 8.3 short-name alias), even with allow_overwrite.
            bool hitsEarlier = false;
            for (const auto& prev : publishedInBatch) hitsEarlier = hitsEarlier || conv_detail::samePath(itemOut, prev);
            if (hitsEarlier) {
                BatchItemSummary item{};
                item.input_relative_path = relStr;
                item.output_subdir = itemOut.filename().string();
                item.ok = false;
                item.error = "Refused: " + itemOut.filename().string() + " would overwrite an output published earlier in this batch";
                ++batch.failed;
                batch.items.push_back(std::move(item));
                batchEvidence.emplace_back();
                continue;
            }
            const auto res = executeOne(fullPath, req.output_dir, itemDiagDir, req, false, cb, publishedInBatch);
            for (const auto* pp : {&res.stg_path, &res.mid_path, &res.diagnostic_midi_path, &res.resource_manifest_path}) {
                if (res.ok && !pp->empty()) publishedInBatch.push_back(*pp);
            }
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
            item.output_subdir = itemOut.filename().string();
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
                if (req.diagnostic_export) {
                    item.manifest_relative_path = uniqueStem + (batchNativeStg ? "/resource_manifest.json" : "/manifest.json");
                }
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
            batchEvidence.push_back({res.nf06_executed, res.native_error_code, res.rollback_incomplete,
                                     res.retained_recovery_paths});
        }

        bool anyNf06 = false, anyRollbackIncomplete = false;
        std::vector<std::string> retainedPaths;
        for (const auto& ev : batchEvidence) {
            anyNf06 = anyNf06 || ev.nf06_executed;
            anyRollbackIncomplete = anyRollbackIncomplete || ev.rollback_incomplete;
            retainedPaths.insert(retainedPaths.end(), ev.retained_recovery_paths.begin(), ev.retained_recovery_paths.end());
        }
        const bool wasCancelled = (cancelledRemaining > 0u) || cancelled();
        if (batchNativeStg) {
            batch.output_format = anyRollbackIncomplete && (wasCancelled || batch.succeeded == 0u)
                                      ? "NATIVE_PA5X_STG_FAILED_ROLLBACK_INCOMPLETE"
                                  : wasCancelled           ? "NATIVE_PA5X_STG_CANCELLED"
                                  : batch.succeeded > 0u   ? "NATIVE_PA5X_STG_STRUCTURALLY_VALID_UNVERIFIED_ON_PA5X"
                                  : anyRollbackIncomplete  ? "NATIVE_PA5X_STG_FAILED_ROLLBACK_INCOMPLETE"
                                                           : "NATIVE_PA5X_STG_REJECTED_NOT_PUBLISHED";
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
            snap_.batch_items = batch.items;
            snap_.batch_item_evidence = batchEvidence;
            snap_.nf06_executed = anyNf06;
            snap_.rollback_incomplete = anyRollbackIncomplete;
            snap_.rollback_retained_paths = retainedPaths;
            setNativeBatchLabelLocked(req, batch.succeeded, wasCancelled, anyRollbackIncomplete);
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

    conv_detail::TransactionalPublishHooks publish_hooks_;   // fault injection for tests only; empty in production (guarded by mu_)
    conv_detail::TransactionalPublishHooks run_hooks_;       // per-run copy; written under mu_ in start() before the worker exists
    mutable std::mutex mu_;
    StyleConvertSnapshot snap_;
    std::atomic<bool> running_{false};
    std::atomic<bool> cancel_requested_{false};
    std::thread worker_;
};

} // namespace ai_arranger::ui::studio

#endif // AI_ARRANGER_UI_STUDIO_STYLE_CONVERTER_CONTROLLER_H
