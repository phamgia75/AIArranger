// pa5x-smf-validate: runs the standalone KSV-001..020 validator on a raw .mid file.
// Usage: aiarranger-smf-validate <file.mid> [--bundle-dir DIR] [--json OUT.json] [--strict]
// Exit: 0 PASS/WARN, 2 FAIL, 1 usage/IO error. Offline only; hardwareVerified=false.
#include "exporters/korg/conversion_manifest.h"
#include "exporters/korg/pa5x_smf_validator.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>

namespace {
std::string slurp(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
}
}  // namespace

int main(int argc, char** argv) {
    namespace v = ai_arranger::exporters::korg::validator;
    std::filesystem::path in, bundle, json;
    v::Options opt;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--bundle-dir" && i + 1 < argc) bundle = argv[++i];
        else if (a == "--json" && i + 1 < argc) json = argv[++i];
        else if (a == "--strict") opt.strict = true;
        else if (in.empty()) in = a;
        else { std::cerr << "unexpected argument: " << a << "\n"; return 1; }
    }
    if (in.empty()) { std::cerr << "usage: aiarranger-smf-validate <file.mid> [--bundle-dir DIR] [--json OUT] [--strict]\n"; return 1; }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(in, ec)) { std::cerr << "cannot read " << in.filename().string() << "\n"; return 1; }
    const std::string bytes = slurp(in);
    if (!bundle.empty()) {
        opt.have_bundle = true;
        opt.style_edit_sheet_text = slurp(bundle / "style_edit_sheet.md");
        opt.manifest_text = slurp(bundle / "manifest.json");
    }
    const auto r = v::validateBytes(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), opt);
    const std::string sha = ai_arranger::exporters::korg::manifest_detail::sha256Hex(
        reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
    const std::string out = v::toJson(r, in.filename().string(), sha, bytes.size());
    if (!json.empty()) {
        std::ofstream f(json, std::ios::binary);
        if (f.is_open()) { f << out; f.flush(); }
        if (!f.is_open() || !f.good()) { std::cerr << "cannot write JSON output: " << json.filename().string() << "\n"; return 1; }
    } else std::cout << out;
    return r.verdict == "FAIL" ? 2 : 0;
}
