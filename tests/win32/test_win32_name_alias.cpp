// Windows-only (MSVC + NTFS) execution test for the conv_detail publish/probe primitives used by the native .stg batch
// CLI: UTF-8/UTF-16 path handling, case/Unicode/8.3 name aliasing, Windows leaf rules, exclusive staging (_wopen),
// MoveFileExW replacement and the transactional publisher's protected-path refusal. Built only when WIN32.
#include "ui/studio/style_converter_controller.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace cd = ai_arranger::ui::studio::conv_detail;

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, what)                                                         \
    do {                                                                          \
        if (cond) {                                                               \
            ++g_pass;                                                             \
            std::printf("PASS  %s\n", what);                                      \
        } else {                                                                  \
            ++g_fail;                                                             \
            std::printf("FAIL  %s  (%s:%d)\n", what, __FILE__, __LINE__);         \
        }                                                                         \
    } while (0)

static fs::path U(const char8_t* s) { return fs::path(std::u8string(s)); }

static std::string readAll(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

static void writeAll(const fs::path& p, const std::string& s) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << s;
}

static std::vector<uint8_t> bytes(const std::string& s) { return std::vector<uint8_t>(s.begin(), s.end()); }

static size_t entryCount(const fs::path& dir) {
    size_t n = 0;
    for (const auto& e : fs::directory_iterator(dir)) {
        (void)e;
        ++n;
    }
    return n;
}

int main() {
    const fs::path root = fs::temp_directory_path() / (L"aiarr_win32_alias_" + std::to_wstring(::GetCurrentProcessId()));
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root);
    std::printf("scratch volume: %s\n", cd::pathStr(root.root_name()).c_str());

    // ── probeDestinationNameAliases ──
    {
        std::string err;
        CHECK(!cd::probeDestinationNameAliases(root, {U(u8"Étoile.stg"), U(u8"étoile.stg")}, err),
              "probe refuses Étoile.stg vs étoile.stg (Unicode case alias)");
        std::printf("      -> %s\n", err.c_str());
        err.clear();
        CHECK(!cd::probeDestinationNameAliases(root, {fs::path("Song.stg"), fs::path("song.stg")}, err),
              "probe refuses Song.stg vs song.stg (ASCII case alias)");
        err.clear();
        CHECK(!cd::probeDestinationNameAliases(root, {fs::path("A~1.stg"), fs::path("Another Long Name.stg")}, err),
              "probe refuses A~1.stg alongside another leaf (8.3 short-name alias risk)");
        std::printf("      -> %s\n", err.c_str());
        err.clear();
        CHECK(cd::probeDestinationNameAliases(root, {fs::path("A~1.stg")}, err), "probe allows A~1.stg alone");
        err.clear();
        CHECK(cd::probeDestinationNameAliases(root, {fs::path("Song.stg"), U(u8"夜.stg"), U(u8"Étoile.stg")}, err),
              "probe accepts distinct names including 夜.stg");
        if (!err.empty()) std::printf("      -> unexpected: %s\n", err.c_str());

        // Existing-file equivalence: two different spellings that already resolve to one file (NTFS hard link).
        writeAll(root / "real.stg", "x");
        fs::create_hard_link(root / "real.stg", root / "linked.stg", ec);
        CHECK(!ec, "create hard link linked.stg -> real.stg");
        err.clear();
        CHECK(!cd::probeDestinationNameAliases(root, {fs::path("real.stg"), fs::path("linked.stg")}, err),
              "probe refuses two names that already resolve to the same existing file");
        std::printf("      -> %s\n", err.c_str());
        CHECK(entryCount(root) == 2u, "probe leaves no residue on disk");
        fs::remove(root / "real.stg", ec);
        fs::remove(root / "linked.stg", ec);
    }

    // ── isSafeOutputLeaf (Windows rules) ──
    {
        CHECK(!cd::isSafeOutputLeaf("bad:ads.stg"), "leaf rejects bad:ads.stg (NTFS alternate data stream)");
        CHECK(!cd::isSafeOutputLeaf("CON.stg"), "leaf rejects CON.stg");
        CHECK(!cd::isSafeOutputLeaf("nul.stg"), "leaf rejects nul.stg");
        CHECK(!cd::isSafeOutputLeaf("Com1.stg"), "leaf rejects Com1.stg");
        CHECK(!cd::isSafeOutputLeaf("lpt9"), "leaf rejects lpt9");
        CHECK(!cd::isSafeOutputLeaf("name .stg"), "leaf rejects 'name .stg'");
        CHECK(!cd::isSafeOutputLeaf("name."), "leaf rejects 'name.'");
        CHECK(!cd::isSafeOutputLeaf("name.stg "), "leaf rejects trailing space");
        CHECK(!cd::isSafeOutputLeaf("a?b.stg") && !cd::isSafeOutputLeaf("a*b.stg") && !cd::isSafeOutputLeaf("a|b.stg") &&
                  !cd::isSafeOutputLeaf("a<b.stg") && !cd::isSafeOutputLeaf("a>b.stg") &&
                  !cd::isSafeOutputLeaf("a\"b.stg"),
              "leaf rejects < > \" | ? *");
        const auto yoru = U(u8"夜.stg").u8string();
        CHECK(cd::isSafeOutputLeaf(std::string(reinterpret_cast<const char*>(yoru.data()), yoru.size())),
              "leaf accepts 夜.stg");
        CHECK(cd::isSafeOutputLeaf("Song..Live.stg"), "leaf accepts Song..Live.stg");
        CHECK(cd::isSafeOutputLeaf("CONSOLE.stg") && cd::isSafeOutputLeaf("COM10.stg"), "leaf accepts CONSOLE.stg, COM10.stg");
    }

    // ── writeExclusiveStagingFile (_wopen) + replaceFileAtomic (MoveFileExW) ──
    {
        const fs::path dest = root / U(u8"夜.stg");
        writeAll(dest, "old");
        const std::string payload = "new-payload";
        fs::path staged;
        std::string err;
        const bool ok = cd::writeExclusiveStagingFile(dest, reinterpret_cast<const uint8_t*>(payload.data()),
                                                      payload.size(), staged, err);
        CHECK(ok, "writeExclusiveStagingFile creates a staging file next to 夜.stg");
        if (!ok) std::printf("      -> %s\n", err.c_str());
        CHECK(fs::exists(staged) && readAll(staged) == payload, "staged bytes are exact");
        CHECK(staged.filename().wstring().find(L"夜") != std::wstring::npos, "staging name keeps the UTF-16 leaf");
        CHECK(readAll(dest) == "old", "staging does not clobber the existing destination");

        fs::path staged2;
        CHECK(cd::writeExclusiveStagingFile(dest, reinterpret_cast<const uint8_t*>(payload.data()), payload.size(), staged2,
                                            err) &&
                  staged2 != staged && readAll(staged) == payload,
              "second staging gets a distinct exclusive name (no clobber of the first)");
        fs::remove(staged2, ec);

        err.clear();
        CHECK(cd::replaceFileAtomic(staged, dest, err), "replaceFileAtomic (MoveFileExW) replaces 夜.stg");
        CHECK(readAll(dest) == payload && !fs::exists(staged), "destination holds the new bytes; staging consumed");
        err.clear();
        CHECK(!cd::replaceFileAtomic(root / "missing.tmp", dest, err) && err.find("Win32 error") != std::string::npos,
              "replaceFileAtomic reports a Win32 error for a missing source");
        std::printf("      -> %s\n", err.c_str());
        fs::remove(dest, ec);
    }

    // ── publishFilesTransactional ──
    {
        const fs::path a = root / U(u8"夜.stg");
        const fs::path b = root / U(u8"Étoile.stg");
        std::vector<cd::PublishFileSpec> specs(2);
        specs[0].dest = a;
        specs[0].bytes = bytes("A1");
        specs[0].kind = cd::PublishFileKind::Generic;
        specs[1].dest = b;
        specs[1].bytes = bytes("B1");
        specs[1].kind = cd::PublishFileKind::Generic;
        std::string err;
        CHECK(cd::publishFilesTransactional(specs, false, err), "publish two Unicode-named files");
        if (!err.empty()) std::printf("      -> %s\n", err.c_str());
        CHECK(readAll(a) == "A1" && readAll(b) == "B1", "published bytes are exact");

        specs[0].bytes = bytes("A2");
        specs[1].bytes = bytes("B2");
        err.clear();
        CHECK(!cd::publishFilesTransactional(specs, false, err), "no-overwrite publish refuses existing outputs");
        CHECK(readAll(a) == "A1" && readAll(b) == "B1", "refused publish left outputs untouched");

        // Protected input / already-published output, named with a different case spelling of an existing file.
        err.clear();
        CHECK(!cd::publishFilesTransactional(specs, true, err, {root / U(u8"ÉTOILE.STG")}),
              "overwrite publish refuses a protected path (case-variant spelling, publishedInBatch/protectedInputs)");
        std::printf("      -> %s\n", err.c_str());
        CHECK(readAll(a) == "A1" && readAll(b) == "B1", "protected refusal left outputs untouched");

        err.clear();
        CHECK(cd::publishFilesTransactional(specs, true, err), "overwrite publish replaces both outputs");
        CHECK(readAll(a) == "A2" && readAll(b) == "B2", "overwritten bytes are exact");
        CHECK(entryCount(root) == 2u, "no staging/backup residue after publish");
    }

    fs::remove_all(root, ec);
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
