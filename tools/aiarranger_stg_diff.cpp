// Mission NF-12A Stream 2: Controlled Pa5X .stg Differential Reference Analyzer CLI.
//
// Strictly read-only on input .stg files, zero hardware communication, NATIVE_SOUND_WRITE_HOLD=ACTIVE,
// honest epistemic separation (CONFIRMED_OBSERVATION vs ENGINEERING_HYPOTHESIS), zero local path leaks
// in saved reports, dirfd O_NOFOLLOW ancestor/target symlink rejection, (st_dev, st_ino) input-aliasing
// protection, and durable fsync-backed exclusive transactional atomic publication.

#include "media/panative/panative_reader.h"
#include "media/panative/root_tree.h"
#include "media/panative/stg_differential_analyzer.h"

#include <filesystem>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <string_view>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <stdio.h> // renameatx_np, RENAME_EXCL
#endif
#endif

namespace fs = std::filesystem;
using namespace ai_arranger::media::panative;

namespace {

#ifndef _WIN32

std::atomic<uint64_t>& stagingCounter() noexcept {
    static std::atomic<uint64_t> c{0};
    return c;
}

long currentPid() noexcept {
    return static_cast<long>(::getpid());
}

std::string makeUniqueSiblingName(const std::string& destFileName, std::string_view tag) {
    const uint64_t seq = stagingCounter().fetch_add(1u, std::memory_order_relaxed);
    const auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
    const long pid = currentPid();
    return "." + destFileName + "." + std::string(tag) + "." +
           std::to_string(pid) + "." + std::to_string(seq) + "." + std::to_string(ts);
}

struct ScopedFd {
    int fd = -1;
    ScopedFd() = default;
    explicit ScopedFd(int f) noexcept : fd(f) {}
    ~ScopedFd() { reset(); }
    ScopedFd(const ScopedFd&) = delete;
    ScopedFd& operator=(const ScopedFd&) = delete;
    ScopedFd(ScopedFd&& other) noexcept : fd(other.fd) { other.fd = -1; }
    ScopedFd& operator=(ScopedFd&& other) noexcept {
        if (this != &other) {
            reset();
            fd = other.fd;
            other.fd = -1;
        }
        return *this;
    }
    int get() const noexcept { return fd; }
    bool valid() const noexcept { return fd >= 0; }
    void reset(int newFd = -1) noexcept {
        if (fd >= 0) {
            (void)::close(fd);
        }
        fd = newFd;
    }
    int release() noexcept {
        const int f = fd;
        fd = -1;
        return f;
    }
};

struct FileIdentity {
    bool valid = false;
    dev_t dev = 0;
    ino_t ino = 0;

    bool matches(const FileIdentity& other) const noexcept {
        return valid && other.valid && dev == other.dev && ino == other.ino;
    }
};

bool fsyncFdChecked(int fd, std::string& err, const char* what) {
    while (::fsync(fd) != 0) {
        if (errno == EINTR) {
            continue;
        }
        err = std::string("fsync failed on ") + what + ": " + std::string(std::strerror(errno));
        return false;
    }
    return true;
}

// Read-only input file open without following final symlink, capturing exact (st_dev, st_ino).
bool readInputFileNoFollow(const fs::path& path, std::string& outBytes, FileIdentity& outId, std::string& err) {
    outBytes.clear();
    outId = {};
    int flags = O_RDONLY | O_NOFOLLOW;
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    const int rawFd = ::open(path.c_str(), flags);
    if (rawFd < 0) {
        if (errno == ELOOP) {
            err = "refused to follow symbolic link input";
        } else {
            err = "cannot open input: " + std::string(std::strerror(errno));
        }
        return false;
    }
    ScopedFd fd(rawFd);

    struct stat st {};
    if (::fstat(fd.get(), &st) != 0) {
        err = "cannot stat input: " + std::string(std::strerror(errno));
        return false;
    }
    if (!S_ISREG(st.st_mode)) {
        err = "input is not a regular file";
        return false;
    }
    if (st.st_size < 0 || static_cast<uint64_t>(st.st_size) > kMaxFileBytes) {
        err = "file larger than the reader's limit";
        return false;
    }
    outId = {true, st.st_dev, st.st_ino};

    const size_t total = static_cast<size_t>(st.st_size);
    outBytes.resize(total);
    size_t offset = 0;
    while (offset < total) {
        const ssize_t n = ::read(fd.get(), outBytes.data() + offset, total - offset);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            err = "cannot read input: " + std::string(std::strerror(errno));
            outBytes.clear();
            return false;
        }
        if (n == 0) {
            err = "unexpected EOF while reading input";
            outBytes.clear();
            return false;
        }
        offset += static_cast<size_t>(n);
    }
    return true;
}

// Step-by-step openat(..., O_NOFOLLOW | O_DIRECTORY) traversal from "/" or ".",
// rejecting ANY symbolic link ancestor along the destination path.
bool openParentDirNoFollow(
    const fs::path& dest,
    ScopedFd& outDirFd,
    FileIdentity& outDirId,
    std::string& outFileName,
    std::string& err) {
    outDirFd.reset();
    outDirId = {};
    outFileName.clear();

    const std::string rawStr = dest.string();
    if (rawStr.empty() || rawStr.back() == '/') {
        err = "Invalid output path: missing filename";
        return false;
    }
    outFileName = dest.filename().string();
    if (outFileName.empty() || outFileName == "." || outFileName == "..") {
        err = "Invalid output filename";
        return false;
    }

    int dirFlags = O_RDONLY | O_DIRECTORY;
#ifdef O_CLOEXEC
    dirFlags |= O_CLOEXEC;
#endif
    const char* startRoot = dest.is_absolute() ? "/" : ".";
    ScopedFd cur(::open(startRoot, dirFlags));
    if (!cur.valid()) {
        err = "Cannot open base directory for output: " + std::string(std::strerror(errno));
        return false;
    }

    const fs::path parent = dest.parent_path();
    for (const auto& comp : parent) {
        const std::string seg = comp.string();
        if (seg.empty() || seg == "/" || seg == ".") {
            continue;
        }
        const int nextFd = ::openat(cur.get(), seg.c_str(), dirFlags | O_NOFOLLOW);
        if (nextFd < 0) {
            if (errno == ELOOP || errno == ENOTDIR) {
                err = "Refused: output destination contains a symbolic link or non-directory ancestor (" +
                      sanitizeReportLabel(seg, "ancestor") + ")";
            } else {
                err = "Cannot traverse output parent directory (" + sanitizeReportLabel(seg, "ancestor") +
                      "): " + std::string(std::strerror(errno));
            }
            return false;
        }
        cur.reset(nextFd);
    }

    struct stat dirSt {};
    if (::fstat(cur.get(), &dirSt) != 0 || !S_ISDIR(dirSt.st_mode)) {
        err = "Output parent handle is not a valid directory";
        return false;
    }
    outDirId = {true, dirSt.st_dev, dirSt.st_ino};
    outDirFd = std::move(cur);
    return true;
}

bool writeExclusiveStagingAt(
    int dirFd,
    const std::string& destFileName,
    const std::string& content,
    std::string& outStageName,
    std::string& err) {
    outStageName.clear();
    constexpr int kMaxAttempts = 64;
    int rawFd = -1;
    std::string candidate;
    int lastErrno = 0;

    int flags = O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW;
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
        candidate = makeUniqueSiblingName(destFileName, "tmp");
        rawFd = ::openat(dirFd, candidate.c_str(), flags, static_cast<mode_t>(0600));
        if (rawFd >= 0) {
            break;
        }
        lastErrno = errno;
        if (lastErrno == EEXIST || lastErrno == ELOOP) {
            continue;
        }
        err = "Cannot create exclusive staging file next to " + destFileName + ": " +
              std::string(std::strerror(lastErrno));
        return false;
    }
    if (rawFd < 0) {
        err = "Exhausted unique staging file attempts next to " + destFileName + ": " +
              std::string(std::strerror(lastErrno));
        return false;
    }

    outStageName = candidate;
    auto failAfterCreate = [&](std::string baseErr) -> bool {
        err = std::move(baseErr);
        if (::unlinkat(dirFd, candidate.c_str(), 0) != 0 && errno != ENOENT) {
            err += " [ROLLBACK_INCOMPLETE: temporary staging file could not be unlinked]";
        } else {
            outStageName.clear();
        }
        return false;
    };

    const auto* data = reinterpret_cast<const uint8_t*>(content.data());
    const size_t size = content.size();
    size_t written = 0;
    while (written < size) {
        const ssize_t n = ::write(rawFd, data + written, size - written);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            const int werr = errno;
            (void)::close(rawFd);
            return failAfterCreate("Failed writing staging file: " + std::string(std::strerror(werr)));
        }
        if (n == 0) {
            (void)::close(rawFd);
            return failAfterCreate("Unexpected zero-byte write while staging output");
        }
        written += static_cast<size_t>(n);
    }

    // P1 #5: Durable fsync on staged file BEFORE close().
    std::string syncErr;
    if (!fsyncFdChecked(rawFd, syncErr, "staged output file")) {
        (void)::close(rawFd);
        return failAfterCreate(syncErr);
    }

    if (::close(rawFd) != 0) {
        const int cerr = errno;
        return failAfterCreate("Failed closing staging file: " + std::string(std::strerror(cerr)));
    }
    return true;
}

bool unlinkAtChecked(int dirFd, const std::string& name, std::string& err) {
    if (::unlinkat(dirFd, name.c_str(), 0) == 0 || errno == ENOENT) {
        return true;
    }
    err = "unlinkat failed for " + name + ": " + std::string(std::strerror(errno));
    return false;
}

// P1 #2: True zero-ENOENT in-place backup creation.
// Keeps the live destination untouched while creating an exclusive backup via linkat()
// (or, if hard links are unsupported, copying from openat(O_RDONLY|O_NOFOLLOW) into an
// exclusive backup file + fsync + (st_dev, st_ino) invariance verification).
bool createBackupInPlaceAt(
    int dirFd,
    const std::string& destFileName,
    const FileIdentity& expectedDestId,
    const std::vector<FileIdentity>& protectedInputIds,
    std::string& outBakName,
    std::string& err) {
    outBakName.clear();
    constexpr int kMaxAttempts = 64;

    bool useCopyFallback = false;
    for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
        const std::string bak = makeUniqueSiblingName(destFileName, "bak");
        if (::linkat(dirFd, destFileName.c_str(), dirFd, bak.c_str(), 0) == 0) {
            // P2 #7: Verify the hard-linked backup is a regular file with the exact expected (st_dev, st_ino).
            struct stat bakSt {};
            if (::fstatat(dirFd, bak.c_str(), &bakSt, AT_SYMLINK_NOFOLLOW) != 0 ||
                !S_ISREG(bakSt.st_mode) ||
                !FileIdentity{true, bakSt.st_dev, bakSt.st_ino}.matches(expectedDestId)) {
                err = "Refused: hard-link backup identity mismatch for " + destFileName +
                      " (destination changed concurrently)";
                std::string ulErr;
                if (!unlinkAtChecked(dirFd, bak, ulErr)) {
                    err += " [CLEANUP_INCOMPLETE: " + ulErr + "]";
                }
                return false;
            }
            std::string syncErr;
            if (!fsyncFdChecked(dirFd, syncErr, "destination directory after backup link")) {
                std::string ulErr;
                if (!unlinkAtChecked(dirFd, bak, ulErr)) {
                    err = syncErr + " [CLEANUP_INCOMPLETE: " + ulErr + "]";
                } else {
                    err = syncErr;
                }
                return false;
            }
            outBakName = bak;
            return true;
        }
        const int linkErr = errno;
        if (linkErr == EEXIST) {
            continue;
        }
        if (linkErr == EXDEV || linkErr == EPERM || linkErr == ENOTSUP
#ifdef EOPNOTSUPP
            || linkErr == EOPNOTSUPP
#endif
        ) {
            useCopyFallback = true;
            break;
        }
        err = "Cannot create in-place backup link for " + destFileName + ": " + std::string(std::strerror(linkErr));
        return false;
    }

    if (!useCopyFallback) {
        err = "Exhausted unique backup link attempts for " + destFileName;
        return false;
    }

    // Filesystem lacks hard-link support: stream-copy live destination into an exclusive backup file
    // while keeping the live destination untouched, verifying (st_dev, st_ino) stays invariant.
    int rdFlags = O_RDONLY | O_NOFOLLOW;
#ifdef O_CLOEXEC
    rdFlags |= O_CLOEXEC;
#endif
    ScopedFd srcFd(::openat(dirFd, destFileName.c_str(), rdFlags));
    if (!srcFd.valid()) {
        err = "Cannot open existing target for backup copy (" + destFileName + "): " + std::string(std::strerror(errno));
        return false;
    }
    struct stat srcSt {};
    if (::fstat(srcFd.get(), &srcSt) != 0 || !S_ISREG(srcSt.st_mode)) {
        err = "Existing target is not a regular file for backup copy: " + destFileName;
        return false;
    }
    const FileIdentity srcId{true, srcSt.st_dev, srcSt.st_ino};
    if (!srcId.matches(expectedDestId)) {
        err = "Refused: existing target identity changed before backup copy (" + destFileName + ")";
        return false;
    }
    for (const auto& prot : protectedInputIds) {
        if (srcId.matches(prot)) {
            err = "Refused: existing target aliases protected input (" + destFileName + ")";
            return false;
        }
    }

    int wrFlags = O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW;
#ifdef O_CLOEXEC
    wrFlags |= O_CLOEXEC;
#endif
    std::string bak;
    int rawBakFd = -1;
    int lastErrno = 0;
    for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
        bak = makeUniqueSiblingName(destFileName, "bak");
        rawBakFd = ::openat(dirFd, bak.c_str(), wrFlags, static_cast<mode_t>(0600));
        if (rawBakFd >= 0) {
            break;
        }
        lastErrno = errno;
        if (lastErrno == EEXIST || lastErrno == ELOOP) {
            continue;
        }
        err = "Cannot create exclusive backup copy for " + destFileName + ": " + std::string(std::strerror(lastErrno));
        return false;
    }
    if (rawBakFd < 0) {
        err = "Exhausted exclusive backup copy attempts for " + destFileName + ": " + std::string(std::strerror(lastErrno));
        return false;
    }

    auto failBackupCopy = [&](std::string cause) -> bool {
        err = std::move(cause);
        std::string ulErr;
        if (!unlinkAtChecked(dirFd, bak, ulErr)) {
            err += " [CLEANUP_INCOMPLETE: " + ulErr + "]";
        }
        return false;
    };

    uint8_t buf[16384];
    while (true) {
        const ssize_t r = ::read(srcFd.get(), buf, sizeof(buf));
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            const int rerr = errno;
            (void)::close(rawBakFd);
            return failBackupCopy("Read failed during backup copy: " + std::string(std::strerror(rerr)));
        }
        if (r == 0) {
            break;
        }
        size_t off = 0;
        const size_t total = static_cast<size_t>(r);
        while (off < total) {
            const ssize_t w = ::write(rawBakFd, buf + off, total - off);
            if (w < 0) {
                if (errno == EINTR) {
                    continue;
                }
                const int werr = errno;
                (void)::close(rawBakFd);
                return failBackupCopy("Write failed during backup copy: " + std::string(std::strerror(werr)));
            }
            if (w == 0) {
                (void)::close(rawBakFd);
                return failBackupCopy("Zero-byte write during backup copy");
            }
            off += static_cast<size_t>(w);
        }
    }

    // P2 #1: Preserve exact permissions and timestamps on the fallback copy backup BEFORE
    // publishing any file, failing closed if metadata cannot be faithfully reproduced.
    const mode_t origMode = srcSt.st_mode & static_cast<mode_t>(07777);
    if (::fchmod(rawBakFd, origMode) != 0) {
        const int cherr = errno;
        (void)::close(rawBakFd);
        return failBackupCopy("Failed preserving backup permissions (fchmod): " + std::string(std::strerror(cherr)));
    }
    struct stat bakSt {};
    if (::fstat(rawBakFd, &bakSt) != 0 || (bakSt.st_mode & static_cast<mode_t>(07777)) != origMode) {
        (void)::close(rawBakFd);
        return failBackupCopy("Refused: backup copy permissions could not be verified before publication (" +
                              destFileName + ")");
    }
    struct timespec origTimes[2] {};
#ifdef __APPLE__
    origTimes[0] = srcSt.st_atimespec;
    origTimes[1] = srcSt.st_mtimespec;
#else
    origTimes[0] = srcSt.st_atim;
    origTimes[1] = srcSt.st_mtim;
#endif
    if (::futimens(rawBakFd, origTimes) != 0) {
        const int uterr = errno;
        (void)::close(rawBakFd);
        return failBackupCopy("Failed preserving backup timestamps (futimens): " + std::string(std::strerror(uterr)));
    }

    std::string syncErr;
    if (!fsyncFdChecked(rawBakFd, syncErr, "backup copy file")) {
        (void)::close(rawBakFd);
        return failBackupCopy(syncErr);
    }
    if (::close(rawBakFd) != 0) {
        const int cerr = errno;
        return failBackupCopy("Close failed on backup copy: " + std::string(std::strerror(cerr)));
    }
    srcFd.reset();

    // Verify live destination was not swapped (nor had mode changed) during backup copy.
    struct stat afterSt {};
    if (::fstatat(dirFd, destFileName.c_str(), &afterSt, AT_SYMLINK_NOFOLLOW) != 0 ||
        !S_ISREG(afterSt.st_mode) ||
        !FileIdentity{true, afterSt.st_dev, afterSt.st_ino}.matches(expectedDestId) ||
        (afterSt.st_mode & static_cast<mode_t>(07777)) != origMode) {
        return failBackupCopy("Refused: destination target changed during backup copy (" + destFileName + ")");
    }
    if (!fsyncFdChecked(dirFd, syncErr, "destination directory after backup copy")) {
        return failBackupCopy(syncErr);
    }

    outBakName = bak;
    return true;
}

bool publishStagedAt(
    int dirFd,
    const std::string& stageName,
    const std::string& destFileName,
    bool allowOverwrite,
    std::string& err,
    bool& destPublished,
    bool& stageConsumed) {
    destPublished = false;
    stageConsumed = false;
    if (allowOverwrite) {
        // Atomic replacement of live target with zero ENOENT window.
        if (::renameat(dirFd, stageName.c_str(), dirFd, destFileName.c_str()) != 0) {
            err = "Cannot publish output file " + destFileName + ": " + std::string(std::strerror(errno));
            return false;
        }
        destPublished = true;
        stageConsumed = true;
        return true;
    }

#ifdef __APPLE__
    if (::renameatx_np(dirFd, stageName.c_str(), dirFd, destFileName.c_str(), RENAME_EXCL) == 0) {
        destPublished = true;
        stageConsumed = true;
        return true;
    }
    if (errno == EEXIST) {
        err = "Refused to overwrite existing " + destFileName + " (pass --overwrite to replace)";
        return false;
    }
#endif
    if (::linkat(dirFd, stageName.c_str(), dirFd, destFileName.c_str(), 0) != 0) {
        if (errno == EEXIST) {
            err = "Refused to overwrite existing " + destFileName + " (pass --overwrite to replace)";
        } else {
            err = "Cannot publish without overwriting " + destFileName + ": " + std::string(std::strerror(errno));
        }
        return false;
    }
    // P1 #3: Destination is already published once linkat succeeds; track independently from stageConsumed
    // so rollback removes BOTH the newly published destination AND attempts stage cleanup if unlinkat fails.
    destPublished = true;
    std::string ulErr;
    if (!unlinkAtChecked(dirFd, stageName, ulErr)) {
        err = "Published " + destFileName + " but staged cleanup failed: " + ulErr;
        return false;
    }
    stageConsumed = true;
    return true;
}

struct PendingOutput {
    fs::path dest;
    std::string content;
    ScopedFd dirFd;
    FileIdentity dirId;
    std::string fileName;
    std::string stageName;
    std::string backupName;
    bool published = false;
};

bool publishOutputsTransactional(
    std::vector<PendingOutput>& outputs,
    const std::vector<FileIdentity>& protectedInputIds,
    bool allowOverwrite,
    std::string& err) {
    if (outputs.empty()) {
        return true;
    }

    // Phase 1: open every parent dirfd strictly with O_NOFOLLOW, verify no symlink targets or
    // input (st_dev, st_ino) aliases, and durably stage+fsync every output before touching destinations.
    std::vector<FileIdentity> existingDestIds;
    for (size_t i = 0; i < outputs.size(); ++i) {
        auto& o = outputs[i];
        if (!openParentDirNoFollow(o.dest, o.dirFd, o.dirId, o.fileName, err)) {
            return false;
        }
        for (size_t j = 0; j < i; ++j) {
            if (o.dirId.matches(outputs[j].dirId) && o.fileName == outputs[j].fileName) {
                err = "Duplicate output target path: " + o.fileName;
                return false;
            }
        }
        struct stat dstSt {};
        if (::fstatat(o.dirFd.get(), o.fileName.c_str(), &dstSt, AT_SYMLINK_NOFOLLOW) == 0) {
            if (S_ISLNK(dstSt.st_mode)) {
                err = "Refused: output target is a symbolic link (" + o.fileName + ")";
                return false;
            }
            if (S_ISDIR(dstSt.st_mode)) {
                err = "Refused: output target is a directory (" + o.fileName + ")";
                return false;
            }
            if (!S_ISREG(dstSt.st_mode)) {
                err = "Refused: output target is not a regular file (" + o.fileName + ")";
                return false;
            }
            const FileIdentity dstId{true, dstSt.st_dev, dstSt.st_ino};
            for (const auto& prot : protectedInputIds) {
                if (dstId.matches(prot)) {
                    err = "Refused: output target aliases a protected input file (same device/inode): " + o.fileName;
                    return false;
                }
            }
            for (const auto& prevId : existingDestIds) {
                if (dstId.matches(prevId)) {
                    err = "Refused: output targets alias the same existing file (same device/inode): " + o.fileName;
                    return false;
                }
            }
            existingDestIds.push_back(dstId);
            if (!allowOverwrite) {
                err = "Refused to overwrite existing " + o.fileName + " (pass --overwrite to replace)";
                return false;
            }
        } else if (errno != ENOENT) {
            err = "Cannot inspect output target " + o.fileName + ": " + std::string(std::strerror(errno));
            return false;
        }
    }

    auto cleanupStaged = [&](std::string& cleanupIssues) {
        for (auto& o : outputs) {
            if (!o.stageName.empty() && o.dirFd.valid()) {
                std::string ulErr;
                if (unlinkAtChecked(o.dirFd.get(), o.stageName, ulErr)) {
                    o.stageName.clear();
                } else {
                    if (!cleanupIssues.empty()) {
                        cleanupIssues += "; ";
                    }
                    cleanupIssues += ulErr;
                }
            }
        }
    };

    for (auto& o : outputs) {
        if (!writeExclusiveStagingAt(o.dirFd.get(), o.fileName, o.content, o.stageName, err)) {
            std::string cleanupIssues;
            cleanupStaged(cleanupIssues);
            if (!cleanupIssues.empty()) {
                err += " [CLEANUP_INCOMPLETE: " + cleanupIssues + "]";
            }
            return false;
        }
    }

    // Phase 2: commit relative to held dirfd + durable fsync(dirfd), with zero-ENOENT atomic
    // in-place backup & checked rollback on any error.
    auto rollback = [&](const std::string& cause) -> bool {
        std::string rbIssues;
        for (auto it = outputs.rbegin(); it != outputs.rend(); ++it) {
            if (!it->dirFd.valid()) {
                continue;
            }
            if (!it->stageName.empty()) {
                std::string ulErr;
                if (unlinkAtChecked(it->dirFd.get(), it->stageName, ulErr)) {
                    it->stageName.clear();
                } else {
                    if (!rbIssues.empty()) {
                        rbIssues += "; ";
                    }
                    rbIssues += ulErr;
                }
            }
            if (!it->backupName.empty()) {
                if (it->published) {
                    // Atomically restore original file over published target (zero ENOENT window).
                    if (::renameat(it->dirFd.get(), it->backupName.c_str(), it->dirFd.get(), it->fileName.c_str()) != 0) {
                        if (!rbIssues.empty()) {
                            rbIssues += "; ";
                        }
                        rbIssues += "restore " + it->fileName + " failed (" + std::string(std::strerror(errno)) + ")";
                    } else {
                        it->backupName.clear();
                        std::string syncErr;
                        if (!fsyncFdChecked(it->dirFd.get(), syncErr, "destination directory during rollback")) {
                            if (!rbIssues.empty()) {
                                rbIssues += "; ";
                            }
                            rbIssues += syncErr;
                        }
                    }
                } else {
                    // Destination was never replaced; just remove the unused in-place backup.
                    std::string ulErr;
                    if (unlinkAtChecked(it->dirFd.get(), it->backupName, ulErr)) {
                        it->backupName.clear();
                        std::string syncErr;
                        if (!fsyncFdChecked(it->dirFd.get(), syncErr, "destination directory during backup cleanup")) {
                            if (!rbIssues.empty()) {
                                rbIssues += "; ";
                            }
                            rbIssues += syncErr;
                        }
                    } else {
                        if (!rbIssues.empty()) {
                            rbIssues += "; ";
                        }
                        rbIssues += ulErr;
                    }
                }
            } else if (it->published) {
                std::string ulErr;
                if (!unlinkAtChecked(it->dirFd.get(), it->fileName, ulErr)) {
                    if (!rbIssues.empty()) {
                        rbIssues += "; ";
                    }
                    rbIssues += "remove newly published " + it->fileName + " failed (" + ulErr + ")";
                } else {
                    std::string syncErr;
                    if (!fsyncFdChecked(it->dirFd.get(), syncErr, "destination directory during rollback")) {
                        if (!rbIssues.empty()) {
                            rbIssues += "; ";
                        }
                        rbIssues += syncErr;
                    }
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
        FileIdentity backedUpDestId;
        if (allowOverwrite) {
            struct stat curSt {};
            if (::fstatat(o.dirFd.get(), o.fileName.c_str(), &curSt, AT_SYMLINK_NOFOLLOW) == 0) {
                if (S_ISLNK(curSt.st_mode)) {
                    return rollback("Refused: output target became a symbolic link (" + o.fileName + ")");
                }
                if (S_ISDIR(curSt.st_mode)) {
                    return rollback("Refused: output target became a directory (" + o.fileName + ")");
                }
                if (!S_ISREG(curSt.st_mode)) {
                    return rollback("Refused: output target is not a regular file (" + o.fileName + ")");
                }
                const FileIdentity curId{true, curSt.st_dev, curSt.st_ino};
                for (const auto& prot : protectedInputIds) {
                    if (curId.matches(prot)) {
                        return rollback("Refused: output target aliases protected input (" + o.fileName + ")");
                    }
                }
                std::string bakErr;
                if (!createBackupInPlaceAt(o.dirFd.get(), o.fileName, curId, protectedInputIds, o.backupName, bakErr)) {
                    return rollback(bakErr);
                }
                backedUpDestId = curId;
            } else if (errno != ENOENT) {
                return rollback("Cannot re-verify output target " + o.fileName + ": " +
                                std::string(std::strerror(errno)));
            }
        }

        // P2 #7: Re-verify live destination identity immediately before atomic renameat replacement.
        if (backedUpDestId.valid) {
            struct stat prePubSt {};
            if (::fstatat(o.dirFd.get(), o.fileName.c_str(), &prePubSt, AT_SYMLINK_NOFOLLOW) != 0 ||
                !S_ISREG(prePubSt.st_mode) ||
                !FileIdentity{true, prePubSt.st_dev, prePubSt.st_ino}.matches(backedUpDestId)) {
                return rollback("Refused: output target changed before atomic replacement (" + o.fileName + ")");
            }
        }

        std::string pubErr;
        bool destPublished = false;
        bool stageConsumed = false;
        if (!publishStagedAt(
                o.dirFd.get(), o.stageName, o.fileName, allowOverwrite, pubErr, destPublished, stageConsumed)) {
            if (destPublished) {
                o.published = true;
            }
            if (stageConsumed) {
                o.stageName.clear();
            }
            return rollback(pubErr);
        }
        o.stageName.clear();
        o.published = true;

        // P1 #5: Durable fsync on destination directory after atomic publication.
        std::string dirSyncErr;
        if (!fsyncFdChecked(o.dirFd.get(), dirSyncErr, "destination directory")) {
            return rollback(dirSyncErr);
        }
    }

    // All outputs durably committed; check every backup unlinkat & final fsync(dirfd) (P2 #9).
    std::string backupCleanupIssues;
    for (auto& o : outputs) {
        if (!o.backupName.empty() && o.dirFd.valid()) {
            std::string ulErr;
            if (unlinkAtChecked(o.dirFd.get(), o.backupName, ulErr)) {
                o.backupName.clear();
                std::string syncErr;
                if (!fsyncFdChecked(o.dirFd.get(), syncErr, "destination directory after backup cleanup")) {
                    if (!backupCleanupIssues.empty()) {
                        backupCleanupIssues += "; ";
                    }
                    backupCleanupIssues += syncErr;
                }
            } else {
                if (!backupCleanupIssues.empty()) {
                    backupCleanupIssues += "; ";
                }
                backupCleanupIssues += ulErr;
            }
        }
    }
    if (!backupCleanupIssues.empty()) {
        err = "Outputs published but backup cleanup failed [BACKUP_CLEANUP_INCOMPLETE: " + backupCleanupIssues + "]";
        return false;
    }
    return true;
}

#else

// P1 #3 & #4: Explicitly fail closed on Windows rather than falling back to non-transactional writes.
struct FileIdentity {
    fs::path canonicalPath;
};

bool readInputFileNoFollow(const fs::path& path, std::string& outBytes, FileIdentity& outId, std::string& err) {
    if (!roottree::readBytes(path, outBytes, err)) {
        return false;
    }
    std::error_code ec;
    outId.canonicalPath = fs::weakly_canonical(path, ec);
    return true;
}

struct PendingOutput {
    fs::path dest;
    std::string content;
};

bool publishOutputsTransactional(
    std::vector<PendingOutput>& /*outputs*/,
    const std::vector<FileIdentity>& /*protectedInputIds*/,
    bool /*allowOverwrite*/,
    std::string& err) {
    err = "Unsupported platform: transactional dirfd O_NOFOLLOW atomic publication is not implemented on Windows (zero files written)";
    return false;
}

#endif

void printUsage(std::ostream& os) {
    os << "Usage: aiarranger-stg-diff --baseline <a.stg> --variant <b.stg> [options]\n"
       << "\n"
       << "Controlled Pa5X .stg differential analyzer (NF-12A Section 5, read-only).\n"
       << "Epistemic status: NF-12A DIFFERENTIAL EVIDENCE ONLY (hardwareVerified=false, l3Status=NOT_TESTED).\n"
       << "NATIVE_SOUND_WRITE_HOLD=ACTIVE (User-bank, forbidden artifacts, and malformed SMF payloads always fail closed).\n"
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
       << "                             (RootTree parse errors and NATIVE_SOUND_WRITE_HOLD hygiene violations\n"
       << "                              including malformed/truncated SMF STILL fail closed unconditionally)\n"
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
    FileIdentity baselineId;
    FileIdentity variantId;
    std::string readErr;
    if (!readInputFileNoFollow(baselinePath, baselineBytes, baselineId, readErr)) {
        std::cerr << "Error: failed to read baseline (" << baselinePath.filename().string()
                  << "): " << readErr << "\n";
        return 1;
    }
    if (!readInputFileNoFollow(variantPath, variantBytes, variantId, readErr)) {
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
        std::cerr << "Error (fail-closed): NATIVE_SOUND_WRITE_HOLD fixture hygiene BLOCKED ("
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
        PendingOutput po;
        po.dest = jsonOutPath;
        po.content = formatStgDiffJson(report);
        outputs.push_back(std::move(po));
    }
    if (!mdOutPath.empty()) {
        PendingOutput po;
        po.dest = mdOutPath;
        po.content = formatStgDiffMarkdown(report);
        outputs.push_back(std::move(po));
    }

    if (outputs.empty()) {
        std::cout << formatStgDiffMarkdown(report);
        return 0;
    }

    std::string pubErr;
    if (!publishOutputsTransactional(outputs, {baselineId, variantId}, overwrite, pubErr)) {
        std::cerr << "Error: " << pubErr << "\n";
        return 6;
    }

    std::cout << "NF-12A differential report written (" << report.pairLabel
              << "): totalDiffCount=" << report.summary.totalDiffCount
              << ", hygiene=" << (report.hygiene.clean ? "CLEAN" : "BLOCKED")
              << ", hardwareVerified=false, l3Status=NOT_TESTED\n";
    return 0;
}
