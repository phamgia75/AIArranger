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
#include <string>

#include "dsp/report_json.h"
#include "exporters/korg/korg_style_smf.h"
#include "ingest/style_ingester.h"
#include "ingest/transcription_parser.h"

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
    // Publication: check stdout first, then create the output directly with O_EXCL|O_NOFOLLOW. No temp file, no
    // link(2), no unlink(2) of any shared-directory name: nothing can be swapped or deleted behind our back.
    bool published = false;
    if (code == 0 && !out.empty()) {
        const int fl = ::fcntl(STDOUT_FILENO, F_GETFL);
        struct stat so{};
        bool bad = fl == -1 || (fl & O_ACCMODE) == O_RDONLY || ::fstat(STDOUT_FILENO, &so) != 0;
        if (!bad && (S_ISFIFO(so.st_mode) || S_ISSOCK(so.st_mode))) {   // char devices (/dev/null) are fine
            struct pollfd pfd{STDOUT_FILENO, POLLOUT, 0};
            const int pr = ::poll(&pfd, 1, 0);
            bad = pr > 0 && (pfd.revents & (POLLERR | POLLHUP | POLLNVAL));
        }
        if (bad) {
            std::fprintf(stderr, "aimt-ingest: stdout is closed, read-only or broken; nothing published\n");
            return 2;
        }
        const int fd = ::open(out.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
        if (fd < 0) {
            std::fprintf(stderr, "aimt-ingest: %s\n", errno == EEXIST ? "output exists; refusing to overwrite" : "cannot create output file");
            return 2;
        }
        bool wrote = true;
        for (std::size_t off = 0; wrote && off < mid.size();) {
            const ssize_t n = ::write(fd, mid.data() + off, mid.size() - off);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) wrote = false; else off += std::size_t(n);
        }
        if (::close(fd) != 0) wrote = false;
        if (!wrote) {   // we created it exclusively but may not delete a path in a shared directory: report only
            std::fprintf(stderr, "aimt-ingest: write to output failed; the file may be incomplete\n");
            return 2;
        }
        published = true;
    }
    if (std::fputs(json.c_str(), stdout) == EOF || std::fflush(stdout) != 0 || std::ferror(stdout)) {
        std::fprintf(stderr, "aimt-ingest: cannot write summary to stdout%s\n",
                     !published ? "" : " (output file was already published and is left in place)");
        return 2;
    }
    return code;
}
