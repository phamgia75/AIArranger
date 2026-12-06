// Mission NF-12A Stream 2: Controlled Pa5X .stg Differential Reference Analyzer CLI.
//
// Strictly read-only on input .stg files, zero hardware communication, NATIVE_SOUND_WRITE_HOLD=ACTIVE,
// honest epistemic separation (CONFIRMED_OBSERVATION vs ENGINEERING_HYPOTHESIS), zero local path leaks
// in saved reports, dirfd O_NOFOLLOW ancestor/target symlink rejection, (st_dev, st_ino) input-aliasing
// protection, and durable fsync-backed exclusive transactional atomic publication.

#include "media/panative/panative_reader.h"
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
#include <sys/stat.h>
#include <unistd.h>
#endif

#ifdef __APPLE__
#include <stdio.h> // renameatx_np, RENAME_EXCL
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

std::string makeUniqueSiblingName(const std::string& destFileName, std::string_view tag) {
    const uint64_t seq = stagingCounter().fetch_add(1u, std::memory_order_relaxed);
    const auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
    const long pid = currentPid();
    return "." + destFileName + "." + std::string(tag) + "." +
           std::to_string(pid) + "." + std::to_string(seq) + "." + std::to_string(ts);
}

#ifndef _WIN32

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

bool moveExistingToBackupAt(
    int dirFd,
    const std::string& destFileName,
    std::string& outBakName,
    std::string& err) {
    outBakName.clear();
    constexpr int kMaxAttempts = 64;
    for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
        const std::string bak = makeUniqueSiblingName(destFileName, "bak");
#ifdef __APPLE__
        if (::renameatx_np(dirFd, destFileName.c_str(), dirFd, bak.c_str(), RENAME_EXCL) == 0) {
            outBakName = bak;
            return true;
        }
        if (errno == EEXIST) {
            continue;
        }
        err = "Cannot create rollback backup for " + destFileName + ": " + std::string(std::strerror(errno));
        return false;
#else
        if (::linkat(dirFd, destFileName.c_str(), dirFd, bak.c_str(), 0) == 0) {
            if (::unlinkat(dirFd, destFileName.c_str(), 0) != 0) {
                err = "Cannot detach original file for rollback backup: " + std::string(std::strerror(errno));
                (void)::unlinkat(dirFd, bak.c_str(), 0);
                return false;
            }
            outBakName = bak;
            return true;
        }
        if (errno == EEXIST) {
            continue;
        }
        struct stat bakSt {};
        if (::fstatat(dirFd, bak.c_str(), &bakSt, AT_SYMLINK_NOFOLLOW) == 0) {
            continue;
        }
        if (::renameat(dirFd, destFileName.c_str(), dirFd, bak.c_str()) == 0) {
            outBakName = bak;
            return true;
        }
        err = "Cannot move existing " + destFileName + " to backup: " + std::string(std::strerror(errno));
        return false;
#endif
    }
    err = "Exhausted unique backup attempts for " + destFileName;
    return false;
}

bool publishStagedAt(
    int dirFd,
    const std::string& stageName,
    const std::string& destFileName,
    bool allowOverwrite,
    std::string& err) {
    if (allowOverwrite) {
        if (::renameat(dirFd, stageName.c_str(), dirFd, destFileName.c_str()) != 0) {
            err = "Cannot publish output file " + destFileName + ": " + std::string(std::strerror(errno));
            return false;
        }
        return true;
    }

#ifdef __APPLE__
    if (::renameatx_np(dirFd, stageName.c_str(), dirFd, destFileName.c_str(), RENAME_EXCL) == 0) {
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
    (void)::unlinkat(dirFd, stageName.c_str(), 0);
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

    auto cleanupStaged = [&]() {
        for (auto& o : outputs) {
            if (!o.stageName.empty() && o.dirFd.valid()) {
                (void)::unlinkat(o.dirFd.get(), o.stageName.c_str(), 0);
                o.stageName.clear();
            }
        }
    };

    for (auto& o : outputs) {
        if (!writeExclusiveStagingAt(o.dirFd.get(), o.fileName, o.content, o.stageName, err)) {
            cleanupStaged();
            return false;
        }
    }

    // Phase 2: commit relative to held dirfd + durable fsync(dirfd), with checked rollback on any error.
    auto rollback = [&](const std::string& cause) -> bool {
        std::string rbIssues;
        for (auto it = outputs.rbegin(); it != outputs.rend(); ++it) {
            if (!it->dirFd.valid()) {
                continue;
            }
            if (!it->stageName.empty()) {
                (void)::unlinkat(it->dirFd.get(), it->stageName.c_str(), 0);
                it->stageName.clear();
            }
            if (!it->backupName.empty()) {
                if (::renameat(it->dirFd.get(), it->backupName.c_str(), it->dirFd.get(), it->fileName.c_str()) != 0) {
                    if (!rbIssues.empty()) {
                        rbIssues += "; ";
                    }
                    rbIssues += "restore " + it->fileName + " failed (" + std::string(std::strerror(errno)) + ")";
                } else {
                    it->backupName.clear();
                    std::string ignoredSync;
                    (void)fsyncFdChecked(it->dirFd.get(), ignoredSync, "destination directory during rollback");
                }
            } else if (it->published) {
                if (::unlinkat(it->dirFd.get(), it->fileName.c_str(), 0) != 0 && errno != ENOENT) {
                    if (!rbIssues.empty()) {
                        rbIssues += "; ";
                    }
                    rbIssues += "remove newly published " + it->fileName + " failed (" +
                                std::string(std::strerror(errno)) + ")";
                } else {
                    std::string ignoredSync;
                    (void)fsyncFdChecked(it->dirFd.get(), ignoredSync, "destination directory during rollback");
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
            struct stat curSt {};
            if (::fstatat(o.dirFd.get(), o.fileName.c_str(), &curSt, AT_SYMLINK_NOFOLLOW) == 0) {
                if (S_ISLNK(curSt.st_mode)) {
                    return rollback("Refused: output target became a symbolic link (" + o.fileName + ")");
                }
                if (S_ISDIR(curSt.st_mode)) {
                    return rollback("Refused: output target became a directory (" + o.fileName + ")");
                }
                const FileIdentity curId{true, curSt.st_dev, curSt.st_ino};
                for (const auto& prot : protectedInputIds) {
                    if (curId.matches(prot)) {
                        return rollback("Refused: output target aliases protected input (" + o.fileName + ")");
                    }
                }
                std::string bakErr;
                if (!moveExistingToBackupAt(o.dirFd.get(), o.fileName, o.backupName, bakErr)) {
                    return rollback(bakErr);
                }
            } else if (errno != ENOENT) {
                return rollback("Cannot re-verify output target " + o.fileName + ": " +
                                std::string(std::strerror(errno)));
            }
        }

        std::string pubErr;
        if (!publishStagedAt(o.dirFd.get(), o.stageName, o.fileName, allowOverwrite, pubErr)) {
            return rollback(pubErr);
        }
        o.stageName.clear();
        o.published = true;

        // P1 #5: Durable fsync on destination directory after renameat/linkat.
        std::string dirSyncErr;
        if (!fsyncFdChecked(o.dirFd.get(), dirSyncErr, "destination directory")) {
            return rollback(dirSyncErr);
        }
    }

    // All outputs durably committed; unlink rollback backups and fsync directory.
    for (auto& o : outputs) {
        if (!o.backupName.empty() && o.dirFd.valid()) {
            (void)::unlinkat(o.dirFd.get(), o.backupName.c_str(), 0);
            o.backupName.clear();
            std::string syncErr;
            if (!fsyncFdChecked(o.dirFd.get(), syncErr, "destination directory after backup cleanup")) {
                err = syncErr;
                return false;
            }
        }
    }
    return true;
}

#else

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
    std::vector<PendingOutput>& outputs,
    const std::vector<FileIdentity>& protectedInputIds,
    bool allowOverwrite,
    std::string& err) {
    for (const auto& o : outputs) {
        std::error_code ec;
        const auto canon = fs::weakly_canonical(o.dest, ec);
        for (const auto& p : protectedInputIds) {
            if (!p.canonicalPath.empty() && canon == p.canonicalPath) {
                err = "Refused: output aliases input file";
                return false;
            }
        }
        const auto st = fs::symlink_status(o.dest, ec);
        if (!ec && st.type() != fs::file_type::not_found) {
            if (fs::is_symlink(st) || fs::is_directory(st) || !allowOverwrite) {
                err = "Refused to overwrite target: " + o.dest.filename().string();
                return false;
            }
        }
        const fs::path tmp = o.dest.parent_path() / makeUniqueSiblingName(o.dest.filename().string(), "tmp");
        const int fd = ::_open(tmp.string().c_str(), _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE);
        if (fd < 0) {
            err = "Cannot create staging file";
            return false;
        }
        size_t written = 0;
        while (written < o.content.size()) {
            const unsigned int chunk = static_cast<unsigned int>(std::min<size_t>(o.content.size() - written, 0x40000000u));
            const int n = ::_write(fd, o.content.data() + written, chunk);
            if (n <= 0) {
                (void)::_close(fd);
                fs::remove(tmp, ec);
                err = "Write failed";
                return false;
            }
            written += static_cast<size_t>(n);
        }
        if (::_commit(fd) != 0 || ::_close(fd) != 0) {
            fs::remove(tmp, ec);
            err = "Commit/close failed";
            return false;
        }
        if (::MoveFileExW(tmp.c_str(), o.dest.c_str(), allowOverwrite ? MOVEFILE_REPLACE_EXISTING : 0) == 0) {
            fs::remove(tmp, ec);
            err = "MoveFileExW failed";
            return false;
        }
    }
    return true;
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
