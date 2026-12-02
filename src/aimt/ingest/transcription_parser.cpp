#include "ingest/transcription_parser.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <set>

#include "exporters/korg/korg_style_smf.h"

namespace ai_arranger::aimt::ingest {
namespace {

namespace korg = ai_arranger::exporters::korg;

void appendUtf8(std::string& o, uint32_t c) {
    if (c < 0x80) o.push_back(char(c));
    else if (c < 0x800) { o.push_back(char(0xC0 | c >> 6)); o.push_back(char(0x80 | (c & 0x3F))); }
    else if (c < 0x10000) { o.push_back(char(0xE0 | c >> 12)); o.push_back(char(0x80 | (c >> 6 & 0x3F))); o.push_back(char(0x80 | (c & 0x3F))); }
    else { o.push_back(char(0xF0 | c >> 18)); o.push_back(char(0x80 | (c >> 12 & 0x3F))); o.push_back(char(0x80 | (c >> 6 & 0x3F))); o.push_back(char(0x80 | (c & 0x3F))); }
}

// Strict UTF-8 (no overlongs, no surrogates, <= U+10FFFF).
bool validUtf8(const std::string& s) {
    for (std::size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        const std::size_t n = c < 0x80 ? 1 : (c >= 0xC2 && c <= 0xDF) ? 2 : (c >= 0xE0 && c <= 0xEF) ? 3 : (c >= 0xF0 && c <= 0xF4) ? 4 : 0;
        if (!n || i + n > s.size()) return false;
        uint32_t cp = n == 1 ? c : n == 2 ? c & 0x1F : n == 3 ? c & 0x0F : c & 0x07;
        for (std::size_t k = 1; k < n; ++k) {
            const unsigned char cc = static_cast<unsigned char>(s[i + k]);
            if ((cc & 0xC0) != 0x80) return false;
            cp = cp << 6 | (cc & 0x3F);
        }
        if ((n == 3 && cp < 0x800) || (n == 4 && (cp < 0x10000 || cp > 0x10FFFF)) || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
        i += n;
    }
    return true;
}

struct Fail { std::string msg; };   // internal control flow only; caught in parseAimtTranscriptionV1

// Pass 1: strict RFC 8259 syntax + depth bound, no allocation. Pass 2 (Reader) can then assume well-formedness.
class Syntax {
public:
    explicit Syntax(std::string_view s) : s_(s) {}
    void run() {
        ws();
        value(1);
        ws();
        if (i_ != s_.size()) fail("trailing garbage");
    }
private:
    std::string_view s_;
    std::size_t i_ = 0;
    [[noreturn]] void fail(const std::string& m) const { throw Fail{"syntax error at byte " + std::to_string(i_) + ": " + m}; }
    void ws() { while (i_ < s_.size() && (s_[i_] == ' ' || s_[i_] == '\t' || s_[i_] == '\n' || s_[i_] == '\r')) ++i_; }
    bool lit(std::string_view w) { if (s_.substr(i_, w.size()) == w) { i_ += w.size(); return true; } return false; }
    void value(int depth) {
        if (i_ >= s_.size()) fail("unexpected end");
        const char c = s_[i_];
        if (c == '{' || c == '[') {
            if (depth > kMaxJsonDepth) fail("nesting depth exceeds " + std::to_string(kMaxJsonDepth));
            const char close = c == '{' ? '}' : ']';
            ++i_; ws();
            if (i_ < s_.size() && s_[i_] == close) { ++i_; return; }
            for (;;) {
                ws();
                if (c == '{') { string(); ws(); if (i_ >= s_.size() || s_[i_] != ':') fail("expected ':'"); ++i_; ws(); }
                value(depth + 1);
                ws();
                if (i_ < s_.size() && s_[i_] == ',') { ++i_; continue; }
                if (i_ < s_.size() && s_[i_] == close) { ++i_; return; }
                fail("expected ',' or closing bracket");
            }
        } else if (c == '"') string();
        else if (c == '-' || (c >= '0' && c <= '9')) number();
        else if (!(lit("true") || lit("false") || lit("null"))) fail("unexpected token (NaN/Infinity are not JSON)");
    }
    void string() {
        if (i_ >= s_.size() || s_[i_] != '"') fail("expected string");
        for (++i_; i_ < s_.size(); ++i_) {
            const unsigned char c = static_cast<unsigned char>(s_[i_]);
            if (c == '"') { ++i_; return; }
            if (c < 0x20) fail("control character in string");
            if (c == '\\') {
                if (++i_ >= s_.size()) break;
                const char e = s_[i_];
                if (e == 'u') {
                    for (int k = 0; k < 4; ++k)
                        if (++i_ >= s_.size() || !std::isxdigit(static_cast<unsigned char>(s_[i_]))) fail("bad \\u escape");
                } else if (std::string_view("\"\\/bfnrt").find(e) == std::string_view::npos) fail("bad escape");
            }
        }
        fail("unterminated string");
    }
    void number() {
        if (s_[i_] == '-') ++i_;
        if (i_ >= s_.size()) fail("bad number");
        if (s_[i_] == '0') ++i_;
        else if (s_[i_] >= '1' && s_[i_] <= '9') while (i_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[i_]))) ++i_;
        else fail("bad number");
        if (i_ < s_.size() && s_[i_] == '.') {
            if (++i_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[i_]))) fail("bad fraction");
            while (i_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[i_]))) ++i_;
        }
        if (i_ < s_.size() && (s_[i_] == 'e' || s_[i_] == 'E')) {
            if (++i_ < s_.size() && (s_[i_] == '+' || s_[i_] == '-')) ++i_;
            if (i_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[i_]))) fail("bad exponent");
            while (i_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[i_]))) ++i_;
        }
    }
};

// Pass 2: schema-driven reader. Unknown/duplicate keys fail at the key.
class Reader {
public:
    explicit Reader(std::string_view s) : s_(s) {}
    [[noreturn]] void fail(const std::string& m) const { throw Fail{m}; }
    void ws() { while (i_ < s_.size() && (s_[i_] == ' ' || s_[i_] == '\t' || s_[i_] == '\n' || s_[i_] == '\r')) ++i_; }
    bool peek(char c) { ws(); return i_ < s_.size() && s_[i_] == c; }
    void expect(char c, const char* what) { if (!peek(c)) fail(std::string("expected ") + what); ++i_; }

    // fields: key -> reader for that value. `required` keys must all be seen.
    using Fields = std::vector<std::pair<std::string_view, std::function<void()>>>;
    void object(const char* ctx, const Fields& fields, const std::set<std::string_view>& required) {
        expect('{', (std::string("object for ") + ctx).c_str());
        std::set<std::string> seen;
        if (!peek('}')) {
            for (;;) {
                const std::string k = str();
                expect(':', "':'");
                if (!seen.insert(k).second) fail(std::string("duplicate key '") + k + "' in " + ctx);
                const auto it = std::find_if(fields.begin(), fields.end(), [&](const auto& f) { return f.first == k; });
                if (it == fields.end()) fail(std::string("unknown key '") + k + "' in " + ctx);
                it->second();
                if (peek(',')) { ++i_; continue; }
                break;
            }
        }
        expect('}', "'}'");
        for (auto r : required) if (!seen.count(std::string(r))) fail(std::string("missing key '") + std::string(r) + "' in " + ctx);
    }
    void array(const char* ctx, const std::function<void()>& elem) {
        expect('[', (std::string("array for ") + ctx).c_str());
        if (!peek(']')) {
            for (;;) {
                elem();
                if (peek(',')) { ++i_; continue; }
                break;
            }
        }
        expect(']', "']'");
    }
    // Schema string: decoded with the full RFC 8259 escape set, then U+0000 is refused (see parser.h).
    std::string str() {
        std::string v = decode();
        if (v.find('\0') != std::string::npos) fail("embedded U+0000 (NUL) is not allowed in aimt_transcription_v1 string fields");
        return v;
    }
    // Generic JSON string decoder; length-aware, so U+0000 decodes to a real NUL byte.
    std::string decode() {
        ws();
        if (i_ >= s_.size() || s_[i_] != '"') fail("expected string");
        std::string out;
        for (++i_; s_[i_] != '"'; ++i_) {   // pass 1 guarantees termination and valid escapes
            if (s_[i_] != '\\') { out.push_back(s_[i_]); continue; }
            const char e = s_[++i_];
            switch (e) {
                case 'n': out.push_back('\n'); break;
                case 't': out.push_back('\t'); break;
                case 'r': out.push_back('\r'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'u': {
                    auto hex4 = [&](std::size_t at) -> long {
                        if (at + 4 > s_.size()) return -1;
                        long v = 0;
                        for (std::size_t k = 0; k < 4; ++k) {
                            const char h = s_[at + k];
                            const int d = h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : h >= 'A' && h <= 'F' ? h - 'A' + 10 : -1;
                            if (d < 0) return -1;
                            v = v * 16 + d;
                        }
                        return v;
                    };
                    long cp = hex4(i_ + 1);
                    if (cp < 0) fail("bad \\u escape");
                    i_ += 4;
                    if (cp >= 0xD800 && cp <= 0xDBFF) {   // high surrogate: must be followed by \uDC00..DFFF
                        const long lo = (i_ + 2 < s_.size() && s_[i_ + 1] == '\\' && s_[i_ + 2] == 'u') ? hex4(i_ + 3) : -1;
                        if (lo < 0xDC00 || lo > 0xDFFF) fail("lone high surrogate in string");
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        i_ += 6;
                    } else if (cp >= 0xDC00 && cp <= 0xDFFF) fail("lone low surrogate in string");
                    appendUtf8(out, uint32_t(cp));
                    break;
                }
                default: out.push_back(e);
            }
            if (out.size() > 4096) fail("string too long");
        }
        ++i_;
        if (out.size() > 4096) fail("string too long");
        if (!validUtf8(out)) fail("string is not valid UTF-8");
        return out;
    }
    // Integer token only ("1.0" and "1e3" are wrong types).
    int64_t integer(const char* what, int64_t lo, int64_t hi) {
        ws();
        const std::size_t b = i_;
        if (i_ < s_.size() && s_[i_] == '-') ++i_;
        while (i_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[i_]))) ++i_;
        if (i_ == b || (i_ < s_.size() && (s_[i_] == '.' || s_[i_] == 'e' || s_[i_] == 'E')))
            fail(std::string(what) + ": expected integer");
        int64_t v = 0;
        const auto r = std::from_chars(s_.data() + b, s_.data() + i_, v);
        if (r.ec != std::errc() || r.ptr != s_.data() + i_) fail(std::string(what) + ": integer overflow");
        if (v < lo || v > hi) fail(std::string(what) + " out of range");
        return v;
    }
    double real(const char* what, double lo, double hi) {
        ws();
        const std::size_t b = i_;
        while (i_ < s_.size() && std::string_view("+-0123456789.eE").find(s_[i_]) != std::string_view::npos) ++i_;
        if (i_ == b) fail(std::string(what) + ": expected number");
        const std::string tok(s_.substr(b, i_ - b));
        errno = 0;
        char* endp = nullptr;
        const double v = std::strtod(tok.c_str(), &endp);
        if (errno == ERANGE) fail(std::string(what) + ": number out of range (overflow/underflow)");
        if (endp != tok.c_str() + tok.size() || !std::isfinite(v)) fail(std::string(what) + ": not finite");
        if (v < lo || v > hi) fail(std::string(what) + " out of range");
        return v;
    }
    bool boolean(const char* what) {
        ws();
        if (s_.substr(i_, 4) == "true") { i_ += 4; return true; }
        if (s_.substr(i_, 5) == "false") { i_ += 5; return false; }
        fail(std::string(what) + ": expected boolean");
    }
    void end() { ws(); if (i_ != s_.size()) fail("trailing garbage"); }
private:
    std::string_view s_;
    std::size_t i_ = 0;
};

uint8_t channelForRole(const std::string& r) {
    if (r == "BASS") return korg::kBassCh;
    if (r == "DRUM") return korg::kDrumCh;
    if (r == "PERC") return korg::kPercCh;
    if (r.size() == 4 && r.compare(0, 3, "ACC") == 0 && r[3] >= '1' && r[3] <= '5')
        return uint8_t(korg::kAcc1Ch + (r[3] - '1'));
    return 0xFF;
}

AimtTranscription readDoc(std::string_view json) {
    Reader R(json);
    AimtTranscription t;
    bool have_ppqn = false;
    struct Raw { std::string role; AimtTrack tr; };
    int64_t sig_n = 0, sig_d = 0;
    bool have_tempo = false, have_sig = false;
    auto strField = [&](std::string& dst) { return [&R, &dst] { dst = R.str(); }; };
    auto skipStrings = [&](const char* c) { return [&R, c] { R.array(c, [&R] { R.str(); }); }; };
    auto ignoreNum = [&R](const char* w, double lo, double hi) { return [&R, w, lo, hi] { R.real(w, lo, hi); }; };

    R.object("document", {
        {"schema", [&] { if (R.str() != "aimt_transcription_v1") R.fail("schema must equal \"aimt_transcription_v1\""); }},
        {"ppqn", [&] { t.ppqn = uint32_t(R.integer("ppqn", kMinPpqn, kMaxPpqn)); have_ppqn = true; }},
        {"producer", [&] {
            R.object("producer", {
                {"name", strField(t.producer)},
                {"version", [&] { R.str(); }},
                {"models", [&] {
                    R.array("models", [&] {
                        R.object("model", {{"id", [&] { R.str(); }}, {"licence", [&] { R.str(); }}, {"sha256", [&] { R.str(); }}}, {});
                    });
                }}}, {});
        }},
        {"source", [&] {
            R.object("source", {
                {"stem", strField(t.source_stem)},
                {"sha256", strField(t.source_sha256)},
                {"sample_rate", [&] { R.integer("sample_rate", 1, 1000000); }},
                {"duration_s", ignoreNum("duration_s", 0, 1e9)},
                {"rights_attestation", [&] { const auto v = R.str(); if (v != "owner" && v != "licensed") R.fail("rights_attestation must be owner|licensed"); }}}, {});
        }},
        {"audio_quality", [&] {
            R.object("audio_quality", {
                {"snr_db", ignoreNum("snr_db", -1e6, 1e6)},
                {"clipped_ratio", ignoreNum("clipped_ratio", 0, 1)},
                {"loop_wrap_jump", ignoreNum("loop_wrap_jump", 0, 1e9)},
                {"flags", skipStrings("flags")}}, {});
        }},
        {"grid", [&] {
            R.object("grid", {
                {"tempo_bpm", [&] { t.tempo_bpm = R.real("tempo_bpm", 20.0, 300.0); have_tempo = true; }},
                {"time_sig", [&] {
                    int idx = 0;
                    R.array("time_sig", [&] {
                        if (idx == 0) sig_n = R.integer("time_sig numerator", 1, 12);
                        else if (idx == 1) sig_d = R.integer("time_sig denominator", 1, 8);
                        else R.fail("time_sig must have exactly 2 elements");
                        ++idx;
                    });
                    if (idx != 2) R.fail("time_sig must have exactly 2 elements");
                    if (sig_d != 2 && sig_d != 4 && sig_d != 8) R.fail("time_sig denominator must be 2, 4 or 8");
                    have_sig = true;
                }},
                {"beats_s", [&] { R.array("beats_s", [&] { R.real("beats_s", 0, 1e9); }); }},
                {"downbeats_s", [&] { R.array("downbeats_s", [&] { R.real("downbeats_s", 0, 1e9); }); }},
                {"confidence", ignoreNum("grid confidence", 0, 1)},
                {"method", [&] { const auto v = R.str(); if (v != "beat_this" && v != "dsp") R.fail("grid method must be beat_this|dsp"); }}},
                {"tempo_bpm", "time_sig"});
        }},
        {"sections", [&] {
            R.array("sections", [&] {
                if (t.sections.size() >= kMaxSections) R.fail("too many sections");
                AimtSection s;
                R.object("section", {
                    {"id", strField(s.id)},
                    {"start_bar", [&] { s.start_bar = uint32_t(R.integer("start_bar", 0, 1000000)); }},
                    {"bars", [&] { s.bars = uint32_t(R.integer("bars", 1, kMaxSectionBars)); }},
                    {"role_guess", [&] {
                        s.role_guess = R.str();
                        if (s.role_guess != "main" && s.role_guess != "fill" && s.role_guess != "intro" && s.role_guess != "ending")
                            R.fail("role_guess must be main|fill|intro|ending");
                    }},
                    {"transpose_to_cmajor7", [&] { s.transpose_to_cmajor7 = int8_t(R.integer("transpose_to_cmajor7", -11, 11)); }},
                    {"chord_label_meta", skipStrings("chord_label_meta")}},
                    {"id", "bars", "role_guess", "transpose_to_cmajor7"});
                if (s.id.empty()) R.fail("empty section id");
                for (const auto& o : t.sections) if (o.id == s.id) R.fail("duplicate section id '" + s.id + "'");
                t.sections.push_back(std::move(s));
            });
        }},
        {"tracks", [&] {
            R.array("tracks", [&] {
                if (t.tracks.size() >= kMaxTracks) R.fail("too many tracks");
                AimtTrack tr;
                bool have_role = false;
                std::vector<AimtNote> notes;
                R.object("track", {
                    {"role", [&] {
                        tr.role = R.str();
                        tr.korg_channel = channelForRole(tr.role);
                        if (tr.korg_channel == 0xFF) R.fail("unknown track role '" + tr.role + "'");
                        have_role = true;
                    }},
                    {"section_id", strField(tr.section_id)},
                    {"reliability", [&] { tr.reliability = R.real("reliability", 0.0, 1.0); }},
                    {"excluded", [&] { tr.excluded = R.boolean("excluded"); }},
                    {"exclude_reason", strField(tr.exclude_reason)},
                    {"notes", [&] {
                        R.array("notes", [&] {
                            if (tr.notes.size() >= kMaxNotesPerTrack) R.fail("too many notes in a track");
                            AimtNote n;
                            bool tick = false, dur = false, pitch = false, vel = false;
                            R.object("note", {
                                {"tick", [&] { n.tick = uint32_t(R.integer("tick", 0, 0xFFFFFFFFll)); tick = true; }},
                                {"dur", [&] { n.dur = uint32_t(R.integer("dur", 1, 0xFFFFFFFFll)); dur = true; }},
                                {"pitch", [&] { n.pitch = uint8_t(R.integer("pitch", 0, 127)); pitch = true; }},
                                {"vel", [&] { n.vel = uint8_t(R.integer("vel", 1, 127)); vel = true; }},
                                {"conf", [&] { n.conf = float(R.real("conf", 0.0, 1.0)); }}}, {});
                            if (!(tick && dur && pitch && vel)) R.fail("note needs tick, dur, pitch, vel");
                            tr.notes.push_back(n);
                        });
                    }}},
                    {"role", "section_id", "reliability", "notes"});
                (void)have_role;
                t.tracks.push_back(std::move(tr));
            });
        }}},
        {"schema", "ppqn", "grid", "sections", "tracks"});
    R.end();
    (void)have_ppqn;

    if (!have_tempo || !have_sig) throw Fail{"grid incomplete"};
    t.num = uint8_t(sig_n);
    t.den = uint8_t(sig_d);

    const std::string bad = validateTranscription(t);
    if (!bad.empty()) throw Fail{bad};
    return t;
}

}  // namespace

std::variant<AimtTranscription, std::string> parseAimtTranscriptionV1(std::string_view json) {
    try {
        if (json.size() > kMaxJsonBytes) return std::string("input exceeds 16 MiB limit");
        if (json.empty()) return std::string("empty input");
        Syntax(json).run();
        return readDoc(json);
    } catch (const Fail& f) {
        return f.msg;
    } catch (...) {   // bad_alloc etc.: still fail closed, never propagate
        return std::string("internal error while parsing");
    }
}


std::string validateTranscription(const AimtTranscription& t) {
    auto nul = [](const std::string& v) { return v.find('\0') != std::string::npos; };
    for (const std::string* v : {&t.producer, &t.source_stem, &t.source_sha256})
        if (nul(*v)) return "embedded U+0000 (NUL) is not allowed in aimt_transcription_v1 string fields";
    // Ranges first: nothing below divides or converts until these hold.
    if (t.ppqn < kMinPpqn || t.ppqn > kMaxPpqn) return "ppqn out of range";
    if (!std::isfinite(t.tempo_bpm) || t.tempo_bpm < 20.0 || t.tempo_bpm > 300.0) return "tempo_bpm out of range";
    if (t.num < 1 || t.num > 12) return "time_sig numerator out of range";
    if (t.den != 2 && t.den != 4 && t.den != 8) return "time_sig denominator must be 2, 4 or 8";
    if (t.sections.size() > kMaxSections) return "too many sections";
    if (t.tracks.size() > kMaxTracks) return "too many tracks";
    std::set<std::string> ids;
    for (const auto& s : t.sections) {
        if (nul(s.id) || nul(s.role_guess)) return "embedded U+0000 (NUL) is not allowed in aimt_transcription_v1 string fields";
        if (s.id.empty()) return "empty section id";
        if (!ids.insert(s.id).second) return "duplicate section id '" + s.id + "'";
        if (s.bars < 1 || s.bars > kMaxSectionBars) return "section '" + s.id + "': bars out of range";
        if (s.transpose_to_cmajor7 < -11 || s.transpose_to_cmajor7 > 11) return "section '" + s.id + "': transpose_to_cmajor7 out of range";
        if (s.role_guess != "main" && s.role_guess != "fill" && s.role_guess != "intro" && s.role_guess != "ending")
            return "section '" + s.id + "': role_guess must be main|fill|intro|ending";
    }
    std::set<std::pair<std::string, std::string>> role_section;
    for (std::size_t ti = 0; ti < t.tracks.size(); ++ti) {
        const auto& tr = t.tracks[ti];
        const std::string at = "track " + std::to_string(ti) + " (" + tr.role + "): ";
        if (nul(tr.role) || nul(tr.section_id) || nul(tr.exclude_reason))
            return at + "embedded U+0000 (NUL) is not allowed in aimt_transcription_v1 string fields";
        const uint8_t ch = channelForRole(tr.role);
        if (ch == 0xFF) return at + "unknown track role '" + tr.role + "'";
        if (ch != tr.korg_channel) return at + "korg_channel does not match role";
        if (!std::isfinite(tr.reliability) || tr.reliability < 0.0 || tr.reliability > 1.0) return at + "reliability out of range";
        if (tr.notes.size() > kMaxNotesPerTrack) return at + "too many notes in a track";
        const AimtSection* sec = nullptr;
        for (const auto& s : t.sections) if (s.id == tr.section_id) sec = &s;
        if (!sec) return at + "unknown section_id '" + tr.section_id + "'";
        if (!role_section.insert({tr.role, tr.section_id}).second) return at + "duplicate (role, section_id)";
        const uint64_t len = sectionLengthTicks(sec->bars, t.ppqn, t.num, t.den);
        uint32_t prev = 0;
        for (std::size_t ni = 0; ni < tr.notes.size(); ++ni) {
            const auto& n = tr.notes[ni];
            const std::string nat = at + "note " + std::to_string(ni) + ": ";
            if (n.dur == 0) return nat + "dur must be > 0";
            if (n.pitch > 127) return nat + "pitch out of range";
            if (n.vel < 1 || n.vel > 127) return nat + "vel out of range";
            if (!std::isfinite(n.conf) || n.conf < 0.f || n.conf > 1.f) return nat + "conf out of range";
            if (n.tick < prev) return at + "non-monotonic note ticks at note " + std::to_string(ni);
            prev = n.tick;
            if (uint64_t{n.tick} + uint64_t{n.dur} > len) return nat + "tick+dur exceeds section length " + std::to_string(len);
        }
    }
    return {};
}

}  // namespace ai_arranger::aimt::ingest
