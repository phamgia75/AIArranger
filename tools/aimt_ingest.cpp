// aimt-ingest <input.json> [--min-reliability <0..1>] [--out-mid <output.mid>]
// Exit: 0 ok, 10 parse/ingest/validation rejected, 2 I/O or CLI error.
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

#include "dsp/report_json.h"
#include "exporters/korg/korg_style_smf.h"
#include "ingest/style_ingester.h"
#include "ingest/transcription_parser.h"
#include "ui/studio/style_converter_controller.h"

using namespace ai_arranger;
using namespace ai_arranger::aimt;
namespace korg = ai_arranger::exporters::korg;

static std::string summary(bool ok, const std::string& err, const ingest::IngestResult* r) {
    auto esc = [](const std::string& s) { return dsp::jsonEscape(s); };
    std::string j = std::string("{\"ok\":") + (ok ? "true" : "false") + ",\"error\":\"" + esc(err) + "\"";
    if (r) {
        j += ",\"sections\":" + std::to_string(r->korg_style.elements.size()) +
             ",\"included_tracks\":" + std::to_string(r->included_tracks) +
             ",\"emitted_notes\":" + std::to_string(r->emitted_notes) +
             ",\"dropped_notes\":" + std::to_string(r->dropped_notes) + ",\"excluded_tracks\":[";
        for (std::size_t i = 0; i < r->excluded_tracks.size(); ++i) {
            const auto& e = r->excluded_tracks[i];
            j += (i ? "," : "") + std::string("{\"role\":\"") + esc(e.role) + "\",\"section_id\":\"" + esc(e.section_id) +
                 "\",\"reason\":\"" + esc(e.reason) + "\"}";
        }
        j += "],\"validate_errors\":[";
        for (std::size_t i = 0; i < r->validate_errors.size(); ++i) j += (i ? "," : "") + std::string("\"") + esc(r->validate_errors[i]) + "\"";
        j += std::string("],\"hardware_verified\":false,\"l3_status\":\"NOT_TESTED\"");
    }
    return j + "}\n";
}

// Atomic, no-clobber, inode-verified publication. The bytes are staged in a private 0700 directory next to the
// output, size-checked, then hard-linked into place with linkat (EEXIST on any existing name or dangling symlink).
// A pathname is unlinked only after fstatat proves it is still the inode we created; the published name is never
// unlinked. A failure before linkat therefore never creates `out`.
static bool stdoutUsable() {
    const int fl = ::fcntl(STDOUT_FILENO, F_GETFL);
    struct stat so{};
    if (fl == -1 || (fl & O_ACCMODE) == O_RDONLY || ::fstat(STDOUT_FILENO, &so) != 0) return false;
    if (S_ISFIFO(so.st_mode) || S_ISSOCK(so.st_mode)) {   // character devices (/dev/null) are fine
        struct pollfd pfd{STDOUT_FILENO, POLLOUT, 0};
        const int pr = ::poll(&pfd, 1, 0);
        if (pr > 0 && (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))) return false;
    }
    return true;
}

static bool publishNoClobber(const std::string& out, const std::string& bytes, std::string& err) {
    const std::size_t slash = out.find_last_of('/');
    const std::string base = slash == std::string::npos ? out : out.substr(slash + 1);
    std::string parent = slash == std::string::npos ? "." : slash == 0 ? "/" : out.substr(0, slash);
    if (base.empty() || base == "." || base == "..") { err = "bad output path"; return false; }
    const int pfd = ::open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (pfd < 0) { err = "output directory is missing or unreadable"; return false; }
    std::string stage = (parent == "/" ? "" : parent) + "/.aimt_stage_XXXXXX";
    if (!::mkdtemp(stage.data())) { ::close(pfd); err = "cannot create private staging directory"; return false; }
    const int sfd = ::open(stage.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    int tfd = -1;
    struct stat st{};
    auto same = [&](int dirfd, const char* name) {
        struct stat c{};
        return ::fstatat(dirfd, name, &c, AT_SYMLINK_NOFOLLOW) == 0 && c.st_dev == st.st_dev && c.st_ino == st.st_ino;
    };
    auto cleanup = [&] {   // remove staged.mid only if it is still our inode; then the (now empty) staging dir
        if (tfd >= 0 && sfd >= 0 && same(sfd, "staged.mid")) ::unlinkat(sfd, "staged.mid", 0);
        if (tfd >= 0) ::close(tfd);
        if (sfd >= 0) ::close(sfd);
        ::close(pfd);
        ::rmdir(stage.c_str());
    };
    if (sfd < 0) { cleanup(); err = "cannot open staging directory"; return false; }
    tfd = ::openat(sfd, "staged.mid", O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (tfd < 0) { cleanup(); err = "cannot create staged file"; return false; }
    bool wrote = ::fstat(tfd, &st) == 0;   // identity first, so cleanup can verify even after a failed write
    for (std::size_t off = 0; wrote && off < bytes.size();) {
        const ssize_t n = ::write(tfd, bytes.data() + off, bytes.size() - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) wrote = false; else off += std::size_t(n);
    }
    struct stat now{};
    if (!wrote || ::fstat(tfd, &now) != 0 || !S_ISREG(now.st_mode) || std::size_t(now.st_size) != bytes.size()) {
        cleanup();
        err = "writing the staged file failed (disk full or size limit); nothing published";
        return false;
    }
    if (!stdoutUsable()) { cleanup(); err = "stdout is closed, read-only or broken; nothing published"; return false; }
    if (!same(sfd, "staged.mid")) { ::close(tfd); ::close(sfd); ::close(pfd); err = "staged file was replaced; nothing published"; return false; }
    int rc = -1;
#ifdef __linux__
    rc = ::linkat(AT_FDCWD, ("/proc/self/fd/" + std::to_string(tfd)).c_str(), pfd, base.c_str(), AT_SYMLINK_FOLLOW);
    if (rc != 0 && errno != ENOENT && errno != EXDEV) { const int e = errno; cleanup(); err = e == EEXIST ? "output exists; refusing to overwrite" : "cannot publish output file"; return false; }
#endif
    if (rc != 0) rc = ::linkat(sfd, "staged.mid", pfd, base.c_str(), 0);
    if (rc != 0) { const int e = errno; cleanup(); err = e == EEXIST ? "output exists; refusing to overwrite" : "cannot publish output file"; return false; }
    struct stat after{}, pub{};
    if (::fstat(tfd, &after) != 0 || after.st_nlink < 2 || ::fstatat(pfd, base.c_str(), &pub, AT_SYMLINK_NOFOLLOW) != 0 ||
        pub.st_dev != st.st_dev || pub.st_ino != st.st_ino) {
        ::close(tfd); ::close(sfd); ::close(pfd);   // untrusted names: unlink nothing
        err = "published file could not be verified as ours";
        return false;
    }
    cleanup();
    return true;
}

int main(int argc, char** argv) {
    std::signal(SIGPIPE, SIG_IGN);   // a dead stdout must surface as EPIPE -> exit 2, not kill the process
    std::string in, out;
    double minRel = 0.5;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--min-reliability") && i + 1 < argc) {
            const char* arg = argv[++i];
            // Plain decimal grammar only: no whitespace, hex, nan/inf; ERANGE (overflow or underflow) is refused.
            errno = 0;
            char* end = nullptr;
            const double v = std::strtod(arg, &end);
            const bool plain = *arg && std::strspn(arg, "0123456789.eE+-") == std::strlen(arg);
            if (!plain || end == arg || *end != '\0' || errno == ERANGE || !std::isfinite(v) || !(v >= 0.0 && v <= 1.0)) { std::fprintf(stderr, "aimt-ingest: --min-reliability must be in [0,1]\n"); return 2; }
            minRel = v;
        } else if (!std::strcmp(argv[i], "--out-mid") && i + 1 < argc && out.empty()) out = argv[++i];
        else if (in.empty() && argv[i][0] != '-') in = argv[i];
        else { in.clear(); break; }
    }
    if (in.empty()) {
        std::fprintf(stderr, "usage: aimt-ingest <input.json> [--min-reliability <0..1>] [--out-mid <output.mid>]\n");
        return 2;
    }
    // Classify Windows/FAT aliases without changing the destination used for ordinary MIDI.
    const auto name = std::filesystem::path(out).filename().string();
    const auto last = name.find_last_not_of(". \t\n\r\v\f");
    // The prefix makes a bare .stg count as a suffix rather than a dotfile name.
    if (last != std::string::npos && ui::studio::conv_detail::hasStgExtension("_" + name.substr(0, last + 1))) {
        std::fprintf(stderr, "aimt-ingest: refusing to write MIDI to a .stg output path\n");
        return 2;
    }
    // One descriptor for check and read (no stat/open race); O_NONBLOCK so a FIFO cannot hang the open.
    const int fd = ::open(in.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    struct stat st{};
    if (fd < 0 || ::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 || std::size_t(st.st_size) > ingest::kMaxJsonBytes) {
        if (fd >= 0) ::close(fd);
        std::fprintf(stderr, "aimt-ingest: input missing, not a regular file, or larger than 16 MiB\n");
        return 2;
    }
    std::string text;
    for (;;) {   // the file may grow after fstat: cap the bytes actually read
        char buf[65536];
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) { ::close(fd); std::fprintf(stderr, "aimt-ingest: cannot read input\n"); return 2; }
        if (n == 0) break;
        text.append(buf, std::size_t(n));
        if (text.size() > ingest::kMaxJsonBytes) {
            ::close(fd);
            std::fprintf(stderr, "aimt-ingest: input larger than 16 MiB\n");
            return 2;
        }
    }
    ::close(fd);

    int code = 0;
    std::string json;
    std::string mid;
    auto parsed = ingest::parseAimtTranscriptionV1(text);
    if (auto* err = std::get_if<std::string>(&parsed)) {
        json = summary(false, *err, nullptr);
        code = 10;
    } else {
        const auto r = ingest::ingest(std::get<ingest::AimtTranscription>(parsed), minRel);
        json = summary(r.ok, r.error, &r);
        if (!r.ok || !r.validate_errors.empty()) code = 10;
        else if (!out.empty()) {
            const auto w = korg::write(r.korg_style);
            if (!w.ok) { json = summary(false, w.error, &r); code = 10; }
            else mid.assign(w.bytes.begin(), w.bytes.end());
        }
    }
    bool published = false;
    if (code == 0 && !out.empty()) {
        std::string perr;
        if (!publishNoClobber(out, mid, perr)) { std::fprintf(stderr, "aimt-ingest: %s\n", perr.c_str()); return 2; }
        published = true;
    }
    if (std::fputs(json.c_str(), stdout) == EOF || std::fflush(stdout) != 0 || std::ferror(stdout)) {
        std::fprintf(stderr, "aimt-ingest: cannot write summary to stdout%s\n",
                     !published ? "" : " (output file was already published and is left in place)");
        return 2;
    }
    return code;
}
