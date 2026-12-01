#ifndef AI_ARRANGER_EXPORTERS_KORG_PA5X_SMF_VALIDATOR_H
#define AI_ARRANGER_EXPORTERS_KORG_PA5X_SMF_VALIDATOR_H

// P7-M8: standalone, independent Korg Pa5X "Style as SMF separated by Markers"
// validator (KSV-001..KSV-020). It parses RAW .mid bytes itself and shares no
// code with korg_style_smf.cpp or genos_to_korg.cpp, so it can disagree with them.
// Offline software check only: hardwareVerified=false, l3Status=NOT_TESTED.
// Zero JUCE/GUI/OS dependencies; header-only (all inline); deterministic.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ai_arranger::exporters::korg::validator {

inline constexpr size_t kMaxInputBytes = 16u * 1024u * 1024u;

struct CheckResult {
    std::string id;
    std::string name;
    std::string status = "PASS";   // PASS | WARN | FAIL
    std::string basis;
    uint32_t violation_count = 0;
    bool applicable = true;
    uint32_t warn_violations = 0;   // violations tagged "WARN:" (advisory); rest are FAIL-level
    std::vector<std::string> samples;
};

struct ElementSummary {
    std::string marker;
    uint64_t start_tick = 0;
    uint64_t length_ticks = 0;
    uint32_t bars = 0;
    std::string meter;
    uint32_t note_on_count = 0;
    uint32_t max_polyphony = 0;
    std::vector<int> active_channels;
    std::vector<int> tick0_voice_select_channels;
    std::map<int, int> entry_cc11;    // channel -> effective CC11 when the element starts
    std::map<int, int> ending_cc11;   // channel -> effective CC11 when the element ends
    std::vector<int> ending_cc64_open;
    std::vector<int> ending_pb_non_center;
};

struct Summary {
    uint32_t fail_count = 0, warn_count = 0, pass_count = 0;
    int smf_format = -1;
    int track_count = 0;
    uint32_t ppqn = 0;
    double tempo_bpm = 0.0;
    uint32_t element_count = 0;
    uint32_t total_note_on = 0;
    uint32_t max_simultaneous_polyphony = 0;
    uint32_t same_tick_cc_conflict_groups = 0;
    uint32_t cc_after_note_on_count = 0;
    uint32_t silent_cc11_carry_over_notes = 0;   // inherited/tick-0 CC7|CC11 == 0 under a NoteOn
    uint32_t in_section_fade_zero_notes = 0;     // CC7|CC11 set to 0 mid-element (intentional fade): not a failure
    uint32_t hanging_note_count = 0;
    uint32_t unclosed_sustain_channels = 0;
};

struct Result {
    std::string verdict = "FAIL";   // PASS | WARN | FAIL
    std::vector<CheckResult> checks;
    Summary summary;
    std::vector<ElementSummary> elements;
    std::vector<std::string> present_elements, missing_elements;
    const CheckResult* find(std::string_view id) const {
        for (const auto& c : checks) if (c.id == id) return &c;
        return nullptr;
    }
    bool hasFail() const { return summary.fail_count > 0; }
};

struct Options {
    bool strict = false;                 // KSV-016 FAIL instead of WARN
    std::string style_edit_sheet_text;   // KSV-020 inputs (empty + have_bundle=false => not applicable)
    std::string manifest_text;
    bool have_bundle = false;
};

namespace validator_detail {

struct RawEv {
    uint64_t tick = 0;
    uint8_t kind = 0;      // 0 channel voice, 1 meta, 2 sysex/system
    uint8_t status = 0, d1 = 0, d2 = 0;
    uint8_t meta_type = 0;
    std::string text;      // meta payload bytes
};

struct Parsed {
    bool header_ok = false;
    uint32_t header_len = 0;
    int format = -1, ntrks = 0;
    uint32_t division = 0;
    uint32_t mtrk_count = 0, unknown_chunks = 0, trailing_bytes = 0;
    bool truncated = false;
    uint32_t sysex = 0, system_bytes = 0, bad_data = 0, vlq_errors = 0;
    bool eot_present = false, eot_last = false;
    uint64_t eot_tick = 0;
    size_t trk_declared_len = 0, trk_consumed = 0;
    std::vector<RawEv> ev;
};

inline uint32_t be32(const uint8_t* p) {
    return uint32_t{p[0]} << 24 | uint32_t{p[1]} << 16 | uint32_t{p[2]} << 8 | p[3];
}

inline Parsed parseRaw(const uint8_t* b, size_t n) {
    Parsed P;
    if (n < 14 || std::string_view(reinterpret_cast<const char*>(b), 4) != "MThd") return P;
    P.header_len = be32(b + 4);
    if (P.header_len < 6 || P.header_len > n - 8) { P.truncated = true; return P; }
    P.format = b[8] << 8 | b[9];
    P.ntrks = b[10] << 8 | b[11];
    P.division = static_cast<uint32_t>(b[12] << 8 | b[13]);
    P.header_ok = true;
    size_t p = 8 + P.header_len;
    while (p < n) {
        if (n - p < 8) { P.trailing_bytes += static_cast<uint32_t>(n - p); break; }
        const std::string_view id(reinterpret_cast<const char*>(b + p), 4);
        const uint32_t len = be32(b + p + 4);
        p += 8;
        if (len > n - p) { P.truncated = true; return P; }
        if (id != "MTrk") { ++P.unknown_chunks; p += len; continue; }
        ++P.mtrk_count;
        if (P.mtrk_count > 1) { p += len; continue; }
        const size_t end = p + len;
        P.trk_declared_len = len;
        uint64_t abs = 0;
        uint8_t running = 0;
        bool stop = false;
        auto vlq = [&](uint32_t& v) {
            v = 0;
            for (int i = 0; i < 4; ++i) {
                if (p >= end) return false;
                const uint8_t c = b[p++];
                v = v << 7 | (c & 0x7Fu);
                if (!(c & 0x80u)) return true;
            }
            ++P.vlq_errors;   // > 4 bytes
            return false;
        };
        while (p < end && !stop) {
            uint32_t dt;
            if (!vlq(dt)) { P.truncated = true; break; }
            abs += dt;
            if (p >= end) { P.truncated = true; break; }
            uint8_t st = b[p];
            RawEv e;
            e.tick = abs;
            if (st == 0xFF) {
                ++p;
                if (p >= end) { P.truncated = true; break; }
                e.kind = 1;
                e.meta_type = b[p++];
                uint32_t ml;
                if (!vlq(ml) || ml > end - p) { P.truncated = true; break; }
                e.text.assign(reinterpret_cast<const char*>(b + p), ml);
                p += ml;
                if (e.meta_type == 0x2F) {
                    P.eot_present = true;
                    P.eot_tick = abs;
                    P.eot_last = (p == end) && ml == 0;
                    P.trk_consumed = p;
                    P.ev.push_back(std::move(e));
                    stop = true;
                    break;
                }
            } else if (st == 0xF0 || st == 0xF7) {
                ++P.sysex;
                ++p;
                uint32_t sl;
                if (!vlq(sl) || sl > end - p) { P.truncated = true; break; }
                p += sl;
                e.kind = 2;
                running = 0;
            } else if (st >= 0xF1) {
                ++P.system_bytes;
                ++p;
                e.kind = 2;
                running = 0;
                if (st == 0xF1 || st == 0xF3) ++p;
                else if (st == 0xF2) p += 2;
            } else {
                if (st & 0x80u) { running = st; ++p; }
                else if (!running) { ++P.bad_data; P.truncated = true; break; }
                const uint8_t hi = running & 0xF0u;
                const size_t need = (hi == 0xC0u || hi == 0xD0u) ? 1u : 2u;
                if (end - p < need) { P.truncated = true; break; }
                e.kind = 0;
                e.status = running;
                e.d1 = b[p++];
                if (need == 2) e.d2 = b[p++];
                if ((e.d1 & 0x80u) || (e.d2 & 0x80u)) ++P.bad_data;
            }
            P.ev.push_back(std::move(e));
        }
        if (!P.eot_present) P.trk_consumed = p;
        p = end;
    }
    return P;
}

inline bool validMarker(std::string_view m) {
    if (m == "br") return true;
    if (m.size() != 4 && m.size() != 5) return false;
    // v1cv1 .. e3cv2 : <kind><n>cv<c> with lowercase only
    if (m.size() != 5 || m[2] != 'c' || m[3] != 'v') return false;
    const char k = m[0];
    const int n = m[1] - '0', cv = m[4] - '0';
    if (m[1] < '1' || m[4] < '1') return false;
    if (k == 'v') return n <= 4 && cv <= 6;
    if (k == 'i') return n <= 3 && cv <= 2;
    if (k == 'f') return n <= 4 && cv <= 2;
    if (k == 'e') return n <= 3 && cv <= 2;
    return false;
}

// KSV-020 sidecar parsing (strict: real JSON keys / real table rows, never substring search).
struct ManifestFields {
    bool ok = false, haveList = false, haveCount = false;
    std::vector<std::string> markers;
    long long count = -1;
};
// Strict RFC 8259 recursive-descent parser. Only top-level "qualitySummary" (an object) is harvested:
// its direct "markerList" (array of strings) and "elementsExported" (non-negative integer). Anything
// nested deeper, or a sibling of qualitySummary, is validated but never captured. Duplicate qualitySummary/harvested
// keys fail the parse immediately (ambiguous).
struct ManifestParser {
    const std::string& s;
    size_t i = 0;
    ManifestFields f;
    bool seenQS = false, seenList = false, seenCount = false;
    explicit ManifestParser(const std::string& t) : s(t) {}
    void ws() { while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i; }
    static void utf8(std::string& o, unsigned c) {
        if (c < 0x80) o += static_cast<char>(c);
        else if (c < 0x800) { o += static_cast<char>(0xC0 | (c >> 6)); o += static_cast<char>(0x80 | (c & 0x3F)); }
        else { o += static_cast<char>(0xE0 | (c >> 12)); o += static_cast<char>(0x80 | ((c >> 6) & 0x3F)); o += static_cast<char>(0x80 | (c & 0x3F)); }
    }
    bool str(std::string& o) {
        if (i >= s.size() || s[i] != '"') return false;
        for (++i; i < s.size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            if (c == '"') { ++i; return true; }
            if (c < 0x20) return false;
            if (c >= 0x80) {  // strict RFC 3629: no stray/bad continuation, overlong, surrogate, > U+10FFFF
                const int n = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC2 ? 1 : 0;
                if (n == 0 || c > 0xF4 || i + n >= s.size()) return false;
                const unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
                for (int k = 1; k <= n; ++k) if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) return false;
                if ((c == 0xE0 && c1 < 0xA0) || (c == 0xED && c1 > 0x9F) || (c == 0xF0 && c1 < 0x90) || (c == 0xF4 && c1 > 0x8F)) return false;
                o.append(s, i, n + 1);
                i += n;
                continue;
            }
            if (c != '\\') { o += s[i]; continue; }
            if (++i >= s.size()) return false;
            switch (s[i]) {
                case '"': case '\\': case '/': o += s[i]; break;
                case 'b': o += '\b'; break;
                case 'f': o += '\f'; break;
                case 'n': o += '\n'; break;
                case 'r': o += '\r'; break;
                case 't': o += '\t'; break;
                case 'u': {
                    if (i + 4 >= s.size()) return false;
                    unsigned v = 0;
                    for (int k = 1; k <= 4; ++k) {
                        const char h = s[i + k];
                        v <<= 4;
                        if (h >= '0' && h <= '9') v |= static_cast<unsigned>(h - '0');
                        else if (h >= 'a' && h <= 'f') v |= static_cast<unsigned>(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') v |= static_cast<unsigned>(h - 'A' + 10);
                        else return false;
                    }
                    i += 4;
                    utf8(o, v);  // shortcut: surrogate pairs are not combined; markers are ASCII
                    break;
                }
                default: return false;
            }
        }
        return false;
    }
    bool lit(const char* w) {
        const size_t n = std::char_traits<char>::length(w);
        if (s.compare(i, n, w) != 0) return false;
        i += n;
        return true;
    }
    // Validates a JSON number; reports its text and whether it is a plain non-negative integer.
    bool num(std::string& tok, bool& nonNegInt) {
        const size_t b = i;
        bool neg = false, frac = false;
        if (i < s.size() && s[i] == '-') { neg = true; ++i; }
        if (i >= s.size() || s[i] < '0' || s[i] > '9') return false;
        if (s[i] == '0') ++i; else while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
        if (i < s.size() && s[i] == '.') {
            frac = true;
            if (++i >= s.size() || s[i] < '0' || s[i] > '9') return false;
            while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
        }
        if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
            frac = true;
            if (++i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
            if (i >= s.size() || s[i] < '0' || s[i] > '9') return false;
            while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
        }
        tok = s.substr(b, i - b);
        nonNegInt = !neg && !frac && tok.size() <= 15;
        return true;
    }
    struct Val { enum Kind { Other, Str, Int, Arr } kind = Other; std::string s; std::vector<std::string> strs; bool allStr = true; };
    // role: 0 = not harvested, 1 = the top-level object, 2 = its qualitySummary object.
    bool val(int depth, int role, Val& out) {
        ws();
        if (depth > 64 || i >= s.size()) return false;
        const char c = s[i];
        if (c == '{') {
            out.kind = Val::Other;
            ++i; ws();
            if (i < s.size() && s[i] == '}') { ++i; return true; }
            for (;;) {
                ws();
                std::string k;
                if (!str(k)) return false;
                ws();
                if (i >= s.size() || s[i] != ':') return false;
                ++i;
                if (role == 1 && k == "qualitySummary") { if (seenQS) return false; seenQS = true; }
                if (role == 2 && k == "markerList") { if (seenList) return false; seenList = true; }
                if (role == 2 && k == "elementsExported") { if (seenCount) return false; seenCount = true; }
                Val v;
                if (!val(depth + 1, role == 1 && k == "qualitySummary" ? 2 : 0, v)) return false;
                if (role == 2 && k == "markerList") {
                    f.haveList = v.kind == Val::Arr && v.allStr;
                    if (f.haveList) f.markers = std::move(v.strs);
                } else if (role == 2 && k == "elementsExported") {
                    f.haveCount = v.kind == Val::Int;
                    if (f.haveCount) f.count = std::atoll(v.s.c_str());
                }
                ws();
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == '}') { ++i; return true; }
                return false;
            }
        }
        if (c == '[') {
            out.kind = Val::Arr;
            ++i; ws();
            if (i < s.size() && s[i] == ']') { ++i; return true; }
            for (;;) {
                Val v;
                if (!val(depth + 1, 0, v)) return false;
                if (v.kind == Val::Str) out.strs.push_back(std::move(v.s)); else out.allStr = false;
                ws();
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == ']') { ++i; return true; }
                return false;
            }
        }
        if (c == '"') { out.kind = Val::Str; return str(out.s); }
        out.kind = Val::Other;
        if (c == 't') return lit("true");
        if (c == 'f') return lit("false");
        if (c == 'n') return lit("null");
        bool ni = false;
        if (!num(out.s, ni)) return false;
        if (ni) out.kind = Val::Int;
        return true;
    }
};
inline ManifestFields parseManifestFields(const std::string& text) {
    ManifestParser p(text);
    p.ws();
    ManifestParser::Val v;
    // The document must be an object: qualitySummary is only ever read from the top-level object.
    bool ok = p.i < text.size() && text[p.i] == '{' && p.val(0, 1, v);
    if (ok) { p.ws(); ok = p.i == text.size(); }
    p.f.ok = ok;
    if (!ok) p.f = ManifestFields{};
    return p.f;
}
// Marker rows of the "## 4. Accepted-Style Element Inventory" table: lines "| `marker` | ...".
inline std::vector<std::string> parseSheetMarkers(const std::string& text) {
    std::vector<std::string> out;
    const size_t at = text.find("## 4. Accepted-Style Element Inventory");
    if (at == std::string::npos) return out;
    std::istringstream in(text.substr(at));
    std::string line;
    std::getline(in, line);
    while (std::getline(in, line)) {
        if (line.rfind("## ", 0) == 0) break;
        if (line.rfind("| `", 0) != 0) continue;
        const size_t e = line.find('`', 3);
        if (e == std::string::npos) continue;
        const std::string m = line.substr(3, e - 3);
        if (validMarker(m)) out.push_back(m);
    }
    return out;
}

inline bool statefulCc(uint8_t cc) {
    return cc == 0 || cc == 32 || cc == 7 || cc == 11 || cc == 10 || cc == 64 || cc == 91 || cc == 93;
}
inline bool orderedCtl(const RawEv& e) {   // KSV-014 set (CCs + PC + PB)
    const uint8_t hi = e.status & 0xF0u;
    if (hi == 0xC0u || hi == 0xE0u) return true;
    if (hi != 0xB0u) return false;
    const uint8_t c = e.d1;
    return c == 0 || c == 32 || c == 1 || c == 7 || c == 10 || c == 11 || c == 64 || c == 71 || c == 74 ||
           c == 91 || c == 93;
}

inline void add(CheckResult& c, std::string sample, size_t cap = 8) {
    ++c.violation_count;
    if (sample.rfind("WARN:", 0) == 0) ++c.warn_violations;
    if (c.samples.size() < cap) c.samples.push_back(std::move(sample));
}

inline std::string jesc(std::string_view s) {
    std::string o;
    for (char ch : s) {
        const unsigned char u = static_cast<unsigned char>(ch);
        if (ch == '"') o += "\\\"";
        else if (ch == '\\') o += "\\\\";
        else if (u < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", u); o += b; }
        else o.push_back(ch);
    }
    return o;
}

struct ChState {
    int cc7 = 100, cc11 = 127, cc10 = 64, cc64 = 0, pb = 8192;
    int zero_origin = 0;   // 0 audible, 1 CC7/CC11==0 inherited from earlier element, 2 set at tick 0, 3 set mid-element (fade)
};

}  // namespace validator_detail

inline Result validateBytes(const uint8_t* data, size_t n, const Options& opt = {}) {
    using namespace validator_detail;
    Result R;
    R.checks.reserve(20);   // k1..k20 below hold references: no reallocation allowed
    auto mk = [&](const char* id, const char* name, const char* basis) -> CheckResult& {
        R.checks.push_back({});
        R.checks.back().id = id;
        R.checks.back().name = name;
        R.checks.back().basis = basis;
        return R.checks.back();
    };
    CheckResult& k1 = mk("KSV-001", "SMF Header", "PRIMARY_DOC_VERIFIED");
    CheckResult& k2 = mk("KSV-002", "Chunk & Event Purity", "PRIMARY_DOC_VERIFIED");
    CheckResult& k3 = mk("KSV-003", "PPQN Compatibility", "CODEBASE_VERIFIED/NEEDS_HARDWARE_VERIFICATION_ON_PA5X");
    CheckResult& k4 = mk("KSV-004", "Marker Grammar", "PRIMARY_DOC_VERIFIED");
    CheckResult& k5 = mk("KSV-005", "Marker Uniqueness & Monotonicity", "PRIMARY_DOC_VERIFIED");
    CheckResult& k6 = mk("KSV-006", "Mandatory Element Time Signature", "PRIMARY_DOC_VERIFIED");
    CheckResult& k7 = mk("KSV-007", "Bar-Boundary Quantization", "PRIMARY_DOC_VERIFIED/NEEDS_HARDWARE_VERIFICATION_ON_PA5X");
    CheckResult& k8 = mk("KSV-008", "Korg 8-Track Channel Map", "PRIMARY_DOC_VERIFIED");
    CheckResult& k9 = mk("KSV-009", "Chord-Event Pitch Guard (C-1..B-1)", "PRIMARY_DOC_VERIFIED");
    CheckResult& k10 = mk("KSV-010", "Note Lifecycle & Loop-End Closure", "PRIMARY_DOC_VERIFIED");
    CheckResult& k11 = mk("KSV-011", "Loop-End Sustain & Pitch Bend Reset", "CODEBASE_VERIFIED/PRIMARY_DOC_VERIFIED");
    CheckResult& k12 = mk("KSV-012", "Bank Select & Program Change Position/Order", "PRIMARY_DOC_VERIFIED");
    CheckResult& k13 = mk("KSV-013", "Same-Tick Differing Controller Conflict", "CODEBASE_VERIFIED");
    CheckResult& k14 = mk("KSV-014", "Same-Tick Controller-Before-NoteOn Order", "CODEBASE_VERIFIED");
    CheckResult& k15 = mk("KSV-015", "Initial Mix Sanity & Sequential CC11=0 Carry-Over", "CODEBASE_VERIFIED");
    CheckResult& k16 = mk("KSV-016", "Proprietary / Unsupported CC Hygiene", "CODEBASE_VERIFIED");
    CheckResult& k17 = mk("KSV-017", "Tempo Meta Sanity", "PRIMARY_DOC_VERIFIED/NEEDS_HARDWARE_VERIFICATION_ON_PA5X");
    CheckResult& k18 = mk("KSV-018", "Polyphony & Event Density Bounds", "PRIMARY_DOC_VERIFIED/ENGINEERING_BOUND");
    CheckResult& k19 = mk("KSV-019", "Core Section Completeness & Hardware Advisories", "PRIMARY_DOC_VERIFIED/NEEDS_HARDWARE_VERIFICATION_ON_PA5X");
    CheckResult& k20 = mk("KSV-020", "Bundle Sidecar Parity", "CODEBASE_VERIFIED");

    // ---- parse & KSV-001/002 -------------------------------------------------
    Parsed P;
    if (n > kMaxInputBytes) add(k1, "input larger than 16 MiB cap");
    else P = parseRaw(data, n);
    R.summary.smf_format = P.format;
    R.summary.track_count = static_cast<int>(P.mtrk_count);
    R.summary.ppqn = P.division;
    if (!P.header_ok) add(k1, "missing/short MThd header");
    else {
        if (P.header_len != 6) add(k1, "MThd length " + std::to_string(P.header_len) + " != 6");
        if (P.format != 0) add(k1, "SMF format " + std::to_string(P.format) + " (Format 0 required)");
        if (P.ntrks != 1) add(k1, "MThd ntrks " + std::to_string(P.ntrks) + " != 1");
        if (P.division == 0) add(k1, "division == 0");
        if (P.division & 0x8000u) add(k1, "SMPTE division");
        if (P.mtrk_count != 1) add(k1, "MTrk chunk count " + std::to_string(P.mtrk_count) + " != 1");
        if (P.truncated) add(k1, "truncated / malformed chunk or event data");
        if (P.trailing_bytes) add(k1, std::to_string(P.trailing_bytes) + " trailing bytes after last chunk");
    }
    if (P.unknown_chunks) add(k2, std::to_string(P.unknown_chunks) + " unknown non-MTrk chunk(s)");
    if (P.sysex) add(k2, std::to_string(P.sysex) + " SysEx event(s) in MTrk");
    if (P.system_bytes) add(k2, std::to_string(P.system_bytes) + " system common/realtime byte(s)");
    if (P.bad_data) add(k2, std::to_string(P.bad_data) + " data byte(s) > 0x7F or missing status");
    if (P.vlq_errors) add(k2, "VLQ longer than 4 bytes");
    if (P.header_ok && P.mtrk_count >= 1) {
        if (!P.eot_present) add(k2, "missing FF 2F 00 End of Track");
        else if (!P.eot_last) add(k2, "bytes after End of Track / EOT not at exact track end");
    }

    const uint32_t ppqn = P.division & 0x7FFFu;
    // ---- KSV-003 PPQN --------------------------------------------------------
    if (P.header_ok && ppqn != 0 && !(P.division & 0x8000u) && ppqn != 384) {
        add(k3, "division " + std::to_string(ppqn) + (ppqn > 480 ? " (> 480: e.g. 1920 passthrough; Pa5X native is 384)" : " != 384"));
    }

    // ---- elements from markers ----------------------------------------------
    struct El {
        std::string name;
        uint64_t start = 0, end = 0;
        std::vector<const RawEv*> ev;
    };
    std::vector<El> els;
    std::vector<const RawEv*> tempos;
    uint64_t firstMarkerTick = UINT64_MAX;
    for (const auto& e : P.ev) {
        if (e.kind == 1 && e.meta_type == 0x06) {
            if (firstMarkerTick == UINT64_MAX) firstMarkerTick = e.tick;
            els.push_back({e.text, e.tick, 0, {}});
        } else if (e.kind == 1 && e.meta_type == 0x51) tempos.push_back(&e);
    }
    for (size_t i = 0; i < els.size(); ++i) els[i].end = (i + 1 < els.size()) ? els[i + 1].start : P.eot_tick;
    uint32_t stray = 0;
    for (const auto& e : P.ev) {
        if (e.kind != 0) continue;
        if (els.empty() || e.tick < els.front().start) { ++stray; continue; }
        size_t lo = 0, hi = els.size();
        while (hi - lo > 1) { const size_t mid = (lo + hi) / 2; if (els[mid].start <= e.tick) lo = mid; else hi = mid; }
        // equal start ticks (zero-length elements): attach to the last one with that start
        els[lo].ev.push_back(&e);
    }
    R.summary.element_count = static_cast<uint32_t>(els.size());

    // ---- KSV-004/005 ---------------------------------------------------------
    {
        size_t valid = 0;
        std::set<std::string> seen;
        for (size_t i = 0; i < els.size(); ++i) {
            if (!validMarker(els[i].name)) add(k4, "invalid marker '" + els[i].name + "'");
            else ++valid;
            if (!seen.insert(els[i].name).second) add(k5, "duplicate marker '" + els[i].name + "'");
            if (i > 0 && els[i].start <= els[i - 1].start)
                add(k5, "marker '" + els[i].name + "' tick " + std::to_string(els[i].start) + " not after previous");
        }
        if (valid == 0 && P.header_ok) add(k4, "no valid Pa5X markers");
        if (stray) add(k5, std::to_string(stray) + " channel event(s) before the first marker");
        if (!els.empty() && P.eot_present && P.eot_tick <= els.back().start)
            add(k5, "last element has zero length (EOT at its marker tick)");
    }

    // ---- per-element analysis ------------------------------------------------
    std::array<ChState, 16> st{};
    std::array<int, 16> prev_end_cc11;
    prev_end_cc11.fill(-1);   // -1: no previous element
    bool haveTempo0 = false;
    uint32_t grandPoly = 0;
    uint64_t totalEvents = P.ev.size();
    std::set<std::string> present;
    double firstMpqn = 0;
    for (const auto* t : tempos) {
        if (t->text.size() == 3) {
            const double mpqn = double(uint8_t(t->text[0]) << 16 | uint8_t(t->text[1]) << 8 | uint8_t(t->text[2]));
            if (firstMpqn == 0) firstMpqn = mpqn;
        }
    }
    for (size_t ti = 0; ti < tempos.size(); ++ti) {
        const auto* t = tempos[ti];
        if (t->text.size() != 3) { add(k17, "malformed FF 51 payload"); continue; }
        const double mpqn = double(uint8_t(t->text[0]) << 16 | uint8_t(t->text[1]) << 8 | uint8_t(t->text[2]));
        const double bpm = mpqn > 0 ? 60000000.0 / mpqn : 0.0;
        if (ti == 0 && t->tick == 0) haveTempo0 = true;
        if (ti == 0) R.summary.tempo_bpm = bpm;
        if (bpm < 20.0 || bpm > 300.0) add(k17, "tempo " + std::to_string(bpm) + " BPM outside [20,300]");
        if (t->tick != 0) add(k17, "FF 51 after tick 0 at tick " + std::to_string(t->tick));
    }
    if (!haveTempo0) add(k17, "no FF 51 tempo at tick 0");

    for (size_t ei = 0; ei < els.size(); ++ei) {
        El& el = els[ei];
        ElementSummary S;
        S.marker = el.name;
        S.start_tick = el.start;
        S.length_ticks = el.end > el.start ? el.end - el.start : 0;
        present.insert(el.name);
        const char kind = el.name.empty() ? '?' : el.name[0];
        const bool is_ending = kind == 'e';

        // KSV-006/007: time signature
        int num = 0, den = 0;
        bool haveTs = false;
        for (const auto& e : P.ev) {
            if (e.kind == 1 && e.meta_type == 0x58 && e.tick == el.start && e.text.size() == 4) {
                haveTs = true;
                num = uint8_t(e.text[0]);
                const int dd = uint8_t(e.text[1]);
                den = dd <= 5 ? (1 << dd) : 0;
                break;
            }
        }
        if (!haveTs) add(k6, el.name + ": no FF 58 at element tick 0");
        else if (num < 1 || den == 0) add(k6, el.name + ": invalid time signature " + std::to_string(num) + "/" + std::to_string(den));
        S.meter = std::to_string(num) + "/" + std::to_string(den);
        if (haveTs && num >= 1 && den != 0) {
            const uint64_t num_t = uint64_t{ppqn} * 4u * uint64_t(num);
            if (num_t % uint64_t(den) != 0) add(k7, el.name + ": barTicks not integral");
            else {
                const uint64_t bar = num_t / uint64_t(den);
                if (S.length_ticks == 0 || (bar && S.length_ticks % bar != 0))
                    add(k7, el.name + ": length " + std::to_string(S.length_ticks) + " not a whole number of bars (" + std::to_string(bar) + ")");
                else {
                    S.bars = static_cast<uint32_t>(S.length_ticks / bar);
                    if (el.name == "br" && S.bars > 1) add(k7, "br is " + std::to_string(S.bars) + " bars (must be 1)");
                    else if (el.name != "br" && S.bars > 32) {
                        // WARN-level: recorded below via sample prefix
                        add(k7, "WARN:" + el.name + " is " + std::to_string(S.bars) + " bars (> 32)");
                    }
                }
            }
        }

        // per-element channel analysis
        struct ChAcc {
            std::map<int, int> open;                 // pitch -> on tick
            bool any_note = false;
            bool tick0_cc7 = false, tick0_cc11 = false, tick0_vs = false;
            int cc0_n = 0, cc32_n = 0, pc_n = 0;
            int cc0_idx = -1, cc32_idx = -1, pc_idx = -1, first_note_idx = -1;
            double max_gain = 0.0;
            bool carried_in_low_cc11 = false;
        };
        std::array<ChAcc, 16> acc{};
        // carried-in state for leakage detection
        for (int c = 0; c < 16; ++c) {
            acc[c].carried_in_low_cc11 = prev_end_cc11[c] >= 0 && prev_end_cc11[c] < 64;
            S.entry_cc11[c] = st[c].cc11;
        }
        std::map<std::pair<int, uint64_t>, std::vector<const RawEv*>> by_tick_ch;  // (ch,tick)
        std::array<std::vector<std::pair<uint64_t, int>>, 16> poly_edges;
        int idx = 0;
        // mark carry-over provenance at element entry
        for (int c = 0; c < 16; ++c) st[c].zero_origin = (st[c].cc7 == 0 || st[c].cc11 == 0) ? 1 : 0;
        auto retag = [&](ChState& s2, uint64_t rel) {
            const bool z = s2.cc7 == 0 || s2.cc11 == 0;
            if (!z) s2.zero_origin = 0;
            else if (s2.zero_origin == 0) s2.zero_origin = rel == 0 ? 2 : 3;
        };
        std::set<std::string> nrpn_ch;
        for (const RawEv* e : el.ev) {
            const uint8_t hi = e->status & 0xF0u;
            const int ch = e->status & 0x0Fu;
            const uint64_t rel = e->tick - el.start;
            const std::string where = el.name + " ch" + std::to_string(ch) + " t" + std::to_string(rel);
            ++idx;
            if (ch < 8) { add(k8, where + ": channel-voice event on channel " + std::to_string(ch + 1)); }
            if (rel >= S.length_ticks && S.length_ticks > 0) add(k10, where + ": event at/after element end");
            auto& A = acc[ch];
            by_tick_ch[{ch, e->tick}].push_back(e);
            if (hi == 0x90u && e->d2 > 0) {
                ++S.note_on_count;
                ++R.summary.total_note_on;
                A.any_note = true;
                if (A.first_note_idx < 0) A.first_note_idx = idx;
                if ((ch == 8 || ch >= 11) && e->d1 <= 11) add(k9, where + ": NoteOn pitch " + std::to_string(e->d1) + " (chord-event range)");
                if (S.length_ticks > 0 && rel == S.length_ticks - 1) add(k10, where + ": NoteOn on the last tick");
                if (A.open.count(e->d1)) add(k10, where + ": overlapping NoteOn pitch " + std::to_string(e->d1));
                A.open[e->d1] = static_cast<int>(rel);
                poly_edges[ch].push_back({rel, +1});
                const auto& s = st[ch];
                const double gain = (s.cc7 / 127.0) * (s.cc11 / 127.0) * (e->d2 / 127.0);
                A.max_gain = std::max(A.max_gain, gain);
                if (s.zero_origin == 1 || s.zero_origin == 2) {
                    ++R.summary.silent_cc11_carry_over_notes;
                    add(k15, where + ": NoteOn sounds under CC7/CC11 == 0 " +
                                 (s.zero_origin == 1 ? "inherited from an earlier element" : "set at element tick 0"));
                } else if (s.zero_origin == 3) ++R.summary.in_section_fade_zero_notes;
            } else if (hi == 0x80u || (hi == 0x90u && e->d2 == 0)) {
                auto it = A.open.find(e->d1);
                if (it == A.open.end()) add(k10, where + ": orphan NoteOff pitch " + std::to_string(e->d1));
                else {
                    if (static_cast<uint64_t>(it->second) == rel) add(k10, where + ": zero-length note pitch " + std::to_string(e->d1));
                    A.open.erase(it);
                    poly_edges[ch].push_back({rel, -1});
                }
            } else if (hi == 0xB0u) {
                const uint8_t cc = e->d1;
                auto& s = st[ch];
                if (cc == 0) { ++A.cc0_n; if (A.cc0_idx < 0) A.cc0_idx = idx; if (rel != 0) add(k12, where + ": CC0 not at element tick 0"); }
                if (cc == 32) { ++A.cc32_n; if (A.cc32_idx < 0) A.cc32_idx = idx; if (rel != 0) add(k12, where + ": CC32 not at element tick 0"); }
                if (cc == 7) { s.cc7 = e->d2; if (rel == 0) A.tick0_cc7 = true; retag(s, rel); }
                if (cc == 11) { s.cc11 = e->d2; if (rel == 0) A.tick0_cc11 = true; retag(s, rel); }
                if (cc == 10) s.cc10 = e->d2;
                if (cc == 64) s.cc64 = e->d2;
                if (cc == 98 || cc == 99) { add(k16, where + ": NRPN CC" + std::to_string(cc)); nrpn_ch.insert(std::to_string(ch)); }
                else if (cc == 94) add(k16, where + ": XG variation send CC94");
                else if ((cc == 6 || cc == 38) && nrpn_ch.count(std::to_string(ch))) add(k16, where + ": NRPN data CC" + std::to_string(cc));
            } else if (hi == 0xC0u) {
                ++A.pc_n; if (A.pc_idx < 0) A.pc_idx = idx;
                if (rel != 0) add(k12, where + ": PC not at element tick 0");
                if (rel == 0) A.tick0_vs = true;
            } else if (hi == 0xE0u) {
                st[ch].pb = e->d1 | (e->d2 << 7);
            }
        }
        // KSV-010 hanging notes
        for (int c = 0; c < 16; ++c) {
            if (!acc[c].open.empty()) {
                R.summary.hanging_note_count += static_cast<uint32_t>(acc[c].open.size());
                add(k10, el.name + " ch" + std::to_string(c) + ": " + std::to_string(acc[c].open.size()) + " hanging note(s) at element end");
            }
        }
        // per (ch,tick) groups: KSV-013 conflicts, KSV-014 order
        for (const auto& [key, list] : by_tick_ch) {
            const int ch = std::get<0>(key);
            const uint64_t rel = std::get<1>(key) - el.start;
            std::map<std::string, std::set<int>> vals;
            bool noteSeen = false;
            for (const RawEv* e : list) {
                const uint8_t hi = e->status & 0xF0u;
                if (hi == 0xB0u && statefulCc(e->d1)) vals["CC" + std::to_string(e->d1)].insert(e->d2);
                if (hi == 0xC0u) vals["PC"].insert(e->d1);
                if (hi == 0x90u && e->d2 > 0) noteSeen = true;
                else if (noteSeen && orderedCtl(*e)) {
                    ++R.summary.cc_after_note_on_count;
                    add(k14, el.name + " ch" + std::to_string(ch) + " t" + std::to_string(rel) + ": controller after NoteOn at same tick");
                }
            }
            bool bad = false;
            for (const auto& [name, s] : vals) if (s.size() > 1) { bad = true; add(k13, el.name + " ch" + std::to_string(ch) + " t" + std::to_string(rel) + ": differing " + name + " values"); }
            if (bad) ++R.summary.same_tick_cc_conflict_groups;
        }
        // per channel: KSV-012 order, KSV-015 leakage/init, polyphony
        std::vector<std::pair<uint64_t, int>> all_edges;
        for (int c = 0; c < 16; ++c) {
            auto& A = acc[c];
            if (A.cc0_n > 1 || A.cc32_n > 1 || A.pc_n > 1) add(k12, el.name + " ch" + std::to_string(c) + ": duplicate CC0/CC32/PC");
            if (A.pc_n > 0) {
                if (A.cc0_n == 0 || A.cc32_n == 0) add(k12, el.name + " ch" + std::to_string(c) + ": PC without preceding CC0 and CC32");
                else if (!(A.cc0_idx < A.cc32_idx && A.cc32_idx < A.pc_idx)) add(k12, el.name + " ch" + std::to_string(c) + ": order must be CC0 -> CC32 -> PC");
            }
            if (A.first_note_idx >= 0) {
                for (int i : {A.cc0_idx, A.cc32_idx, A.pc_idx})
                    if (i > A.first_note_idx) { add(k12, el.name + " ch" + std::to_string(c) + ": Bank/PC after first NoteOn"); break; }
            }
            if (A.any_note) {
                S.active_channels.push_back(c);
                if (A.tick0_vs) S.tick0_voice_select_channels.push_back(c);
                else add(k19, el.name + " ch" + std::to_string(c) + ": note-bearing track without tick-0 Bank/PC (UNRESOLVED?)");
                if (!is_ending && !A.tick0_cc11 && A.carried_in_low_cc11)
                    { ++R.summary.silent_cc11_carry_over_notes; add(k15, el.name + " ch" + std::to_string(c) + ": no tick-0 CC11 after a previous element ended with CC11 < 64"); }
                if (!A.tick0_cc7 || !A.tick0_cc11) add(k15, "WARN:" + el.name + " ch" + std::to_string(c) + ": no explicit tick-0 CC7/CC11 init");
                if (A.max_gain < 0.05) add(k15, "WARN:" + el.name + " ch" + std::to_string(c) + ": near-silent by MIDI-controller heuristic (not measured loudness)");
            }
            // end state
            S.ending_cc11[c] = st[c].cc11;
            if (st[c].cc64 >= 64) { S.ending_cc64_open.push_back(c); ++R.summary.unclosed_sustain_channels; add(k11, el.name + " ch" + std::to_string(c) + ": CC64 >= 64 at element end"); }
            if (st[c].pb != 8192) {
                S.ending_pb_non_center.push_back(c);
                add(k11, std::string(is_ending ? "WARN:" : "") + el.name + " ch" + std::to_string(c) + ": Pitch Bend " + std::to_string(st[c].pb) + " != 8192 at element end");
            }
            prev_end_cc11[c] = st[c].cc11;
            // polyphony
            auto& ed = poly_edges[c];
            std::stable_sort(ed.begin(), ed.end(), [](auto& a, auto& b) { return a.first != b.first ? a.first < b.first : a.second < b.second; });
            int cur = 0, peak = 0;
            for (auto& [t, d] : ed) { cur += d; peak = std::max(peak, cur); }
            const int lim = (c == 9) ? 24 : 16;
            if (peak > lim) add(k18, "WARN:" + el.name + " ch" + std::to_string(c) + ": polyphony " + std::to_string(peak) + " > " + std::to_string(lim));
            all_edges.insert(all_edges.end(), ed.begin(), ed.end());
        }
        std::stable_sort(all_edges.begin(), all_edges.end(), [](auto& a, auto& b) { return a.first != b.first ? a.first < b.first : a.second < b.second; });
        { int cur = 0, peak = 0; for (auto& [t, d] : all_edges) { cur += d; peak = std::max(peak, cur); } S.max_polyphony = static_cast<uint32_t>(peak); }
        grandPoly = std::max(grandPoly, S.max_polyphony);
        if (S.max_polyphony > 128) { add(k18, el.name + ": total polyphony " + std::to_string(S.max_polyphony) + " > 128"); }
        else if (S.max_polyphony > 64) add(k18, "WARN:" + el.name + ": total polyphony " + std::to_string(S.max_polyphony) + " > 64");
        // density
        if (firstMpqn > 0 && ppqn > 0 && S.length_ticks > 0) {
            const double secs = (double(S.length_ticks) / ppqn) * (firstMpqn / 1e6);
            if (secs > 0 && el.ev.size() / secs > 2000.0) add(k18, "WARN:" + el.name + ": event rate " + std::to_string(int(el.ev.size() / secs)) + "/s > 2000");
        }
        // KSV-019 advisories
        if (el.name == "br") add(k19, "WARN:br present (Break import needs hardware verification)");
        if (el.name.rfind("i3", 0) == 0) add(k19, "WARN:" + el.name + " present (Intro 3 / Count-In semantics need hardware verification)");
        if (kind == 'v') {
            bool bass = false, drum = false;
            for (int c : S.active_channels) { bass = bass || c == 8; drum = drum || c == 9; }
            if (!bass || !drum) add(k19, "WARN:" + el.name + " lacks " + std::string(!bass ? "Bass " : "") + (!drum ? "Drum" : "") + " notes");
        }
        R.elements.push_back(std::move(S));
    }
    R.summary.max_simultaneous_polyphony = grandPoly;
    if (totalEvents > 500000) add(k18, "WARN:total event count " + std::to_string(totalEvents) + " > 500000");

    // KSV-019 completeness lists
    const char* canon[] = {"i1", "i2", "i3", "v1", "v2", "v3", "v4", "f1", "f2", "f3", "f4", "e1", "e2", "e3", "br"};
    for (const char* c : canon) {
        bool any = false;
        for (const auto& m : present) if (m.rfind(c, 0) == 0) any = true;
        (any ? R.present_elements : R.missing_elements).push_back(c);
    }

    // KSV-020 bundle parity
    if (opt.have_bundle) {
        std::vector<std::string> smf;
        for (const auto& el : els) if (validMarker(el.name)) smf.push_back(el.name);
        const std::set<std::string> want(smf.begin(), smf.end());
        auto compare = [&](const std::vector<std::string>& got, const std::string& where) {
            const std::set<std::string> have(got.begin(), got.end());
            if (got.size() != smf.size() || have != want) {
                for (const auto& m : want) if (!have.count(m)) add(k20, "marker '" + m + "' missing from " + where);
                for (const auto& m : have) if (!want.count(m)) add(k20, "marker '" + m + "' in " + where + " is not in the SMF");
                if (got.size() != smf.size()) add(k20, where + " lists " + std::to_string(got.size()) + " markers, SMF has " + std::to_string(smf.size()));
            }
        };
        const auto mf = validator_detail::parseManifestFields(opt.manifest_text);
        if (!mf.ok) add(k20, "manifest.json is not valid JSON");
        else if (!mf.haveList) add(k20, "manifest.json has no markerList array");
        else {
            compare(mf.markers, "manifest.json markerList");
            if (!mf.haveCount) add(k20, "manifest.json has no integer elementsExported");
            else if (mf.count != static_cast<long long>(smf.size()))
                add(k20, "manifest.json elementsExported " + std::to_string(mf.count) + " != SMF elements " + std::to_string(smf.size()));
        }
        compare(validator_detail::parseSheetMarkers(opt.style_edit_sheet_text), "style_edit_sheet.md inventory");
    } else {
        k20.applicable = false;
        k20.samples.push_back("not requested (no bundle supplied)");
    }

    // ---- statuses ------------------------------------------------------------
    auto isWarnSample = [](const std::string& s) { return s.rfind("WARN:", 0) == 0; };
    auto finalize = [&](CheckResult& c, bool warnOnly, bool mixed) {
        if (c.violation_count == 0) { c.status = "PASS"; return; }
        if (warnOnly) { c.status = "WARN"; return; }
        if (!mixed) { c.status = "FAIL"; return; }
        c.status = (c.warn_violations == c.violation_count) ? "WARN" : "FAIL";
    };
    for (auto* c : {&k1, &k2, &k4, &k5, &k6, &k8, &k9, &k10, &k12, &k13, &k14, &k20}) finalize(*c, false, false);
    finalize(k3, true, false);
    finalize(k7, false, true);
    finalize(k11, false, true);
    finalize(k15, false, true);
    finalize(k16, !opt.strict, false);
    finalize(k17, true, false);
    finalize(k18, false, true);
    finalize(k19, true, false);
    // strip the internal "WARN:" tag from samples (status already carries severity)
    for (auto& c : R.checks) for (auto& s : c.samples) if (isWarnSample(s)) s = "[warn] " + s.substr(5);
    for (const auto& c : R.checks) {
        if (c.status == "FAIL") ++R.summary.fail_count;
        else if (c.status == "WARN") ++R.summary.warn_count;
        else ++R.summary.pass_count;
    }
    R.verdict = R.summary.fail_count ? "FAIL" : (R.summary.warn_count ? "WARN" : "PASS");
    return R;
}

inline Result validateBytes(const std::vector<uint8_t>& b, const Options& opt = {}) {
    return validateBytes(b.data(), b.size(), opt);
}

// Schema "aiarranger-pa5x-smf-validation/1". `input_sha256` is supplied by the caller (no hashing here).
inline std::string toJson(const Result& r, std::string_view input_file, std::string_view input_sha256,
                          uint64_t input_size) {
    using validator_detail::jesc;
    std::ostringstream o;
    o << "{\n  \"schema\": \"aiarranger-pa5x-smf-validation/1\",\n"
      << "  \"validationScope\": \"OFFLINE_SMF0_PA5X_SPEC_COMPLIANCE\",\n"
      << "  \"hardwareVerified\": false,\n  \"l3Status\": \"NOT_TESTED\",\n"
      << "  \"inputFile\": \"" << jesc(input_file) << "\",\n"
      << "  \"inputSha256\": \"" << jesc(input_sha256) << "\",\n"
      << "  \"inputSizeBytes\": " << input_size << ",\n"
      << "  \"verdict\": \"" << r.verdict << "\",\n  \"summary\": {\n";
    const auto& s = r.summary;
    o << "    \"failCount\": " << s.fail_count << ", \"warnCount\": " << s.warn_count << ", \"passCount\": " << s.pass_count
      << ",\n    \"smfFormat\": " << s.smf_format << ", \"trackCount\": " << s.track_count << ", \"ppqn\": " << s.ppqn
      << ", \"tempoBpm\": " << s.tempo_bpm << ", \"elementCount\": " << s.element_count
      << ",\n    \"totalNoteOn\": " << s.total_note_on << ", \"maxSimultaneousPolyphony\": " << s.max_simultaneous_polyphony
      << ", \"sameTickCcConflictGroups\": " << s.same_tick_cc_conflict_groups
      << ",\n    \"ccAfterNoteOnCount\": " << s.cc_after_note_on_count
      << ", \"silentCc11CarryOverNotes\": " << s.silent_cc11_carry_over_notes
      << ", \"inSectionFadeZeroNotes\": " << s.in_section_fade_zero_notes
      << ", \"hangingNoteCount\": " << s.hanging_note_count
      << ", \"unclosedSustainChannels\": " << s.unclosed_sustain_channels << "\n  },\n  \"checks\": [\n";
    for (size_t i = 0; i < r.checks.size(); ++i) {
        const auto& c = r.checks[i];
        o << "    {\"id\": \"" << c.id << "\", \"name\": \"" << jesc(c.name) << "\", \"status\": \"" << c.status
          << "\", \"epistemicBasis\": \"" << c.basis << "\", \"applicable\": " << (c.applicable ? "true" : "false")
          << ", \"violationCount\": " << c.violation_count << ", \"samples\": [";
        for (size_t j = 0; j < c.samples.size(); ++j) o << (j ? ", " : "") << "\"" << jesc(c.samples[j]) << "\"";
        o << "]}" << (i + 1 < r.checks.size() ? "," : "") << "\n";
    }
    o << "  ],\n  \"presentElements\": [";
    for (size_t i = 0; i < r.present_elements.size(); ++i) o << (i ? ", " : "") << "\"" << r.present_elements[i] << "\"";
    o << "],\n  \"missingElements\": [";
    for (size_t i = 0; i < r.missing_elements.size(); ++i) o << (i ? ", " : "") << "\"" << r.missing_elements[i] << "\"";
    o << "],\n  \"elements\": [\n";
    for (size_t i = 0; i < r.elements.size(); ++i) {
        const auto& e = r.elements[i];
        o << "    {\"marker\": \"" << jesc(e.marker) << "\", \"startTick\": " << e.start_tick << ", \"lengthTicks\": "
          << e.length_ticks << ", \"bars\": " << e.bars << ", \"meter\": \"" << e.meter << "\", \"noteOnCount\": "
          << e.note_on_count << ", \"maxPolyphony\": " << e.max_polyphony << ", \"activeChannels\": [";
        for (size_t j = 0; j < e.active_channels.size(); ++j) o << (j ? ", " : "") << e.active_channels[j];
        o << "], \"endingCc64Open\": [";
        for (size_t j = 0; j < e.ending_cc64_open.size(); ++j) o << (j ? ", " : "") << e.ending_cc64_open[j];
        o << "], \"endingPitchBendNonCenter\": [";
        for (size_t j = 0; j < e.ending_pb_non_center.size(); ++j) o << (j ? ", " : "") << e.ending_pb_non_center[j];
        o << "]}" << (i + 1 < r.elements.size() ? "," : "") << "\n";
    }
    o << "  ]\n}\n";
    return o.str();
}

}  // namespace ai_arranger::exporters::korg::validator

#endif  // AI_ARRANGER_EXPORTERS_KORG_PA5X_SMF_VALIDATOR_H
