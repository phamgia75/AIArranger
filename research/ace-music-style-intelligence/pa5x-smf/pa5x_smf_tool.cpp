// Research tool (D-1): builds a Korg "Style as SMF separated by Markers" with the PRODUCT's unchanged writer
// (src/exporters/korg/korg_style_smf.cpp) from a plain-text spec, then reads the bytes back with the product's
// independent parser and compares. Usage: pa5x_smf_tool <spec.txt> [<out.mid>]   (no out = validate only)
// Spec lines: STYLE <ppqn> <mpqn> | ELEM <marker> <num> <den> <length> | EV <tick> <status> <d1> <d2>
#include "exporters/korg/korg_style_smf.h"
#include <fstream>
#include <iostream>
#include <sstream>

using namespace ai_arranger::exporters::korg;

static std::string esc(const std::string& s) {
    std::string o;
    for (char c : s) { if (c == '"' || c == '\\') o += '\\'; o += c; }
    return o;
}
static void arr(const char* k, const std::vector<std::string>& v, bool comma = true) {
    std::cout << "\"" << k << "\":[";
    for (size_t i = 0; i < v.size(); ++i) std::cout << (i ? "," : "") << "\"" << esc(v[i]) << "\"";
    std::cout << "]" << (comma ? "," : "");
}

int main(int argc, char** argv) {
    if (argc < 2) { std::cerr << "usage: pa5x_smf_tool spec.txt [out.mid]\n"; return 1; }
    std::ifstream in(argv[1]);
    Style s;
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream ls(line);
        std::string k;
        ls >> k;
        if (k == "STYLE") { unsigned p, m; ls >> p >> m; s.ppqn = static_cast<uint16_t>(p); s.mpqn = m; }
        else if (k == "ELEM") {
            Element e; unsigned n, d, len; ls >> e.marker >> n >> d >> len;
            e.num = static_cast<uint8_t>(n); e.den = static_cast<uint8_t>(d); e.length = len;
            s.elements.push_back(e);
        } else if (k == "EV") {
            unsigned t, st, a, b; ls >> t >> st >> a >> b;
            Event ev; ev.tick = t; ev.status = static_cast<uint8_t>(st); ev.d1 = static_cast<uint8_t>(a); ev.d2 = static_cast<uint8_t>(b);
            s.elements.back().events.push_back(ev);
        }
    }
    const auto errs = validate(s);
    std::cout << "{";
    arr("validate_errors", errs);
    if (argc < 3 || !errs.empty()) { std::cout << "\"written\":false}\n"; return errs.empty() ? 0 : 2; }
    const auto w = write(s);
    if (!w.ok) { std::cout << "\"written\":false,\"error\":\"" << esc(w.error) << "\"}\n"; return 2; }
    std::ofstream(argv[2], std::ios::binary).write(reinterpret_cast<const char*>(w.bytes.data()), static_cast<std::streamsize>(w.bytes.size()));
    const auto p = parse(w.bytes);
    std::cout << "\"written\":true,\"bytes\":" << w.bytes.size() << ",\"parse_ok\":" << (p.ok ? "true" : "false") << ",";
    if (!p.ok) std::cout << "\"parse_error\":\"" << esc(p.error) << "\",";
    arr("parse_notes", p.notes);
    const auto c = compareStyles(s, p.style);
    arr("differences", c.differences);
    arr("info", c.info, false);
    std::cout << "}\n";
    return (p.ok && p.notes.empty() && c.differences.empty()) ? 0 : 2;
}
