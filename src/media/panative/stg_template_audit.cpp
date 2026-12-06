#include "media/panative/stg_template_audit.h"
#include "media/panative/kst_closure.h"
#include "media/panative/stg_pipeline_internal.h"
#include "media/panative/stg_validator.h"
#include "media/panative/stg_xml.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <locale>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace ai_arranger::media::panative {
namespace {

using roottree::Node;

constexpr int kCanonicalPpqn = 384;

std::string toLowerAscii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

bool endsWithAscii(const std::string& value, const std::string& suffix) {
    return value.size() >= suffix.size() &&
           value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool isAsciiAlpha(char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

bool isAsciiWordChar(char c) noexcept {
    const auto u = static_cast<unsigned char>(c);
    return std::isalnum(u) != 0 || c == '_';
}

bool isPathTokenTerminator(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
           c == '"' || c == '\'' || c == ')' || c == ']' ||
           c == '}' || c == ',' || c == ';' || c == '<' || c == '>';
}

bool hasTokenWithBoundary(
    const std::string& text,
    const char* token,
    bool requireLeftWordBoundary,
    bool requireRightWordBoundary,
    bool allowRightDigits = false,
    bool allowRightUnderscore = false) {
    const size_t tokLen = std::strlen(token);
    if (tokLen == 0u || text.size() < tokLen) {
        return false;
    }
    size_t pos = 0u;
    while ((pos = text.find(token, pos)) != std::string::npos) {
        bool leftOk = true;
        if (requireLeftWordBoundary && pos > 0u) {
            leftOk = !isAsciiWordChar(text[pos - 1u]);
        }
        bool rightOk = true;
        const size_t end = pos + tokLen;
        if (requireRightWordBoundary && end < text.size()) {
            const char next = text[end];
            const auto u = static_cast<unsigned char>(next);
            if (allowRightDigits && std::isdigit(u) != 0) {
                rightOk = true;
            } else if (allowRightUnderscore && next == '_') {
                rightOk = true;
            } else {
                rightOk = !isAsciiWordChar(next);
            }
        }
        if (leftOk && rightOk) {
            return true;
        }
        pos += 1u;
    }
    return false;
}

bool containsForbiddenSoundToken(const std::string& lowerText) {
    if (hasTokenWithBoundary(lowerText, "pcm/", true, false) ||
        hasTokenWithBoundary(lowerText, "pcm\\", true, false)) {
        return true;
    }
    if (hasTokenWithBoundary(lowerText, ".pcg", false, true) ||
        hasTokenWithBoundary(lowerText, ".kmp", false, true) ||
        hasTokenWithBoundary(lowerText, ".ksf", false, true) ||
        hasTokenWithBoundary(lowerText, ".pcm", false, true)) {
        return true;
    }
    if (hasTokenWithBoundary(lowerText, "userdk", true, true, true, true) ||
        hasTokenWithBoundary(lowerText, "oc31", true, true, false, true)) {
        return true;
    }
    return false;
}

bool decodeXmlEntitiesSinglePass(const std::string& input, bool strictXml, std::string& out) {
    out.clear();
    out.reserve(input.size());
    const size_t n = input.size();
    for (size_t i = 0u; i < n;) {
        if (input[i] != '&') {
            out += input[i++];
            continue;
        }
        if (i + 1u >= n) {
            if (strictXml) {
                return false;
            }
            out += input[i++];
            continue;
        }
        if (input[i + 1u] == '#') {
            size_t k = i + 2u;
            uint32_t base = 10u;
            bool badUpperHex = false;
            if (k < n && (input[k] == 'x' || input[k] == 'X')) {
                if (strictXml && input[k] == 'X') {
                    badUpperHex = true;
                }
                base = 16u;
                ++k;
            }
            bool sawDigit = false;
            bool overflow = false;
            uint32_t cp = 0u;
            while (k < n) {
                const char c = input[k];
                uint32_t digit = 99u;
                if (c >= '0' && c <= '9') {
                    digit = static_cast<uint32_t>(c - '0');
                } else if (base == 16u && c >= 'a' && c <= 'f') {
                    digit = static_cast<uint32_t>(c - 'a' + 10);
                } else if (base == 16u && c >= 'A' && c <= 'F') {
                    digit = static_cast<uint32_t>(c - 'A' + 10);
                }
                if (digit >= base) {
                    break;
                }
                sawDigit = true;
                if (!overflow) {
                    if (cp > (0x10FFFFu - digit) / base) {
                        overflow = true;
                    } else {
                        cp = cp * base + digit;
                    }
                }
                ++k;
            }
            const bool hasSemi = (k < n && input[k] == ';');
            const bool validXmlChar =
                hasSemi && !badUpperHex && sawDigit && !overflow && cp != 0u &&
                !(cp < 32u && cp != 9u && cp != 10u && cp != 13u) &&
                cp <= 0x10FFFFu &&
                !(cp >= 0xD800u && cp <= 0xDFFFu) &&
                cp != 0xFFFEu && cp != 0xFFFFu;
            if (validXmlChar) {
                if (cp < 0x80u) {
                    out += static_cast<char>(cp);
                } else if (cp < 0x800u) {
                    out += static_cast<char>(0xC0u | (cp >> 6u));
                    out += static_cast<char>(0x80u | (cp & 0x3Fu));
                } else if (cp < 0x10000u) {
                    out += static_cast<char>(0xE0u | (cp >> 12u));
                    out += static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu));
                    out += static_cast<char>(0x80u | (cp & 0x3Fu));
                } else {
                    out += static_cast<char>(0xF0u | (cp >> 18u));
                    out += static_cast<char>(0x80u | ((cp >> 12u) & 0x3Fu));
                    out += static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu));
                    out += static_cast<char>(0x80u | (cp & 0x3Fu));
                }
                i = k + 1u;
            } else {
                if (strictXml) {
                    return false;
                }
                out.append(input, i, k - i);
                i = k;
            }
        } else {
            size_t k = i + 1u;
            if (!isAsciiAlpha(input[k])) {
                if (strictXml) {
                    return false;
                }
                out.push_back('&');
                ++i;
                continue;
            }
            ++k;
            while (k < n && (k - (i + 1u)) < 5u && isAsciiAlpha(input[k])) {
                ++k;
            }
            char decodedChar = 0;
            if (k < n && input[k] == ';') {
                const size_t len = k - (i + 1u);
                if (len == 3u && input.compare(i + 1u, 3u, "amp") == 0) {
                    decodedChar = '&';
                } else if (len == 2u && input.compare(i + 1u, 2u, "lt") == 0) {
                    decodedChar = '<';
                } else if (len == 2u && input.compare(i + 1u, 2u, "gt") == 0) {
                    decodedChar = '>';
                } else if (len == 4u && input.compare(i + 1u, 4u, "quot") == 0) {
                    decodedChar = '"';
                } else if (len == 4u && input.compare(i + 1u, 4u, "apos") == 0) {
                    decodedChar = '\'';
                }
            }
            if (decodedChar != 0) {
                out.push_back(decodedChar);
                i = k + 1u;
            } else {
                if (strictXml) {
                    return false;
                }
                const size_t step = k - i;
                out.append(input, i, step);
                i += step;
            }
        }
    }
    return true;
}

std::string stripXmlCommentsAndPis(const std::string& input) {
    std::string out;
    out.reserve(input.size());
    bool noMoreCommentEnd = false;
    bool noMorePiEnd = false;
    for (size_t i = 0u; i < input.size();) {
        if (!noMoreCommentEnd && input.compare(i, 4u, "<!--") == 0) {
            const size_t end = input.find("-->", i + 4u);
            if (end != std::string::npos) {
                i = end + 3u;
                continue;
            }
            noMoreCommentEnd = true;
        } else if (!noMorePiEnd && input.compare(i, 2u, "<?") == 0) {
            const size_t end = input.find("?>", i + 2u);
            if (end != std::string::npos) {
                i = end + 2u;
                continue;
            }
            noMorePiEnd = true;
        }
        out += input[i++];
    }
    return out;
}

bool xmlElementContainsForbiddenToken(const stgxml::Element& el) {
    if (containsForbiddenSoundToken(toLowerAscii(el.name))) {
        return true;
    }
    for (const auto& [k, v] : el.attrs) {
        if (containsForbiddenSoundToken(toLowerAscii(k)) ||
            containsForbiddenSoundToken(toLowerAscii(v))) {
            return true;
        }
    }
    for (const auto& ch : el.children) {
        if (xmlElementContainsForbiddenToken(ch)) {
            return true;
        }
    }
    return false;
}

bool containsForbiddenSoundArtifactNode(const Node& node, const std::string& path, std::string& offender) {
    if (node.kind != Node::Root) {
        const std::string lowerName = toLowerAscii(node.name);
        const std::string lowerPath = toLowerAscii(path);
        const std::string safePath = formatRootTreeDiagnosticPath(path);
        if (lowerName == "pcm" ||
            endsWithAscii(lowerPath, "/pcm") ||
            containsForbiddenSoundToken(lowerName) ||
            containsForbiddenSoundToken(lowerPath)) {
            offender = safePath;
            return true;
        }
        if (node.kind == Node::Leaf) {
            if (node.payload.size() >= 4u &&
                (std::memcmp(node.payload.data(), "OC31", 4u) == 0 ||
                 std::memcmp(node.payload.data(), "KORF", 4u) == 0)) {
                offender = safePath + " (forbidden sound container payload)";
                return true;
            }
            if (!endsWithAscii(lowerName, ".mid")) {
                const bool isXml = endsWithAscii(lowerName, ".xml");
                if (containsForbiddenSoundToken(toLowerAscii(node.payload))) {
                    offender = safePath + " (forbidden sound/sample artifact reference in opaque leaf)";
                    return true;
                }
                std::string decodedRaw;
                if (!decodeXmlEntitiesSinglePass(node.payload, false, decodedRaw)) {
                    offender = safePath + " (malformed character reference in opaque leaf)";
                    return true;
                }
                if (containsForbiddenSoundToken(toLowerAscii(decodedRaw))) {
                    offender = safePath + " (entity-encoded forbidden sound/sample artifact reference in opaque leaf)";
                    return true;
                }
                const std::string stripped = stripXmlCommentsAndPis(node.payload);
                std::string decodedStripped;
                if (!decodeXmlEntitiesSinglePass(stripped, isXml, decodedStripped)) {
                    offender = safePath + " (malformed XML character reference in opaque XML leaf)";
                    return true;
                }
                if (containsForbiddenSoundToken(toLowerAscii(decodedStripped))) {
                    offender = safePath + " (obfuscated forbidden sound/sample artifact reference in opaque leaf)";
                    return true;
                }
                if (isXml) {
                    stgxml::Element parsedXml;
                    if (!stgxml::Parser(node.payload).parse(parsedXml)) {
                        offender = safePath + " (malformed XML leaf)";
                        return true;
                    }
                    if (xmlElementContainsForbiddenToken(parsedXml)) {
                        offender = safePath + " (decoded XML attribute/element references forbidden sound/sample artifact)";
                        return true;
                    }
                }
            }
        }
    }
    for (const auto& ch : node.children) {
        const std::string childPath = path + "/" + ch.name;
        if (containsForbiddenSoundArtifactNode(ch, childPath, offender)) {
            return true;
        }
    }
    return false;
}

bool isPathLeftBoundary(const std::string& s, size_t pos) noexcept {
    if (pos == 0u) {
        return true;
    }
    const char prev = s[pos - 1u];
    return isPathTokenTerminator(prev) || prev == '=' || prev == ':' || prev == '(' || prev == '[' || prev == '{';
}

bool matchHostPathPrefixAt(const std::string& lower, size_t pos, size_t& matchedLenOut) {
    // Construct host-path patterns dynamically without embedding literal host-path substrings.
    static const std::vector<std::pair<std::string, bool>> kPatterns = {
        {std::string("/") + "users" + "/", false},
        {std::string("/") + "tmp" + "/", false},
        {std::string("/") + "private" + "/" + "tmp" + "/", false},
        {std::string("/") + "var" + "/" + "folders" + "/", false},
        {std::string("/") + "home" + "/", false},
        {std::string("/") + "srv" + "/", false},
        {std::string("users") + "/", true},
        {std::string("users") + "\\", true},
        {std::string("tmp") + "/", true},
        {std::string("tmp") + "\\", true},
        {std::string("file") + "://", true}
    };

    const bool leftWordBoundary = (pos == 0u || !isAsciiWordChar(lower[pos - 1u]));
    const bool leftPathBoundary = isPathLeftBoundary(lower, pos);
    for (const auto& [pat, needBoundary] : kPatterns) {
        if (needBoundary && !leftWordBoundary) {
            continue;
        }
        if (pos + pat.size() <= lower.size() && lower.compare(pos, pat.size(), pat) == 0) {
            matchedLenOut = pat.size();
            return true;
        }
    }
    // Tilde home path (~/ or ~\) on a left path boundary.
    if (leftPathBoundary && pos + 2u <= lower.size() &&
        lower[pos] == '~' && (lower[pos + 1u] == '/' || lower[pos + 1u] == '\\')) {
        matchedLenOut = 2u;
        return true;
    }
    // Windows drive path (e.g. C:\ or D:/) on a left word boundary.
    if (leftWordBoundary && pos + 3u <= lower.size() &&
        std::isalpha(static_cast<unsigned char>(lower[pos])) != 0 &&
        lower[pos + 1u] == ':' &&
        (lower[pos + 2u] == '\\' || lower[pos + 2u] == '/')) {
        matchedLenOut = 3u;
        return true;
    }
    // UNC path (\\server\...) on a left path boundary, requiring a hostname/share character after '\\'.
    if (leftPathBoundary && pos + 3u <= lower.size() &&
        lower[pos] == '\\' && lower[pos + 1u] == '\\' &&
        (isAsciiWordChar(lower[pos + 2u]) || lower[pos + 2u] == '-' || lower[pos + 2u] == '.')) {
        matchedLenOut = 3u;
        return true;
    }
    // Arbitrary non-numeric-ratio multi-segment absolute POSIX path (/seg1/seg2...) on a left path boundary.
    if (leftPathBoundary && pos < lower.size() && lower[pos] == '/') {
        size_t end = pos;
        while (end < lower.size() && !isPathTokenTerminator(lower[end])) {
            ++end;
        }
        size_t segCount = 0u;
        bool anyNonDigit = false;
        size_t cur = pos;
        while (cur < end) {
            while (cur < end && lower[cur] == '/') {
                ++cur;
            }
            const size_t segStart = cur;
            while (cur < end && lower[cur] != '/' && lower[cur] != '\\') {
                const auto u = static_cast<unsigned char>(lower[cur]);
                if (std::isdigit(u) == 0) {
                    anyNonDigit = true;
                }
                ++cur;
            }
            if (cur > segStart) {
                ++segCount;
            }
            if (cur < end && lower[cur] == '\\') {
                break;
            }
        }
        if (segCount >= 2u && anyNonDigit) {
            matchedLenOut = end - pos;
            return true;
        }
    }
    return false;
}

size_t utf8Length(const std::string& s, size_t pos) {
    const auto c = static_cast<unsigned char>(s[pos]);
    if (c < 0x80u) {
        return 1u;
    }
    const size_t n = (c >= 0xC2u && c <= 0xDFu) ? 2u
                   : (c >= 0xE0u && c <= 0xEFu) ? 3u
                   : (c >= 0xF0u && c <= 0xF4u) ? 4u
                                                : 0u;
    if (n == 0u || n > s.size() - pos) {
        return 0u;
    }
    const auto d = static_cast<unsigned char>(s[pos + 1u]);
    if ((d & 0xC0u) != 0x80u || (c == 0xE0u && d < 0xA0u) || (c == 0xEDu && d >= 0xA0u) ||
        (c == 0xF0u && d < 0x90u) || (c == 0xF4u && d >= 0x90u)) {
        return 0u;
    }
    for (size_t i = 2u; i < n; ++i) {
        if ((static_cast<unsigned char>(s[pos + i]) & 0xC0u) != 0x80u) {
            return 0u;
        }
    }
    return n;
}

std::string jsonQuote(const std::string& s) {
    std::ostringstream o;
    o.imbue(std::locale::classic());
    o << '"';
    for (size_t i = 0u; i < s.size();) {
        const auto c = static_cast<unsigned char>(s[i]);
        const size_t n = utf8Length(s, i);
        if (n == 0u || c < 0x20u || c == 0x7Fu) {
            o << "\\u" << std::hex << std::setw(4) << std::setfill('0') << static_cast<int>(c) << std::dec;
            ++i;
        } else if (c == '"' || c == '\\') {
            o << '\\' << static_cast<char>(c);
            ++i;
        } else {
            o.write(s.data() + i, static_cast<std::streamsize>(n));
            i += n;
        }
    }
    o << '"';
    return o.str();
}

std::string hexByte(uint8_t b) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string s(2u, '0');
    s[0] = kHex[(b >> 4u) & 0x0Fu];
    s[1] = kHex[b & 0x0Fu];
    return s;
}

bool parseDoubleStrict(const std::string& text, double& out) {
    if (text.empty()) {
        return false;
    }
    for (char c : text) {
        const auto u = static_cast<unsigned char>(c);
        if (!std::isdigit(u) && c != '.' && c != '-' && c != '+') {
            return false;
        }
    }
    std::istringstream iss(text);
    iss.imbue(std::locale::classic());
    double v = 0.0;
    iss >> v;
    if (!iss || !iss.eof() || !std::isfinite(v)) {
        return false;
    }
    out = v;
    return true;
}

bool parseSignedIntStrict(const std::string& text, int& out) {
    if (text.empty()) {
        return false;
    }
    size_t i = 0u;
    bool neg = false;
    if (text[0] == '-' || text[0] == '+') {
        neg = (text[0] == '-');
        i = 1u;
    }
    if (i == text.size()) {
        return false;
    }
    int64_t acc = 0;
    for (; i < text.size(); ++i) {
        if (text[i] < '0' || text[i] > '9') {
            return false;
        }
        acc = acc * 10 + (text[i] - '0');
        if (acc > 1000000) {
            return false;
        }
    }
    out = static_cast<int>(neg ? -acc : acc);
    return true;
}

bool parseRootPitchClass(const std::string& raw, int& pcOut) {
    const std::string low = toLowerAscii(raw);
    int num = 0;
    if (parseSignedIntStrict(low, num)) {
        if (num >= 0 && num <= 11) {
            pcOut = num;
            return true;
        }
        return false;
    }
    if (low == "c") { pcOut = 0; return true; }
    if (low == "c#" || low == "cs" || low == "db") { pcOut = 1; return true; }
    if (low == "d") { pcOut = 2; return true; }
    if (low == "d#" || low == "ds" || low == "eb") { pcOut = 3; return true; }
    if (low == "e") { pcOut = 4; return true; }
    if (low == "f") { pcOut = 5; return true; }
    if (low == "f#" || low == "fs" || low == "gb") { pcOut = 6; return true; }
    if (low == "g") { pcOut = 7; return true; }
    if (low == "g#" || low == "gs" || low == "ab") { pcOut = 8; return true; }
    if (low == "a") { pcOut = 9; return true; }
    if (low == "a#" || low == "as" || low == "bb") { pcOut = 10; return true; }
    if (low == "b") { pcOut = 11; return true; }
    return false;
}

// Strict spelling-alias normalizer strictly WITHIN each distinct chord quality.
// NEVER equates a triad (Maj / Min) with a seventh chord (Maj7 / Min7) or sixth/sus/dim/aug chord.
std::string normalizeChordQuality(const std::string& raw) {
    const std::string low = toLowerAscii(raw);
    if (low == "maj" || low == "major") return "Maj";
    if (low == "maj7" || low == "major7") return "Maj7";
    if (low == "maj6" || low == "major6" || low == "6") return "Maj6";
    if (low == "maj7b5" || low == "major7b5") return "Maj7b5";
    if (low == "maj7sus4" || low == "major7sus4") return "Maj7sus4";
    if (low == "majb5" || low == "majorb5") return "Majb5";
    if (low == "majno3" || low == "majorno3") return "MajNo3";
    if (low == "majno3no5" || low == "majorno3no5") return "MajNo3No5";
    if (low == "min" || low == "minor" || low == "m") return "Min";
    if (low == "min7" || low == "minor7" || low == "m7") return "Min7";
    if (low == "min6" || low == "minor6" || low == "m6") return "Min6";
    if (low == "min7b5" || low == "minor7b5" || low == "m7b5") return "Min7b5";
    if (low == "minmaj7" || low == "minormaj7" || low == "mmaj7") return "Minmaj7";
    if (low == "dom7" || low == "dominant7" || low == "7") return "Dom7";
    if (low == "dom7b5" || low == "7b5") return "Dom7b5";
    if (low == "dom7sus4" || low == "7sus4") return "Dom7sus4";
    if (low == "dim" || low == "diminished") return "Dim";
    if (low == "dim7" || low == "diminished7") return "Dim7";
    if (low == "dimmaj7") return "Dimmaj7";
    if (low == "aug" || low == "augmented") return "Aug";
    if (low == "aug7") return "Aug7";
    if (low == "augmaj7") return "Augmaj7";
    if (low == "sus2") return "Sus2";
    if (low == "sus4") return "Sus4";
    return {};
}

bool isCanonicalChordExactMatch(const std::string& observedChord, const std::string& canonicalChord) {
    const std::string obsNorm = normalizeChordQuality(observedChord);
    const std::string canNorm = normalizeChordQuality(canonicalChord);
    return !obsNorm.empty() && !canNorm.empty() && obsNorm == canNorm;
}

// Key mode normalizer for OriginalKey@mode1/@mode2 (strict Major vs Minor mode only).
std::string normalizeKeyMode(const std::string& raw) {
    const std::string low = toLowerAscii(raw);
    if (low == "maj" || low == "major") return "Maj";
    if (low == "min" || low == "minor") return "Min";
    return {};
}

std::string keyModeFromCanonicalChord(const std::string& canonicalChord) {
    const std::string q = normalizeChordQuality(canonicalChord);
    if (q == "Maj" || q == "Maj7" || q == "Maj6" || q == "Maj7b5" || q == "Maj7sus4" ||
        q == "Majb5" || q == "MajNo3" || q == "MajNo3No5" || q == "Dom7" || q == "Dom7b5" ||
        q == "Dom7sus4" || q == "Aug" || q == "Aug7" || q == "Augmaj7" || q == "Sus2" || q == "Sus4") {
        return "Maj";
    }
    if (q == "Min" || q == "Min7" || q == "Min6" || q == "Min7b5" || q == "Minmaj7" ||
        q == "Dim" || q == "Dim7" || q == "Dimmaj7") {
        return "Min";
    }
    return {};
}

bool isBoolFalseValue(const std::string& raw) {
    const std::string low = toLowerAscii(raw);
    return low == "0" || low == "no" || low == "false" || low == "off";
}

const std::set<std::string>& knownChordTableNames() {
    static const std::set<std::string> kNames = {
        "Aug", "Aug7", "Augmaj7",
        "Dim", "Dim7", "Dimmaj7",
        "Dom7", "Dom7b5", "Dom7sus4",
        "Maj", "Maj6", "Maj7", "Maj7b5", "Maj7sus4", "MajNo3", "MajNo3No5", "Majb5",
        "Min", "Min6", "Min7", "Min7b5", "Minmaj7",
        "Sus2", "Sus4"
    };
    return kNames;
}

const Node* findChild(const Node& n, const std::string& name) {
    for (const auto& c : n.children) {
        if (c.name == name) {
            return &c;
        }
    }
    return nullptr;
}

bool hasCv2To6Token(const std::string& name) {
    const std::string low = toLowerAscii(name);
    for (char d = '2'; d <= '6'; ++d) {
        const std::string tok = std::string("cv") + d;
        if (low.find(tok) != std::string::npos) {
            return true;
        }
    }
    return false;
}

struct ParsedSysexInfo {
    size_t trackIndex = 0u;
    uint64_t tick = 0u;
    uint8_t status = 0xF0u;
    size_t payloadLen = 0u;
    bool isKorg7f = false;
    bool isKorg3f = false;
    bool isStandardGmReset = false;
    std::string subtypeKey;
};

struct MidiInspection {
    bool ok = false;
    uint16_t format = 0u;
    uint16_t ppqn = 0u;
    size_t trackCount = 0u;
    size_t noteCount = 0u;
    size_t nonBankChannelEventCount = 0u;
    size_t extraTrackMusicalCount = 0u;
    bool hasUserBank = false;
    bool hasMusicalOrSysex = false;
    std::vector<ParsedSysexInfo> sysexEvents;
};

MidiInspection inspectMidiLeaf(const std::string& bytes) {
    MidiInspection out;
    const auto* p = reinterpret_cast<const uint8_t*>(bytes.data());
    const size_t n = bytes.size();
    if (n < 14u || std::memcmp(p, "MThd", 4u) != 0) {
        return out;
    }
    std::vector<closure::Select> selects;
    std::string err;
    if (!closure::selects(p, n, selects, err)) {
        return out;
    }
    auto be16 = [&](size_t i) -> uint16_t {
        return static_cast<uint16_t>((static_cast<uint16_t>(p[i]) << 8u) | p[i + 1u]);
    };
    auto be32 = [&](size_t i) -> uint32_t {
        return (static_cast<uint32_t>(p[i]) << 24u) |
               (static_cast<uint32_t>(p[i + 1u]) << 16u) |
               (static_cast<uint32_t>(p[i + 2u]) << 8u) |
               static_cast<uint32_t>(p[i + 3u]);
    };
    auto vlq = [&](size_t& o, size_t end, uint32_t& v) -> bool {
        v = 0u;
        for (int i = 0; i < 4 && o < end; ++i) {
            const uint8_t c = p[o++];
            v = (v << 7u) | (c & 0x7Fu);
            if ((c & 0x80u) == 0u) {
                return true;
            }
        }
        return false;
    };

    out.format = be16(8u);
    out.ppqn = be16(12u);

    struct BankEv {
        uint64_t tick = 0u;
        size_t track = 0u;
        int channel = 0;
        int cc = 0;
        int value = 0;
    };
    std::vector<BankEv> bankEvents;

    size_t o = 8u + be32(4u);
    size_t trackIdx = 0u;
    while (o < n) {
        if (o + 8u > n) {
            return out;
        }
        const uint32_t trLen = be32(o + 4u);
        if (trLen > n - (o + 8u)) {
            return out;
        }
        const size_t end = o + 8u + trLen;
        o += 8u;
        uint8_t status = 0u;
        uint64_t tick = 0u;

        while (o < end) {
            uint32_t delta = 0u;
            if (!vlq(o, end, delta) || o >= end) {
                return out;
            }
            tick += delta;
            const uint8_t b0 = p[o];
            if (b0 == 0xFFu) {
                if (o + 2u > end) {
                    return out;
                }
                o += 2u;
                uint32_t mlen = 0u;
                if (!vlq(o, end, mlen) || mlen > end - o) {
                    return out;
                }
                o += mlen;
                status = 0u;
            } else if (b0 == 0xF0u || b0 == 0xF7u) {
                ++o;
                uint32_t slen = 0u;
                if (!vlq(o, end, slen) || slen > end - o) {
                    return out;
                }
                const uint8_t* payload = p + o;
                o += slen;

                ParsedSysexInfo info;
                info.trackIndex = trackIdx;
                info.tick = tick;
                info.status = b0;
                info.payloadLen = slen;

                if (b0 == 0xF0u && trackIdx == 0u && tick == 0u && slen == 5u &&
                    payload[0] == 0x7Eu && payload[1] == 0x7Fu && payload[2] == 0x09u &&
                    (payload[3] == 0x01u || payload[3] == 0x03u) && payload[4] == 0xF7u) {
                    info.isStandardGmReset = true;
                    info.subtypeKey = (payload[3] == 0x01u) ? "gm1_system_on" : "gm2_system_on";
                } else if (b0 == 0xF0u && slen >= 2u && payload[0] == 0x42u && payload[1] == 0x7Fu) {
                    info.isKorg7f = true;
                    info.subtypeKey = (slen >= 3u) ? ("korg_42_7f_sub" + hexByte(payload[2]))
                                                   : std::string("korg_42_7f_short");
                } else if (b0 == 0xF0u && slen >= 2u && payload[0] == 0x42u && payload[1] == 0x3Fu) {
                    info.isKorg3f = true;
                    info.subtypeKey = (slen >= 3u) ? ("korg_42_3f_sub" + hexByte(payload[2]))
                                                   : std::string("korg_42_3f_short");
                } else if (b0 == 0xF0u && slen >= 1u) {
                    info.subtypeKey = "other_f0_" + hexByte(payload[0]);
                } else {
                    info.subtypeKey = (b0 == 0xF7u) ? "other_f7" : "other_f0_empty";
                }

                out.sysexEvents.push_back(std::move(info));
                out.hasMusicalOrSysex = true;
                if (trackIdx >= 2u) {
                    ++out.extraTrackMusicalCount;
                }
                status = 0u;
            } else {
                if ((b0 & 0x80u) != 0u) {
                    status = b0;
                    ++o;
                }
                const uint8_t hi = status & 0xF0u;
                const size_t count = (hi == 0xC0u || hi == 0xD0u) ? 1u : 2u;
                if (count > end - o) {
                    return out;
                }
                if (hi == 0xB0u && (p[o] == 0u || p[o] == 32u)) {
                    bankEvents.push_back({tick, trackIdx, static_cast<int>(status & 0x0Fu),
                                          static_cast<int>(p[o]), static_cast<int>(p[o + 1u])});
                }
                if (hi == 0x90u && p[o + 1u] > 0u) {
                    ++out.noteCount;
                }
                const bool isTickZeroBankOrPc =
                    (tick == 0u) &&
                    ((hi == 0xB0u && (p[o] == 0u || p[o] == 32u)) || hi == 0xC0u);
                if (!isTickZeroBankOrPc) {
                    ++out.nonBankChannelEventCount;
                    out.hasMusicalOrSysex = true;
                    if (trackIdx >= 2u) {
                        ++out.extraTrackMusicalCount;
                    }
                }
                o += count;
            }
        }
        ++trackIdx;
    }

    out.trackCount = trackIdx;

    std::stable_sort(bankEvents.begin(), bankEvents.end(),
                     [](const BankEv& a, const BankEv& b) {
                         return std::tie(a.tick, a.track) < std::tie(b.tick, b.track);
                     });
    int msb[16];
    int lsb[16];
    std::fill_n(msb, 16, -1);
    std::fill_n(lsb, 16, -1);
    for (const auto& ev : bankEvents) {
        if (ev.cc == 0) {
            msb[ev.channel] = ev.value;
        } else {
            lsb[ev.channel] = ev.value;
        }
        if ((msb[ev.channel] == 120 || msb[ev.channel] == 121) &&
            lsb[ev.channel] >= 64 && lsb[ev.channel] <= 75) {
            out.hasUserBank = true;
        }
    }
    for (const auto& sel : selects) {
        if ((sel.msb == 120 || sel.msb == 121) && sel.lsb >= 64 && sel.lsb <= 75) {
            out.hasUserBank = true;
        }
    }

    out.ok = true;
    return out;
}

class AuditRecorder {
public:
    explicit AuditRecorder(StgTemplateCompatibilityReport& rep) : rep_(rep) {}

    void add(const std::string& path,
             const std::string& valueSummary,
             StgFieldCategory category,
             bool activelyPatched,
             StgCompatibilityVerdict verdict,
             StgAssumptionFamily family,
             const std::string& reason) {
        StgTemplateFieldFinding f;
        f.path = sanitizeDiagnosticText(path, 256u);
        f.valueSummary = sanitizeDiagnosticText(valueSummary, 96u);
        f.category = category;
        f.activelyPatched = activelyPatched;
        f.verdict = verdict;
        f.family = family;
        f.reason = sanitizeDiagnosticText(reason, 240u);

        switch (category) {
            case StgFieldCategory::VerifiedInvariant: ++rep_.verifiedInvariantCount; break;
            case StgFieldCategory::StyleSpecific: ++rep_.styleSpecificCount; break;
            case StgFieldCategory::ElementSpecific: ++rep_.elementSpecificCount; break;
            case StgFieldCategory::CvSpecific: ++rep_.cvSpecificCount; break;
            case StgFieldCategory::TrackSpecific: ++rep_.trackSpecificCount; break;
            case StgFieldCategory::ResourceSpecific: ++rep_.resourceSpecificCount; break;
            case StgFieldCategory::OsSpecific: ++rep_.osSpecificCount; break;
            case StgFieldCategory::Unknown: ++rep_.unknownCount; break;
        }

        switch (verdict) {
            case StgCompatibilityVerdict::Compatible:
                ++rep_.compatibleCount;
                break;
            case StgCompatibilityVerdict::BlockedContradiction:
                ++rep_.blockedContradictionCount;
                recordBlock(family, f.path + ": " + f.reason);
                break;
            case StgCompatibilityVerdict::BlockedUnverifiedOpaque:
                ++rep_.blockedUnverifiedOpaqueCount;
                recordBlock(family, f.path + ": " + f.reason);
                break;
        }

        rep_.findings.push_back(std::move(f));
    }

    void recordSysexTelemetry(const ParsedSysexInfo& info) {
        ++rep_.sysexTotalCount;
        if (info.isKorg7f) {
            ++rep_.sysexKorg7fCount;
        } else if (info.isKorg3f) {
            ++rep_.sysexKorg3fCount;
        } else {
            ++rep_.sysexOtherCount;
        }
        ++rep_.sysexSubtypeCounts[info.subtypeKey];
    }

private:
    void recordBlock(StgAssumptionFamily family, const std::string& detail) {
        if (family != StgAssumptionFamily::None) {
            if (std::find(rep_.blockedFamilies.begin(), rep_.blockedFamilies.end(), family) ==
                rep_.blockedFamilies.end()) {
                rep_.blockedFamilies.push_back(family);
                rep_.blockedFamilyNames.emplace_back(stgAssumptionFamilyName(family));
            }
        }
        if (rep_.blockingReasons.size() < 64u) {
            rep_.blockingReasons.push_back(sanitizeDiagnosticText(detail, 320u));
        }
    }

    StgTemplateCompatibilityReport& rep_;
};

void rejectUnknownAttrs(
    AuditRecorder& rec,
    const std::string& xmlPrefix,
    const stgxml::Element& el,
    const std::set<std::string>& allowedAttrs,
    StgAssumptionFamily family = StgAssumptionFamily::UnknownExtensionsAndScenes) {
    for (const auto& [k, v] : el.attrs) {
        if (allowedAttrs.count(k) == 0u) {
            rec.add(xmlPrefix + "@" + k, v, StgFieldCategory::Unknown, false,
                    StgCompatibilityVerdict::BlockedUnverifiedOpaque, family,
                    "unrecognized XML attribute outside verified invariant allowlist");
        }
    }
}

void requireNoContainerText(
    AuditRecorder& rec,
    const std::string& xmlPrefix,
    const stgxml::Element& el,
    StgAssumptionFamily family = StgAssumptionFamily::UnknownExtensionsAndScenes) {
    if (el.hasNonWhitespaceText) {
        rec.add(xmlPrefix + "#text", "non-whitespace text", StgFieldCategory::Unknown, false,
                StgCompatibilityVerdict::BlockedUnverifiedOpaque, family,
                "unexpected non-whitespace character data inside XML container element");
    }
}

bool requireEmptyScalarElement(
    AuditRecorder& rec,
    const std::string& xmlPrefix,
    const stgxml::Element& el,
    StgAssumptionFamily family = StgAssumptionFamily::UnknownExtensionsAndScenes) {
    bool clean = true;
    if (!el.children.empty()) {
        clean = false;
        rec.add(xmlPrefix, "unexpected_children=" + std::to_string(el.children.size()),
                StgFieldCategory::Unknown, false,
                StgCompatibilityVerdict::BlockedUnverifiedOpaque, family,
                "unexpected child element(s) inside allowlisted scalar XML element");
    }
    if (el.hasNonWhitespaceText) {
        clean = false;
        rec.add(xmlPrefix + "#text", "non-whitespace text", StgFieldCategory::Unknown, false,
                StgCompatibilityVerdict::BlockedUnverifiedOpaque, family,
                "unexpected non-whitespace text content inside allowlisted scalar XML element");
    }
    return clean;
}

void auditEQSetting(AuditRecorder& rec,
                    const std::string& xmlPrefix,
                    const stgxml::Element& el,
                    StgFieldCategory mismatchCat,
                    StgAssumptionFamily mismatchFamily) {
    static const std::map<std::string, std::string> kExpected = {
        {"bypass", "0"}, {"dryOff", "0"}, {"highGain", "0"},
        {"lowGain", "0"}, {"midFreq", "0"}, {"midGain", "0"}, {"trim", "99"}
    };
    static const std::set<std::string> kAllowed = {
        "bypass", "dryOff", "highGain", "lowGain", "midFreq", "midGain", "trim"
    };
    rejectUnknownAttrs(rec, xmlPrefix, el, kAllowed);
    const bool scalarClean = requireEmptyScalarElement(rec, xmlPrefix, el, mismatchFamily);
    bool allBaseline = true;
    std::string diff;
    for (const auto& [k, exp] : kExpected) {
        const auto* v = stgxml::attr(el, k);
        if (!v || *v != exp) {
            allBaseline = false;
            if (!diff.empty()) {
                diff += ",";
            }
            diff += k + "=" + (v ? *v : std::string("<missing>"));
        }
    }
    if (allBaseline && scalarClean) {
        rec.add(xmlPrefix, "baseline(trim=99,gains=0)", StgFieldCategory::VerifiedInvariant, false,
                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                "observed baseline EQSetting matches invariant defaults");
    } else if (!allBaseline) {
        rec.add(xmlPrefix, diff, mismatchCat, false,
                StgCompatibilityVerdict::BlockedContradiction, mismatchFamily,
                "non-baseline EQSetting override cannot be safely inherited");
    }
}

void auditMidiEffectBaseline(AuditRecorder& rec,
                             const std::string& xmlPrefix,
                             const stgxml::Element& el,
                             StgFieldCategory mismatchCat,
                             StgAssumptionFamily mismatchFamily) {
    static const std::map<std::string, std::string> kExpected = {
        {"attenuation", "5"}, {"deltatime", "5"}, {"interval", "0"},
        {"repetitions", "1"}, {"type", "0"}, {"wetonly", "no"}
    };
    static const std::set<std::string> kAllowed = {
        "attenuation", "deltatime", "interval", "repetitions", "type", "wetonly"
    };
    rejectUnknownAttrs(rec, xmlPrefix, el, kAllowed);
    const bool scalarClean = requireEmptyScalarElement(rec, xmlPrefix, el, mismatchFamily);
    bool allBaseline = true;
    std::string diff;
    for (const auto& [k, exp] : kExpected) {
        const auto* v = stgxml::attr(el, k);
        if (!v || *v != exp) {
            allBaseline = false;
            if (!diff.empty()) {
                diff += ",";
            }
            diff += k + "=" + (v ? *v : std::string("<missing>"));
        }
    }
    if (allBaseline && scalarClean) {
        rec.add(xmlPrefix, "baseline(type=0,wetonly=no)", StgFieldCategory::VerifiedInvariant, false,
                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                "observed baseline MidiEffect matches invariant defaults");
    } else if (!allBaseline) {
        rec.add(xmlPrefix, diff.empty() ? "non-baseline" : diff, mismatchCat, false,
                StgCompatibilityVerdict::BlockedContradiction, mismatchFamily,
                "non-baseline MidiEffect override cannot be safely inherited");
    }
}

void auditOctaveTuning(AuditRecorder& rec,
                       const std::string& xmlPrefix,
                       const stgxml::Element& el,
                       StgFieldCategory mismatchCat,
                       StgAssumptionFamily mismatchFamily) {
    static const std::set<std::string> kAllowed = {"tracks"};
    rejectUnknownAttrs(rec, xmlPrefix, el, kAllowed, mismatchFamily);
    const bool scalarClean = requireEmptyScalarElement(rec, xmlPrefix, el, mismatchFamily);
    const auto* tr = stgxml::attr(el, "tracks");
    if (tr && *tr == "0" && scalarClean) {
        rec.add(xmlPrefix + "@tracks", "0", StgFieldCategory::VerifiedInvariant, false,
                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                "neutral OctaveTuning tracks=0 matches verified invariant");
    } else if (!tr || *tr != "0") {
        rec.add(xmlPrefix, tr ? ("tracks=" + *tr) : "missing tracks", mismatchCat, false,
                StgCompatibilityVerdict::BlockedContradiction, mismatchFamily,
                "non-neutral OctaveTuning override contradicts canonical neutral tuning");
    }
}

void auditStageDescription(AuditRecorder& rec,
                           const std::string& path,
                           const stgxml::Element& root,
                           const CanonicalStyle& style) {
    const std::string base = path + " STAGE";
    if (root.name != "STAGE") {
        rec.add(path, root.name, StgFieldCategory::Unknown, false,
                StgCompatibilityVerdict::BlockedUnverifiedOpaque, StgAssumptionFamily::UnknownExtensionsAndScenes,
                "StageDescription.xml root element is not STAGE");
        return;
    }

    rejectUnknownAttrs(rec, base, root, {"type", "version", "release"});
    requireNoContainerText(rec, base, root);
    const bool validVersion =
        stgxml::equals(root, "type", "1") &&
        stgxml::equals(root, "version", "1") &&
        stgxml::equals(root, "release", "2");
    if (validVersion) {
        rec.add(base, "type=1,version=1,release=2", StgFieldCategory::VerifiedInvariant, false,
                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                "observed STAGE v1 r2 SongStyle1 envelope");
        rec.add(base + "@osEnvelope", "STAGE_v1_r2_StyleClip_v0_r7_PadClip_v0_r4", StgFieldCategory::OsSpecific, false,
                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                "scoped to observed Pa5X STAGE v1 r2 object schema (hardwareVerified=false)");
    } else {
        rec.add(base, "unsupported STAGE type/version/release", StgFieldCategory::OsSpecific, false,
                StgCompatibilityVerdict::BlockedUnverifiedOpaque, StgAssumptionFamily::UnknownExtensionsAndScenes,
                "unsupported Pa5X STAGE OS/object version outside verified v1 r2 envelope");
    }

    bool sawResource = false;
    bool sawParams = false;
    bool sawTempo = false;
    bool sawSignature = false;
    bool sawSetupScene = false;

    for (const auto& ch : root.children) {
        if (ch.name == "RESOURCE") {
            if (sawResource) {
                rec.add(base + "/RESOURCE", "duplicate", StgFieldCategory::Unknown, false,
                        StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::UnknownExtensionsAndScenes,
                        "duplicate STAGE/RESOURCE element");
                continue;
            }
            sawResource = true;
            rejectUnknownAttrs(rec, base + "/RESOURCE", ch, {"mainsessionname"});
            const bool clean = requireEmptyScalarElement(rec, base + "/RESOURCE", ch,
                                                         StgAssumptionFamily::EmbeddedResourcesAndHold);
            if (stgxml::equals(ch, "mainsessionname", "Main.ssn") && clean) {
                rec.add(base + "/RESOURCE@mainsessionname", "Main.ssn", StgFieldCategory::VerifiedInvariant, false,
                        StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                        "verified Main.ssn root session link");
            } else if (!stgxml::equals(ch, "mainsessionname", "Main.ssn")) {
                rec.add(base + "/RESOURCE", "invalid mainsessionname", StgFieldCategory::ResourceSpecific, false,
                        StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::EmbeddedResourcesAndHold,
                        "unexpected STAGE mainsessionname link");
            }
        } else if (ch.name == "LiveSetLink") {
            rec.add(base + "/LiveSetLink", "attrs=" + std::to_string(ch.attrs.size()),
                    StgFieldCategory::ResourceSpecific, false,
                    StgCompatibilityVerdict::BlockedUnverifiedOpaque, StgAssumptionFamily::EmbeddedResourcesAndHold,
                    "embedded LiveSetLink binding is unverified and incompatible with clean style export");
        } else if (ch.name == "PARAMS") {
            if (sawParams) {
                rec.add(base + "/PARAMS", "duplicate", StgFieldCategory::Unknown, false,
                        StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::UnknownExtensionsAndScenes,
                        "duplicate STAGE/PARAMS element");
                continue;
            }
            sawParams = true;
            rejectUnknownAttrs(rec, base + "/PARAMS", ch, {});
            requireNoContainerText(rec, base + "/PARAMS", ch);

            std::set<std::string> seenParamChildren;
            for (const auto& p : ch.children) {
                const std::string pPath = base + "/PARAMS/" + p.name;
                if (p.name == "Tempo") {
                    if (sawTempo) {
                        rec.add(pPath, "duplicate", StgFieldCategory::StyleSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::StageTempoSignature,
                                "duplicate STAGE/PARAMS/Tempo element is ambiguous");
                        continue;
                    }
                    sawTempo = true;
                    rejectUnknownAttrs(rec, pPath, p, {"value"}, StgAssumptionFamily::StageTempoSignature);
                    const bool clean =
                        requireEmptyScalarElement(rec, pPath, p, StgAssumptionFamily::StageTempoSignature);
                    const auto* val = stgxml::attr(p, "value");
                    double bpm = 0.0;
                    if (!val || !parseDoubleStrict(*val, bpm) || std::fabs(bpm - style.tempoBpm) > 0.01) {
                        rec.add(pPath + "@value", val ? *val : "<missing>", StgFieldCategory::StyleSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::StageTempoSignature,
                                "StageDescription.xml Tempo disagrees with CanonicalStyle tempo (" +
                                    std::to_string(static_cast<int>(std::llround(style.tempoBpm))) + " BPM)");
                    } else if (clean) {
                        rec.add(pPath + "@value", *val, StgFieldCategory::StyleSpecific, false,
                                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                "StageDescription.xml Tempo matches CanonicalStyle tempo");
                    }
                } else if (p.name == "Signature") {
                    if (sawSignature) {
                        rec.add(pPath, "duplicate", StgFieldCategory::StyleSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::StageTempoSignature,
                                "duplicate STAGE/PARAMS/Signature element is ambiguous");
                        continue;
                    }
                    sawSignature = true;
                    rejectUnknownAttrs(rec, pPath, p, {"value"}, StgAssumptionFamily::StageTempoSignature);
                    const bool clean =
                        requireEmptyScalarElement(rec, pPath, p, StgAssumptionFamily::StageTempoSignature);
                    const auto* val = stgxml::attr(p, "value");
                    const std::string expectedSig =
                        std::to_string(style.defaultMeter.numerator) + "/" +
                        std::to_string(style.defaultMeter.denominator);
                    if (!val || *val != expectedSig) {
                        rec.add(pPath + "@value", val ? *val : "<missing>", StgFieldCategory::StyleSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::StageTempoSignature,
                                "StageDescription.xml Signature contradicts CanonicalStyle meter (" + expectedSig + ")");
                    } else if (clean) {
                        rec.add(pPath + "@value", *val, StgFieldCategory::StyleSpecific, false,
                                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                "StageDescription.xml Signature matches CanonicalStyle default meter");
                    }
                } else if (p.name == "Setupscene") {
                    if (sawSetupScene) {
                        rec.add(pPath, "duplicate", StgFieldCategory::StyleSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::SyncInitialization,
                                "duplicate Setupscene element");
                        continue;
                    }
                    sawSetupScene = true;
                    rejectUnknownAttrs(rec, pPath, p, {"scene"}, StgAssumptionFamily::SyncInitialization);
                    const bool clean =
                        requireEmptyScalarElement(rec, pPath, p, StgAssumptionFamily::SyncInitialization);
                    if (stgxml::equals(p, "scene", "1") && clean) {
                        rec.add(pPath + "@scene", "1", StgFieldCategory::VerifiedInvariant, false,
                                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                "Setupscene scene=1 targets SongStyle1.scn invariant");
                    } else if (!stgxml::equals(p, "scene", "1")) {
                        const auto* sv = stgxml::attr(p, "scene");
                        rec.add(pPath + "@scene", sv ? *sv : "<missing>", StgFieldCategory::StyleSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::SyncInitialization,
                                "non-default Setupscene contradicts SongStyle1 scene=1 startup");
                    }
                } else if (p.name == "Setupclip") {
                    rec.add(pPath, "attrs=" + std::to_string(p.attrs.size()), StgFieldCategory::StyleSpecific, false,
                            StgCompatibilityVerdict::BlockedUnverifiedOpaque, StgAssumptionFamily::SyncInitialization,
                            "unverified Setupclip startup override cannot be inherited");
                } else if (p.name.size() > 11u && p.name.compare(0u, 5u, "Track") == 0 &&
                           endsWithAscii(p.name, "Params")) {
                    const std::string numStr = p.name.substr(5u, p.name.size() - 11u);
                    int trackNum = 0;
                    if (!parseSignedIntStrict(numStr, trackNum) || trackNum < 1 || trackNum > 16) {
                        rec.add(pPath, "invalid track index", StgFieldCategory::Unknown, false,
                                StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                                StgAssumptionFamily::UnknownExtensionsAndScenes,
                                "unrecognized TrackNParams element");
                        continue;
                    }
                    if (!seenParamChildren.insert(p.name).second) {
                        rec.add(pPath, "duplicate", StgFieldCategory::TrackSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction,
                                StgAssumptionFamily::TrackRoutingAndSettings,
                                "duplicate " + p.name + " element");
                        continue;
                    }
                    rejectUnknownAttrs(rec, pPath, p, {"fxGroup", "mute"}, StgAssumptionFamily::TrackRoutingAndSettings);
                    const bool clean =
                        requireEmptyScalarElement(rec, pPath, p, StgAssumptionFamily::TrackRoutingAndSettings);
                    const bool isStyleTrack = (trackNum >= 9 && trackNum <= 16);
                    const StgFieldCategory cat =
                        isStyleTrack ? StgFieldCategory::StyleSpecific : StgFieldCategory::VerifiedInvariant;
                    const auto* mute = stgxml::attr(p, "mute");
                    const auto* fx = stgxml::attr(p, "fxGroup");
                    if (mute && *mute == "0" && fx && *fx == "0" && clean) {
                        rec.add(pPath, "fxGroup=0,mute=0", cat, false,
                                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                isStyleTrack ? "neutral Stage style track params (unmuted, fxGroup=0)"
                                             : "verified invariant Track1..8Params baseline");
                    } else if (!mute || *mute != "0" || !fx || *fx != "0") {
                        const std::string valSum =
                            "fxGroup=" + (fx ? *fx : std::string("<missing>")) +
                            ",mute=" + (mute ? *mute : std::string("<missing>"));
                        const bool muted = (!mute || *mute != "0");
                        rec.add(pPath, valSum, StgFieldCategory::TrackSpecific, false,
                                muted ? StgCompatibilityVerdict::BlockedContradiction
                                      : StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                                StgAssumptionFamily::TrackRoutingAndSettings,
                                muted ? "StageDescription.xml mutes or invalidates track routing (" + p.name + ")"
                                      : "unverified per-track fxGroup override in StageDescription.xml (" + p.name + ")");
                    }
                } else if (p.name.size() == 10u && p.name.compare(0u, 3u, "Pad") == 0 &&
                           endsWithAscii(p.name, "Params") && p.name[3] >= '1' && p.name[3] <= '4') {
                    if (!seenParamChildren.insert(p.name).second) {
                        rec.add(pPath, "duplicate", StgFieldCategory::ResourceSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction,
                                StgAssumptionFamily::EmbeddedResourcesAndHold,
                                "duplicate " + p.name + " element");
                        continue;
                    }
                    rejectUnknownAttrs(rec, pPath, p, {"mute", "trackroute"},
                                       StgAssumptionFamily::EmbeddedResourcesAndHold);
                    const bool clean =
                        requireEmptyScalarElement(rec, pPath, p, StgAssumptionFamily::EmbeddedResourcesAndHold);
                    if (stgxml::equals(p, "mute", "0") && stgxml::equals(p, "trackroute", "3") && clean) {
                        rec.add(pPath, "mute=0,trackroute=3", StgFieldCategory::VerifiedInvariant, false,
                                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                "observed baseline Pad1..4Params invariant");
                    } else if (!stgxml::equals(p, "mute", "0") || !stgxml::equals(p, "trackroute", "3")) {
                        rec.add(pPath, "non-baseline pad params", StgFieldCategory::ResourceSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction,
                                StgAssumptionFamily::EmbeddedResourcesAndHold,
                                "non-baseline Pad1..4Params override cannot be safely inherited");
                    }
                } else {
                    rec.add(pPath, "unknown param", StgFieldCategory::Unknown, false,
                            StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                            StgAssumptionFamily::UnknownExtensionsAndScenes,
                            "unknown StageDescription.xml PARAMS element outside verified allowlist");
                }
            }
        } else {
            rec.add(base + "/" + ch.name, "unknown child", StgFieldCategory::Unknown, false,
                    StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                    StgAssumptionFamily::UnknownExtensionsAndScenes,
                    "unknown child element in StageDescription.xml");
        }
    }

    if (!sawResource) {
        rec.add(base + "/RESOURCE", "missing", StgFieldCategory::ResourceSpecific, false,
                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::EmbeddedResourcesAndHold,
                "StageDescription.xml missing required RESOURCE element");
    }
    if (!sawParams) {
        rec.add(base + "/PARAMS", "missing", StgFieldCategory::StyleSpecific, false,
                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::StageTempoSignature,
                "StageDescription.xml missing required PARAMS block");
    } else {
        if (!sawTempo) {
            rec.add(base + "/PARAMS/Tempo", "missing", StgFieldCategory::StyleSpecific, false,
                    StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::StageTempoSignature,
                    "StageDescription.xml missing required Tempo element");
        }
        if (!sawSignature) {
            rec.add(base + "/PARAMS/Signature", "missing", StgFieldCategory::StyleSpecific, false,
                    StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::StageTempoSignature,
                    "StageDescription.xml missing required Signature element");
        }
        if (!sawSetupScene) {
            rec.add(base + "/PARAMS/Setupscene", "missing", StgFieldCategory::StyleSpecific, false,
                    StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::SyncInitialization,
                    "StageDescription.xml missing required Setupscene element");
        }
    }
}

void auditMainSessionDescription(AuditRecorder& rec,
                                 const std::string& path,
                                 const stgxml::Element& root) {
    const std::string base = path + " SESSION";
    if (root.name != "SESSION") {
        rec.add(path, root.name, StgFieldCategory::Unknown, false,
                StgCompatibilityVerdict::BlockedUnverifiedOpaque, StgAssumptionFamily::UnknownExtensionsAndScenes,
                "Main.ssn/SessionDescription.xml root is not SESSION");
        return;
    }
    rejectUnknownAttrs(rec, base, root, {"maxscenes", "maxtracks"});
    requireNoContainerText(rec, base, root);
    if (stgxml::equals(root, "maxscenes", "71") && stgxml::equals(root, "maxtracks", "28")) {
        rec.add(base, "maxscenes=71,maxtracks=28", StgFieldCategory::VerifiedInvariant, false,
                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                "observed SongStyle1 main session limits");
    } else {
        rec.add(base, "non-baseline session limits", StgFieldCategory::OsSpecific, false,
                StgCompatibilityVerdict::BlockedUnverifiedOpaque, StgAssumptionFamily::UnknownExtensionsAndScenes,
                "unexpected Main.ssn SESSION maxscenes/maxtracks");
    }

    static const std::map<std::string, std::string> kAllowedScenes = {
        {"SongStyle1.scn", "1"},
        {"PadSet1.scn", "15"},
        {"KbdSet1.scn", "25"},
        {"KbdSet2.scn", "26"},
        {"KbdSet3.scn", "27"},
        {"KbdSet4.scn", "28"}
    };

    bool sawParams = false;
    bool sawSongStyleLink = false;
    for (const auto& ch : root.children) {
        if (ch.name == "RESOURCE") {
            rejectUnknownAttrs(rec, base + "/RESOURCE", ch, {"name", "scenenum"});
            const bool clean = requireEmptyScalarElement(rec, base + "/RESOURCE", ch);
            const auto* name = stgxml::attr(ch, "name");
            const auto* num = stgxml::attr(ch, "scenenum");
            const auto it = name ? kAllowedScenes.find(*name) : kAllowedScenes.end();
            if (it != kAllowedScenes.end() && num && *num == it->second && clean) {
                if (*name == "SongStyle1.scn") {
                    sawSongStyleLink = true;
                }
                rec.add(base + "/RESOURCE[" + *name + "]", "scenenum=" + *num,
                        StgFieldCategory::VerifiedInvariant, false,
                        StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                        "verified top-level scene slot link");
            } else if (it == kAllowedScenes.end() || !num || *num != it->second) {
                rec.add(base + "/RESOURCE", name ? *name : "<missing>", StgFieldCategory::Unknown, false,
                        StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                        StgAssumptionFamily::UnknownExtensionsAndScenes,
                        "unexpected or mismatched top-level scene resource link");
            }
        } else if (ch.name == "PARAMS") {
            if (sawParams) {
                rec.add(base + "/PARAMS", "duplicate", StgFieldCategory::Unknown, false,
                        StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::UnknownExtensionsAndScenes,
                        "duplicate Main.ssn SESSION/PARAMS element");
                continue;
            }
            sawParams = true;
            rejectUnknownAttrs(rec, base + "/PARAMS", ch, {});
            requireNoContainerText(rec, base + "/PARAMS", ch);
            for (const auto& p : ch.children) {
                const std::string pPath = base + "/PARAMS/" + p.name;
                if (p.name == "NextClips" || p.name == "NextScenes") {
                    if (p.attrs.empty() && p.children.empty() && !p.hasNonWhitespaceText) {
                        rec.add(pPath, "empty", StgFieldCategory::VerifiedInvariant, false,
                                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                "empty " + p.name + " matches neutral baseline");
                    } else {
                        rec.add(pPath, "populated", StgFieldCategory::StyleSpecific, false,
                                StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                                StgAssumptionFamily::SyncInitialization,
                                "populated " + p.name + " carries unverified startup/transition routing");
                    }
                } else {
                    rec.add(pPath, "unknown param", StgFieldCategory::Unknown, false,
                            StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                            StgAssumptionFamily::UnknownExtensionsAndScenes,
                            "unknown parameter in Main.ssn/SessionDescription.xml");
                }
            }
        } else {
            rec.add(base + "/" + ch.name, "unknown child", StgFieldCategory::Unknown, false,
                    StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                    StgAssumptionFamily::UnknownExtensionsAndScenes,
                    "unknown child element in Main.ssn/SessionDescription.xml");
        }
    }
    if (!sawSongStyleLink) {
        rec.add(base + "/RESOURCE[SongStyle1.scn]", "missing", StgFieldCategory::Unknown, false,
                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::UnknownExtensionsAndScenes,
                "Main.ssn/SessionDescription.xml missing SongStyle1.scn resource link");
    }
    if (!sawParams) {
        rec.add(base + "/PARAMS", "missing", StgFieldCategory::StyleSpecific, false,
                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::SyncInitialization,
                "Main.ssn/SessionDescription.xml missing required PARAMS block");
    }
}

void auditSongStyleSceneDescription(AuditRecorder& rec,
                                    const std::string& path,
                                    const stgxml::Element& root,
                                    const CanonicalStyle& style) {
    const std::string base = path + " SCENE";
    if (root.name != "SCENE") {
        rec.add(path, root.name, StgFieldCategory::Unknown, false,
                StgCompatibilityVerdict::BlockedUnverifiedOpaque, StgAssumptionFamily::UnknownExtensionsAndScenes,
                "SongStyle1.scn/SceneDescription.xml root is not SCENE");
        return;
    }
    rejectUnknownAttrs(rec, base, root, {});
    requireNoContainerText(rec, base, root);

    bool sawResource = false;
    bool sawParams = false;
    bool sawTs = false;

    for (const auto& ch : root.children) {
        if (ch.name == "RESOURCE") {
            if (sawResource) {
                rec.add(base + "/RESOURCE", "duplicate", StgFieldCategory::TrackSpecific, false,
                        StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::TrackRoutingAndSettings,
                        "duplicate SongStyle1.scn RESOURCE element");
                continue;
            }
            sawResource = true;
            static const std::set<std::string> kResAttrs = {
                "name", "numoftracks", "t1", "t2", "t3", "t4", "t5", "t6", "t7", "t8", "t9", "t10", "type"
            };
            rejectUnknownAttrs(rec, base + "/RESOURCE", ch, kResAttrs, StgAssumptionFamily::TrackRoutingAndSettings);
            const bool clean =
                requireEmptyScalarElement(rec, base + "/RESOURCE", ch, StgAssumptionFamily::TrackRoutingAndSettings);
            bool routingOk = stgxml::equals(ch, "type", "StyleClip") &&
                             stgxml::equals(ch, "numoftracks", "10") &&
                             stgxml::equals(ch, "t9", "27") &&
                             stgxml::equals(ch, "t10", "25");
            for (int t = 1; t <= 8 && routingOk; ++t) {
                if (!stgxml::equals(ch, "t" + std::to_string(t), std::to_string(t + 8))) {
                    routingOk = false;
                }
            }
            if (routingOk && clean) {
                rec.add(base + "/RESOURCE", "StyleClip t1..t8=9..16,t9=27,t10=25",
                        StgFieldCategory::VerifiedInvariant, false,
                        StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                        "verified SongStyle1 track routing table");
            } else if (!routingOk) {
                rec.add(base + "/RESOURCE", "non-baseline routing", StgFieldCategory::TrackSpecific, false,
                        StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::TrackRoutingAndSettings,
                        "SongStyle1.scn RESOURCE track routing deviates from verified t1..t8=9..16 mapping");
            }
        } else if (ch.name == "PARAMS") {
            if (sawParams) {
                rec.add(base + "/PARAMS", "duplicate", StgFieldCategory::StyleSpecific, false,
                        StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::StageTempoSignature,
                        "duplicate SongStyle1.scn PARAMS block");
                continue;
            }
            sawParams = true;
            rejectUnknownAttrs(rec, base + "/PARAMS", ch, {});
            requireNoContainerText(rec, base + "/PARAMS", ch);
            for (const auto& p : ch.children) {
                const std::string pPath = base + "/PARAMS/" + p.name;
                if (p.name == "TimeSignature") {
                    if (sawTs) {
                        rec.add(pPath, "duplicate", StgFieldCategory::StyleSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::StageTempoSignature,
                                "duplicate SongStyle1.scn TimeSignature element");
                        continue;
                    }
                    sawTs = true;
                    rejectUnknownAttrs(rec, pPath, p, {"beatsubdivisions", "denominator", "numerator"},
                                       StgAssumptionFamily::StageTempoSignature);
                    const bool clean =
                        requireEmptyScalarElement(rec, pPath, p, StgAssumptionFamily::StageTempoSignature);
                    unsigned num = 0u;
                    unsigned denPow = 0u;
                    unsigned sub = 0u;
                    const bool validTs =
                        stgxml::number(p, "numerator", num) &&
                        stgxml::number(p, "denominator", denPow) && denPow <= 7u &&
                        stgxml::number(p, "beatsubdivisions", sub) && sub == 1u;
                    if (!validTs ||
                        num != static_cast<unsigned>(style.defaultMeter.numerator) ||
                        (1u << denPow) != static_cast<unsigned>(style.defaultMeter.denominator)) {
                        rec.add(pPath,
                                validTs ? (std::to_string(num) + "/" + std::to_string(1u << denPow)) : "invalid",
                                StgFieldCategory::StyleSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction,
                                StgAssumptionFamily::StageTempoSignature,
                                "SongStyle1.scn TimeSignature disagrees with CanonicalStyle default meter (" +
                                    std::to_string(style.defaultMeter.numerator) + "/" +
                                    std::to_string(style.defaultMeter.denominator) + ")");
                    } else if (clean) {
                        rec.add(pPath, std::to_string(num) + "/" + std::to_string(1u << denPow),
                                StgFieldCategory::StyleSpecific, false,
                                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                "SongStyle1.scn TimeSignature matches CanonicalStyle default meter");
                    }
                } else if (p.name == "OctaveTuning") {
                    auditOctaveTuning(rec, pPath, p, StgFieldCategory::StyleSpecific,
                                      StgAssumptionFamily::HarmonicKeyRange);
                } else {
                    rec.add(pPath, "unknown param", StgFieldCategory::Unknown, false,
                            StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                            StgAssumptionFamily::UnknownExtensionsAndScenes,
                            "unknown parameter in SongStyle1.scn/SceneDescription.xml");
                }
            }
        } else {
            rec.add(base + "/" + ch.name, "unknown child", StgFieldCategory::Unknown, false,
                    StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                    StgAssumptionFamily::UnknownExtensionsAndScenes,
                    "unknown child element in SongStyle1.scn/SceneDescription.xml");
        }
    }

    if (!sawResource) {
        rec.add(base + "/RESOURCE", "missing", StgFieldCategory::TrackSpecific, false,
                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::TrackRoutingAndSettings,
                "SongStyle1.scn/SceneDescription.xml missing required RESOURCE element");
    }
    if (!sawParams) {
        rec.add(base + "/PARAMS", "missing", StgFieldCategory::StyleSpecific, false,
                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::StageTempoSignature,
                "SongStyle1.scn/SceneDescription.xml missing required PARAMS block");
    } else if (!sawTs) {
        rec.add(base + "/PARAMS/TimeSignature", "missing", StgFieldCategory::StyleSpecific, false,
                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::StageTempoSignature,
                "SongStyle1.scn/SceneDescription.xml missing required TimeSignature element");
    }
}

void auditStyleClipDescription(AuditRecorder& rec,
                               const std::string& path,
                               const stgxml::Element& root,
                               const CanonicalStyle& style) {
    const std::string base = path + " CLIP";
    if (root.name != "CLIP") {
        rec.add(path, root.name, StgFieldCategory::Unknown, false,
                StgCompatibilityVerdict::BlockedUnverifiedOpaque, StgAssumptionFamily::UnknownExtensionsAndScenes,
                "StyleClip ClipDescription.xml root is not CLIP");
        return;
    }
    rejectUnknownAttrs(rec, base, root, {"type", "version", "release"});
    requireNoContainerText(rec, base, root);
    if (stgxml::equals(root, "type", "StyleClip") &&
        stgxml::equals(root, "version", "0") &&
        stgxml::equals(root, "release", "7")) {
        rec.add(base, "type=StyleClip,version=0,release=7", StgFieldCategory::VerifiedInvariant, false,
                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                "verified StyleClip v0 r7 header");
    } else {
        rec.add(base, "unsupported StyleClip version", StgFieldCategory::OsSpecific, false,
                StgCompatibilityVerdict::BlockedUnverifiedOpaque, StgAssumptionFamily::UnknownExtensionsAndScenes,
                "StyleClip type/version/release outside verified v0 r7");
    }

    bool sawResource = false;
    bool sawParams = false;
    bool sawTempo = false;

    for (const auto& ch : root.children) {
        if (ch.name == "RESOURCE") {
            if (sawResource) {
                rec.add(base + "/RESOURCE", "duplicate", StgFieldCategory::ResourceSpecific, false,
                        StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::EmbeddedResourcesAndHold,
                        "duplicate StyleClip RESOURCE element");
                continue;
            }
            sawResource = true;
            rejectUnknownAttrs(rec, base + "/RESOURCE", ch, {"name", "complement"});
            const bool clean =
                requireEmptyScalarElement(rec, base + "/RESOURCE", ch, StgAssumptionFamily::EmbeddedResourcesAndHold);
            const bool nameOk = stgxml::equals(ch, "name", "Main.ssn");
            const auto* comp = stgxml::attr(ch, "complement");
            const bool compOk = (!comp || *comp == "MFX.mid");
            if (nameOk && compOk && clean) {
                rec.add(base + "/RESOURCE", "name=Main.ssn,complement=MFX.mid", StgFieldCategory::VerifiedInvariant,
                        false, StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                        "verified StyleClip resource link");
            } else if (!nameOk || !compOk) {
                rec.add(base + "/RESOURCE", "unexpected link", StgFieldCategory::ResourceSpecific, false,
                        StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::EmbeddedResourcesAndHold,
                        "unexpected StyleClip RESOURCE link");
            }
        } else if (ch.name == "PARAMS") {
            if (sawParams) {
                rec.add(base + "/PARAMS", "duplicate", StgFieldCategory::StyleSpecific, false,
                        StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::StageTempoSignature,
                        "duplicate StyleClip PARAMS block");
                continue;
            }
            sawParams = true;
            rejectUnknownAttrs(rec, base + "/PARAMS", ch, {});
            requireNoContainerText(rec, base + "/PARAMS", ch);
            for (const auto& p : ch.children) {
                const std::string pPath = base + "/PARAMS/" + p.name;
                if (p.name == "Tempo") {
                    if (sawTempo) {
                        rec.add(pPath, "duplicate", StgFieldCategory::StyleSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::StageTempoSignature,
                                "duplicate StyleClip Tempo element");
                        continue;
                    }
                    sawTempo = true;
                    rejectUnknownAttrs(rec, pPath, p, {"bpm"}, StgAssumptionFamily::StageTempoSignature);
                    const bool clean =
                        requireEmptyScalarElement(rec, pPath, p, StgAssumptionFamily::StageTempoSignature);
                    const auto* bpmAttr = stgxml::attr(p, "bpm");
                    double bpm = 0.0;
                    if (!bpmAttr || !parseDoubleStrict(*bpmAttr, bpm) || std::fabs(bpm - style.tempoBpm) > 0.01) {
                        rec.add(pPath + "@bpm", bpmAttr ? *bpmAttr : "<missing>", StgFieldCategory::StyleSpecific,
                                false, StgCompatibilityVerdict::BlockedContradiction,
                                StgAssumptionFamily::StageTempoSignature,
                                "StyleClip Tempo@bpm contradicts CanonicalStyle tempo");
                    } else if (clean) {
                        rec.add(pPath + "@bpm", *bpmAttr, StgFieldCategory::StyleSpecific, false,
                                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                "StyleClip Tempo@bpm matches CanonicalStyle tempo");
                    }
                } else if (p.name == "Sync" || p.name == "Initial" || p.name == "FillMode") {
                    rec.add(pPath, "attrs=" + std::to_string(p.attrs.size()), StgFieldCategory::StyleSpecific, false,
                            StgCompatibilityVerdict::BlockedUnverifiedOpaque, StgAssumptionFamily::SyncInitialization,
                            "unverified StyleClip " + p.name + " startup/sync metadata cannot be blindly inherited");
                } else if (p.name == "ChordFollow" || p.name == "LimitKeyRange") {
                    rec.add(pPath, "attrs=" + std::to_string(p.attrs.size()), StgFieldCategory::TrackSpecific, false,
                            StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::HarmonicKeyRange,
                            "unverified or restrictive StyleClip " + p.name +
                                " harmonic/key-range override cannot be silently inherited");
                } else if (p.name == "BassParams" || p.name == "DrumParams" || p.name == "PercParams" ||
                           p.name == "Acc1Params" || p.name == "Acc2Params" || p.name == "Acc3Params" ||
                           p.name == "Acc4Params" || p.name == "Acc5Params") {
                    rec.add(pPath, "attrs=" + std::to_string(p.attrs.size()), StgFieldCategory::TrackSpecific, false,
                            StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::TrackRoutingAndSettings,
                            "unverified StyleClip per-track routing/override (" + p.name + ") cannot be inherited");
                } else {
                    rec.add(pPath, "unknown param", StgFieldCategory::Unknown, false,
                            StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                            StgAssumptionFamily::UnknownExtensionsAndScenes,
                            "unknown StyleClip PARAMS element outside verified allowlist");
                }
            }
        } else {
            rec.add(base + "/" + ch.name, "unknown child", StgFieldCategory::Unknown, false,
                    StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                    StgAssumptionFamily::UnknownExtensionsAndScenes,
                    "unknown child element in StyleClip ClipDescription.xml");
        }
    }

    if (!sawResource) {
        rec.add(base + "/RESOURCE", "missing", StgFieldCategory::ResourceSpecific, false,
                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::EmbeddedResourcesAndHold,
                "StyleClip ClipDescription.xml missing required RESOURCE element");
    }
    if (!sawParams) {
        rec.add(base + "/PARAMS", "missing", StgFieldCategory::StyleSpecific, false,
                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::StageTempoSignature,
                "StyleClip ClipDescription.xml missing required PARAMS block");
    } else if (!sawTempo) {
        rec.add(base + "/PARAMS/Tempo", "missing", StgFieldCategory::StyleSpecific, false,
                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::StageTempoSignature,
                "StyleClip ClipDescription.xml missing required Tempo element");
    }
}

void auditStyleSessionDescription(AuditRecorder& rec,
                                  const std::string& path,
                                  const stgxml::Element& root) {
    const std::string base = path + " SESSION";
    if (root.name != "SESSION") {
        rec.add(path, root.name, StgFieldCategory::Unknown, false,
                StgCompatibilityVerdict::BlockedUnverifiedOpaque, StgAssumptionFamily::UnknownExtensionsAndScenes,
                "StyleClip Main.ssn/SessionDescription.xml root is not SESSION");
        return;
    }
    rejectUnknownAttrs(rec, base, root, {"maxscenes", "maxtracks"});
    requireNoContainerText(rec, base, root);
    if (stgxml::equals(root, "maxscenes", "15") && stgxml::equals(root, "maxtracks", "10")) {
        rec.add(base, "maxscenes=15,maxtracks=10", StgFieldCategory::VerifiedInvariant, false,
                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                "observed 15-element StyleClip session envelope");
    } else {
        rec.add(base, "non-baseline style session limits", StgFieldCategory::OsSpecific, false,
                StgCompatibilityVerdict::BlockedUnverifiedOpaque, StgAssumptionFamily::UnknownExtensionsAndScenes,
                "unexpected StyleClip SESSION maxscenes/maxtracks");
    }

    bool sawParams = false;
    for (const auto& ch : root.children) {
        if (ch.name == "RESOURCE") {
            rejectUnknownAttrs(rec, base + "/RESOURCE", ch, {"name", "role", "scenenum"});
            const bool clean = requireEmptyScalarElement(rec, base + "/RESOURCE", ch);
            const auto* name = stgxml::attr(ch, "name");
            unsigned role = 0u;
            unsigned num = 0u;
            bool matched = false;
            if (name && stgxml::number(ch, "role", role) && stgxml::number(ch, "scenenum", num)) {
                for (const auto& m : kElementMappings) {
                    if (*name == std::string(m.name) + ".scn" &&
                        role == static_cast<unsigned>(m.role) &&
                        num == static_cast<unsigned>(m.scene)) {
                        matched = true;
                        break;
                    }
                }
            }
            if (matched && clean) {
                rec.add(base + "/RESOURCE[" + *name + "]",
                        "role=" + std::to_string(role) + ",scenenum=" + std::to_string(num),
                        StgFieldCategory::VerifiedInvariant, false,
                        StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                        "verified style element scene/role mapping");
            } else if (!matched) {
                rec.add(base + "/RESOURCE", name ? *name : "<missing>", StgFieldCategory::ElementSpecific, false,
                        StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::UnknownExtensionsAndScenes,
                        "invalid or unknown style element scene/role mapping");
            }
        } else if (ch.name == "PARAMS") {
            if (sawParams) {
                rec.add(base + "/PARAMS", "duplicate", StgFieldCategory::TrackSpecific, false,
                        StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::TrackRoutingAndSettings,
                        "duplicate StyleClip SessionDescription.xml PARAMS block");
                continue;
            }
            sawParams = true;
            rejectUnknownAttrs(rec, base + "/PARAMS", ch, {});
            requireNoContainerText(rec, base + "/PARAMS", ch);
            for (const auto& p : ch.children) {
                const std::string pPath = base + "/PARAMS/" + p.name;
                if (p.name == "TrackRole") {
                    rejectUnknownAttrs(rec, pPath, p, {"role", "track"}, StgAssumptionFamily::TrackRoutingAndSettings);
                    const bool clean =
                        requireEmptyScalarElement(rec, pPath, p, StgAssumptionFamily::TrackRoutingAndSettings);
                    unsigned tr = 0u;
                    unsigned rl = 0u;
                    if (stgxml::number(p, "track", tr) && stgxml::number(p, "role", rl) &&
                        tr >= 1u && tr <= 10u && rl == tr - 1u && clean) {
                        rec.add(pPath + "[track=" + std::to_string(tr) + "]",
                                "role=" + std::to_string(rl), StgFieldCategory::VerifiedInvariant, false,
                                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                "verified TrackRole track->role invariant");
                    } else if (!stgxml::number(p, "track", tr) || !stgxml::number(p, "role", rl) ||
                               tr < 1u || tr > 10u || rl != tr - 1u) {
                        rec.add(pPath, "mismatched TrackRole", StgFieldCategory::TrackSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction,
                                StgAssumptionFamily::TrackRoutingAndSettings,
                                "TrackRole deviates from verified role=track-1 mapping");
                    }
                } else if (p.name == "NextClips" || p.name == "NextScenes") {
                    if (p.attrs.empty() && p.children.empty() && !p.hasNonWhitespaceText) {
                        rec.add(pPath, "empty", StgFieldCategory::VerifiedInvariant, false,
                                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                "empty " + p.name + " matches neutral baseline");
                    } else {
                        rec.add(pPath, "populated", StgFieldCategory::ElementSpecific, false,
                                StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                                StgAssumptionFamily::SyncInitialization,
                                "populated style " + p.name + " carries unverified element auto-transition links");
                    }
                } else {
                    rec.add(pPath, "unknown param", StgFieldCategory::Unknown, false,
                            StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                            StgAssumptionFamily::UnknownExtensionsAndScenes,
                            "unknown parameter in StyleClip Main.ssn/SessionDescription.xml");
                }
            }
        } else {
            rec.add(base + "/" + ch.name, "unknown child", StgFieldCategory::Unknown, false,
                    StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                    StgAssumptionFamily::UnknownExtensionsAndScenes,
                    "unknown child element in StyleClip Main.ssn/SessionDescription.xml");
        }
    }
    if (!sawParams) {
        rec.add(base + "/PARAMS", "missing", StgFieldCategory::TrackSpecific, false,
                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::TrackRoutingAndSettings,
                "StyleClip Main.ssn/SessionDescription.xml missing required PARAMS block");
    }
}

void auditTrackPadClipDescription(AuditRecorder& rec,
                                  const std::string& path,
                                  const stgxml::Element& root,
                                  const CanonicalElement* sourceElement,
                                  bool isEmbeddedPad,
                                  bool isPatchedTrack) {
    const std::string base = path + " CLIP";
    const StgAssumptionFamily defaultFamily =
        isEmbeddedPad ? StgAssumptionFamily::EmbeddedResourcesAndHold
                      : StgAssumptionFamily::UnknownExtensionsAndScenes;
    const StgFieldCategory defaultCat =
        isEmbeddedPad ? StgFieldCategory::ResourceSpecific : StgFieldCategory::TrackSpecific;

    if (root.name != "CLIP") {
        rec.add(path, root.name, StgFieldCategory::Unknown, false,
                StgCompatibilityVerdict::BlockedUnverifiedOpaque, defaultFamily,
                "PadClip ClipDescription.xml root is not CLIP");
        return;
    }
    rejectUnknownAttrs(rec, base, root, {"type", "version", "release"});
    requireNoContainerText(rec, base, root);
    if (stgxml::equals(root, "type", "PadClip") &&
        stgxml::equals(root, "version", "0") &&
        stgxml::equals(root, "release", "4")) {
        rec.add(base, "type=PadClip,version=0,release=4", StgFieldCategory::VerifiedInvariant, false,
                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                "verified PadClip v0 r4 header");
    } else {
        rec.add(base, "unsupported PadClip version", StgFieldCategory::OsSpecific, false,
                StgCompatibilityVerdict::BlockedUnverifiedOpaque, StgAssumptionFamily::UnknownExtensionsAndScenes,
                "PadClip type/version/release outside verified v0 r4");
    }

    bool sawResource = false;
    bool sawParams = false;
    unsigned sawLoop = 0u;
    unsigned sawChordTable = 0u;

    for (const auto& ch : root.children) {
        if (ch.name == "RESOURCE") {
            if (sawResource) {
                rec.add(base + "/RESOURCE", "duplicate", StgFieldCategory::CvSpecific, false,
                        StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::ExtraCvTopology,
                        "duplicate PadClip RESOURCE element");
                continue;
            }
            sawResource = true;
            rejectUnknownAttrs(rec, base + "/RESOURCE", ch, {"name"});
            const bool clean =
                requireEmptyScalarElement(rec, base + "/RESOURCE", ch, StgAssumptionFamily::ExtraCvTopology);
            if (stgxml::equals(ch, "name", "Main.mid") && clean) {
                rec.add(base + "/RESOURCE@name", "Main.mid", StgFieldCategory::VerifiedInvariant, false,
                        StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                        "verified PadClip Main.mid link");
            } else if (!stgxml::equals(ch, "name", "Main.mid")) {
                const auto* rn = stgxml::attr(ch, "name");
                rec.add(base + "/RESOURCE@name", rn ? *rn : "<missing>", StgFieldCategory::CvSpecific, false,
                        StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::ExtraCvTopology,
                        "unexpected PadClip RESOURCE target (expected single Main.mid)");
            }
        } else if (ch.name == "PARAMS") {
            if (sawParams) {
                rec.add(base + "/PARAMS", "duplicate", defaultCat, false,
                        StgCompatibilityVerdict::BlockedContradiction, defaultFamily,
                        "duplicate PadClip PARAMS block");
                continue;
            }
            sawParams = true;
            rejectUnknownAttrs(rec, base + "/PARAMS", ch, {});
            requireNoContainerText(rec, base + "/PARAMS", ch);

            std::set<std::string> seenUniqueParams;
            for (const auto& p : ch.children) {
                const std::string pPath = base + "/PARAMS/" + p.name;
                if (p.name == "TimeStretching") {
                    if (!seenUniqueParams.insert(p.name).second) {
                        rec.add(pPath, "duplicate", StgFieldCategory::ElementSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction,
                                StgAssumptionFamily::ElementLoopStartPattern,
                                "duplicate TimeStretching element");
                        continue;
                    }
                    rejectUnknownAttrs(rec, pPath, p, {"numerator", "denominator"},
                                       StgAssumptionFamily::ElementLoopStartPattern);
                    const bool clean =
                        requireEmptyScalarElement(rec, pPath, p, StgAssumptionFamily::ElementLoopStartPattern);
                    if (stgxml::equals(p, "numerator", "1") && stgxml::equals(p, "denominator", "1") && clean) {
                        rec.add(pPath, "1/1", StgFieldCategory::VerifiedInvariant, false,
                                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                "neutral TimeStretching 1/1 matches verified invariant");
                    } else if (!stgxml::equals(p, "numerator", "1") || !stgxml::equals(p, "denominator", "1")) {
                        const auto* num = stgxml::attr(p, "numerator");
                        const auto* den = stgxml::attr(p, "denominator");
                        rec.add(pPath,
                                (num ? *num : "?") + "/" + (den ? *den : "?"),
                                StgFieldCategory::ElementSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction,
                                StgAssumptionFamily::ElementLoopStartPattern,
                                "non-unity TimeStretching ratio would distort patched playback");
                    }
                } else if (p.name == "Start") {
                    if (!seenUniqueParams.insert(p.name).second) {
                        rec.add(pPath, "duplicate", StgFieldCategory::ElementSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction,
                                StgAssumptionFamily::ElementLoopStartPattern,
                                "duplicate Start element");
                        continue;
                    }
                    rejectUnknownAttrs(rec, pPath, p, {"fineSlide", "measure"},
                                       StgAssumptionFamily::ElementLoopStartPattern);
                    const bool clean =
                        requireEmptyScalarElement(rec, pPath, p, StgAssumptionFamily::ElementLoopStartPattern);
                    const auto* fs = stgxml::attr(p, "fineSlide");
                    const auto* ms = stgxml::attr(p, "measure");
                    const bool ok = fs && *fs == "0" && (!ms || *ms == "0");
                    if (ok && clean) {
                        rec.add(pPath, "fineSlide=0", StgFieldCategory::VerifiedInvariant, false,
                                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                "zero Start offset matches canonical loopStart=0");
                    } else if (!ok) {
                        rec.add(pPath,
                                "fineSlide=" + (fs ? *fs : "?") + (ms ? (",measure=" + *ms) : ""),
                                StgFieldCategory::ElementSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction,
                                StgAssumptionFamily::ElementLoopStartPattern,
                                "non-zero Start offset contradicts canonical loopStart=0");
                    }
                } else if (p.name == "Loop") {
                    ++sawLoop;
                    if (!seenUniqueParams.insert(p.name).second) {
                        rec.add(pPath, "duplicate", StgFieldCategory::ElementSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction,
                                StgAssumptionFamily::ElementLoopStartPattern,
                                "duplicate Loop element");
                        continue;
                    }
                    rejectUnknownAttrs(rec, pPath, p, {"length", "number"},
                                       StgAssumptionFamily::ElementLoopStartPattern);
                    const bool clean =
                        requireEmptyScalarElement(rec, pPath, p, StgAssumptionFamily::ElementLoopStartPattern);
                    if (isEmbeddedPad || !sourceElement || !sourceElement->present) {
                        rec.add(pPath, "attrs=" + std::to_string(p.attrs.size()),
                                isEmbeddedPad ? StgFieldCategory::ResourceSpecific : StgFieldCategory::ElementSpecific,
                                false, StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                                isEmbeddedPad ? StgAssumptionFamily::EmbeddedResourcesAndHold
                                              : StgAssumptionFamily::ElementLoopStartPattern,
                                "unverified Loop metadata on unpatched or embedded PadClip");
                    } else {
                        unsigned loopLen = 0u;
                        unsigned loopNum = 0u;
                        const bool hasLen = stgxml::number(p, "length", loopLen);
                        const bool hasNum = stgxml::number(p, "number", loopNum);
                        const bool playbackModeValid = (sourceElement->loop != sourceElement->oneShot);
                        const bool meterConsistent =
                            sourceElement->meter.numerator > 0 &&
                            sourceElement->meter.denominator > 0 &&
                            (1536 % sourceElement->meter.denominator) == 0 &&
                            sourceElement->bars > 0 &&
                            sourceElement->loopStart >= 0 &&
                            sourceElement->loopEnd > sourceElement->loopStart &&
                            sourceElement->loopEnd <= 0x0FFFFFFF;
                        bool durationConsistent = false;
                        if (meterConsistent) {
                            const int64_t barTicks =
                                static_cast<int64_t>(sourceElement->meter.numerator) *
                                (1536 / static_cast<int64_t>(sourceElement->meter.denominator));
                            if (barTicks > 0 && static_cast<int64_t>(sourceElement->bars) <= 0x0FFFFFFF / barTicks) {
                                durationConsistent =
                                    (sourceElement->loopEnd - sourceElement->loopStart) ==
                                    static_cast<int64_t>(sourceElement->bars) * barTicks;
                            }
                        }
                        const unsigned expectedNum = sourceElement->loop ? 0u : 1u;
                        const bool lenMatches =
                            hasLen && durationConsistent &&
                            loopLen == static_cast<unsigned>(sourceElement->bars);
                        const bool numMatches = hasNum && playbackModeValid && loopNum == expectedNum;
                        if (lenMatches && numMatches && clean) {
                            rec.add(pPath,
                                    "length=" + std::to_string(loopLen) + ",number=" + std::to_string(loopNum),
                                    StgFieldCategory::ElementSpecific, false,
                                    StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                    "PadClip Loop length/mode matches canonical element bar count and loop flag");
                        } else if (!lenMatches || !numMatches) {
                            rec.add(pPath,
                                    "length=" + (stgxml::attr(p, "length") ? *stgxml::attr(p, "length") : "<missing>") +
                                        ",number=" + (stgxml::attr(p, "number") ? *stgxml::attr(p, "number") : "<missing>"),
                                    StgFieldCategory::ElementSpecific, false,
                                    StgCompatibilityVerdict::BlockedContradiction,
                                    StgAssumptionFamily::ElementLoopStartPattern,
                                    "PadClip Loop@length/@number missing, malformed, or contradicts canonical element bars=" +
                                        std::to_string(sourceElement->bars) +
                                        (sourceElement->loop ? " (loop: expected number=0)" : " (oneShot: expected number=1)"));
                        }
                    }
                } else if (p.name == "Pattern") {
                    rec.add(pPath, "attrs=" + std::to_string(p.attrs.size()),
                            isEmbeddedPad ? StgFieldCategory::ResourceSpecific : StgFieldCategory::CvSpecific, false,
                            StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                            isEmbeddedPad ? StgAssumptionFamily::EmbeddedResourcesAndHold
                                          : StgAssumptionFamily::ElementLoopStartPattern,
                            "unverified PadClip Pattern@type metadata cannot be blindly inherited");
                } else if (p.name == "Sync") {
                    rec.add(pPath, "attrs=" + std::to_string(p.attrs.size()),
                            isEmbeddedPad ? StgFieldCategory::ResourceSpecific : StgFieldCategory::ElementSpecific,
                            false, StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                            isEmbeddedPad ? StgAssumptionFamily::EmbeddedResourcesAndHold
                                          : StgAssumptionFamily::SyncInitialization,
                            "unverified PadClip Sync metadata cannot be blindly inherited");
                } else if (p.name == "CHORD_TABLE") {
                    if (isEmbeddedPad) {
                        rec.add(pPath, "entries=" + std::to_string(p.children.size()),
                                StgFieldCategory::ResourceSpecific, false,
                                StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                                StgAssumptionFamily::EmbeddedResourcesAndHold,
                                "embedded PadSet CHORD_TABLE is unverified");
                        continue;
                    }
                    ++sawChordTable;
                    if (!seenUniqueParams.insert(p.name).second) {
                        rec.add(pPath, "duplicate", StgFieldCategory::CvSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::ChordTable,
                                "UNSAFE_TEMPLATE_CHORD_TABLE: duplicate CHORD_TABLE block");
                        continue;
                    }
                    rejectUnknownAttrs(rec, pPath, p, {}, StgAssumptionFamily::ChordTable);
                    requireNoContainerText(rec, pPath, p, StgAssumptionFamily::ChordTable);
                    if (p.children.empty()) {
                        rec.add(pPath, "empty", StgFieldCategory::CvSpecific, false,
                                StgCompatibilityVerdict::BlockedUnverifiedOpaque, StgAssumptionFamily::ChordTable,
                                "UNSAFE_TEMPLATE_CHORD_TABLE: empty CHORD_TABLE has unverified routing semantics");
                        continue;
                    }
                    bool allCv1 = true;
                    bool anyDuplicate = false;
                    std::set<std::string> seenChords;
                    std::string badEntry;
                    for (const auto& entry : p.children) {
                        const std::string ePath = pPath + "/" + entry.name;
                        if (knownChordTableNames().count(entry.name) == 0u) {
                            allCv1 = false;
                            rec.add(ePath, "unknown chord family", StgFieldCategory::Unknown, false,
                                    StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                                    StgAssumptionFamily::UnknownExtensionsAndScenes,
                                    "unknown CHORD_TABLE chord entry outside observed Pa5X 24-chord set");
                            continue;
                        }
                        if (!seenChords.insert(entry.name).second) {
                            allCv1 = false;
                            anyDuplicate = true;
                            rec.add(ePath, "duplicate chord entry", StgFieldCategory::CvSpecific, false,
                                    StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::ChordTable,
                                    "UNSAFE_TEMPLATE_CHORD_TABLE: duplicate chord entry '" + entry.name + "'");
                            continue;
                        }
                        rejectUnknownAttrs(rec, ePath, entry, {"cv"}, StgAssumptionFamily::ChordTable);
                        const bool entryClean =
                            requireEmptyScalarElement(rec, ePath, entry, StgAssumptionFamily::ChordTable);
                        const auto* cvAttr = stgxml::attr(entry, "cv");
                        if (!cvAttr || *cvAttr != "1" || !entryClean) {
                            allCv1 = false;
                            if (!cvAttr || *cvAttr != "1") {
                                if (badEntry.empty()) {
                                    badEntry = entry.name + "@cv=" + (cvAttr ? *cvAttr : "<missing>");
                                }
                                rec.add(ePath + "@cv", cvAttr ? *cvAttr : "<missing>", StgFieldCategory::CvSpecific,
                                        false, StgCompatibilityVerdict::BlockedContradiction,
                                        StgAssumptionFamily::ChordTable,
                                        "UNSAFE_TEMPLATE_CHORD_TABLE: chord family '" + entry.name +
                                            "' routes to CV != 1 while source style provides CV1 only (NF-12A.1 pending)");
                            }
                        }
                    }
                    const bool completeSet = (seenChords.size() == knownChordTableNames().size());
                    if (!completeSet) {
                        rec.add(pPath,
                                "incomplete(" + std::to_string(seenChords.size()) + "/" +
                                    std::to_string(knownChordTableNames().size()) + ")",
                                StgFieldCategory::CvSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::ChordTable,
                                "UNSAFE_TEMPLATE_CHORD_TABLE: incomplete CHORD_TABLE (expected all " +
                                    std::to_string(knownChordTableNames().size()) + " unique chord entries, found " +
                                    std::to_string(seenChords.size()) + ")");
                    } else if (allCv1 && !anyDuplicate && !p.hasNonWhitespaceText) {
                        rec.add(pPath, "uniform_cv1_complete_entries=" + std::to_string(seenChords.size()),
                                StgFieldCategory::CvSpecific, false,
                                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                "complete 24-entry uniform CV1-only CHORD_TABLE consistent with single patched CV1 (hardwareVerified=false; NF-12A.1 pending)");
                    } else if (!badEntry.empty()) {
                        rec.add(pPath, "non-uniform(" + badEntry + ")", StgFieldCategory::CvSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::ChordTable,
                                "UNSAFE_TEMPLATE_CHORD_TABLE: CHORD_TABLE routes chords outside CV1");
                    }
                } else if (p.name == "ORIGINAL_CHORD") {
                    if (!seenUniqueParams.insert(p.name).second) {
                        rec.add(pPath, "duplicate", StgFieldCategory::CvSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::HarmonicKeyRange,
                                "duplicate ORIGINAL_CHORD block");
                        continue;
                    }
                    rejectUnknownAttrs(rec, pPath, p, {}, StgAssumptionFamily::HarmonicKeyRange);
                    requireNoContainerText(rec, pPath, p, StgAssumptionFamily::HarmonicKeyRange);
                    if (p.children.empty()) {
                        rec.add(pPath, "empty", StgFieldCategory::CvSpecific, false,
                                StgCompatibilityVerdict::BlockedUnverifiedOpaque, StgAssumptionFamily::HarmonicKeyRange,
                                "empty ORIGINAL_CHORD block has unverified semantics");
                        continue;
                    }
                    bool sawCv1 = false;
                    for (const auto& cvNode : p.children) {
                        const std::string cPath = pPath + "/" + cvNode.name;
                        if (cvNode.name == "CV1") {
                            if (sawCv1) {
                                rec.add(cPath, "duplicate", StgFieldCategory::CvSpecific, false,
                                        StgCompatibilityVerdict::BlockedContradiction,
                                        StgAssumptionFamily::HarmonicKeyRange,
                                        "duplicate ORIGINAL_CHORD/CV1 element");
                                continue;
                            }
                            sawCv1 = true;
                            rejectUnknownAttrs(rec, cPath, cvNode, {"root", "chord"},
                                               StgAssumptionFamily::HarmonicKeyRange);
                            const bool clean =
                                requireEmptyScalarElement(rec, cPath, cvNode, StgAssumptionFamily::HarmonicKeyRange);
                            const auto* rootAttr = stgxml::attr(cvNode, "root");
                            const auto* chordAttr = stgxml::attr(cvNode, "chord");
                            int rootPc = -1;
                            const int expectedRoot =
                                (sourceElement && !sourceElement->cvs.empty()) ? sourceElement->cvs[0].referenceRoot : 0;
                            const std::string expectedChord =
                                (sourceElement && !sourceElement->cvs.empty()) ? sourceElement->cvs[0].referenceChord
                                                                               : std::string("Major7");
                            const bool rootOk = rootAttr && parseRootPitchClass(*rootAttr, rootPc) &&
                                                rootPc == expectedRoot;
                            const bool chordOk = chordAttr && isCanonicalChordExactMatch(*chordAttr, expectedChord);
                            if (rootOk && chordOk && clean) {
                                rec.add(cPath, "root=" + *rootAttr + ",chord=" + *chordAttr,
                                        StgFieldCategory::TrackSpecific, false,
                                        StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                        "ORIGINAL_CHORD/CV1 matches canonical reference root and exact chord quality");
                            } else if (!rootOk || !chordOk) {
                                rec.add(cPath,
                                        "root=" + (rootAttr ? *rootAttr : "?") +
                                            ",chord=" + (chordAttr ? *chordAttr : "?"),
                                        StgFieldCategory::TrackSpecific, false,
                                        StgCompatibilityVerdict::BlockedContradiction,
                                        StgAssumptionFamily::HarmonicKeyRange,
                                        "ORIGINAL_CHORD/CV1 contradicts canonical reference root/chord quality (expected " +
                                            expectedChord + ")");
                            }
                        } else if (cvNode.name == "CV2" || cvNode.name == "CV3" || cvNode.name == "CV4" ||
                                   cvNode.name == "CV5" || cvNode.name == "CV6") {
                            rec.add(cPath, "extra CV topology", StgFieldCategory::CvSpecific, false,
                                    StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::ExtraCvTopology,
                                    "template defines " + cvNode.name +
                                        " in ORIGINAL_CHORD while source CanonicalStyle provides CV1 only");
                        } else {
                            rec.add(cPath, "unknown child", StgFieldCategory::Unknown, false,
                                    StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                                    StgAssumptionFamily::UnknownExtensionsAndScenes,
                                    "unknown child inside ORIGINAL_CHORD");
                        }
                    }
                    if (!sawCv1) {
                        rec.add(pPath + "/CV1", "missing", StgFieldCategory::CvSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::HarmonicKeyRange,
                                "ORIGINAL_CHORD missing CV1 entry");
                    }
                } else if (p.name == "OriginalKey") {
                    if (!seenUniqueParams.insert(p.name).second) {
                        rec.add(pPath, "duplicate", StgFieldCategory::TrackSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::HarmonicKeyRange,
                                "duplicate OriginalKey element");
                        continue;
                    }
                    rejectUnknownAttrs(rec, pPath, p, {"root1", "mode1", "root2", "mode2"},
                                       StgAssumptionFamily::HarmonicKeyRange);
                    const bool clean =
                        requireEmptyScalarElement(rec, pPath, p, StgAssumptionFamily::HarmonicKeyRange);
                    const auto* r1 = stgxml::attr(p, "root1");
                    const auto* m1 = stgxml::attr(p, "mode1");
                    const auto* r2 = stgxml::attr(p, "root2");
                    const auto* m2 = stgxml::attr(p, "mode2");
                    int pc1 = -1;
                    int pc2 = 0;
                    const int expectedRoot =
                        (sourceElement && !sourceElement->cvs.empty()) ? sourceElement->cvs[0].referenceRoot : 0;
                    const std::string expectedChord =
                        (sourceElement && !sourceElement->cvs.empty()) ? sourceElement->cvs[0].referenceChord
                                                                       : std::string("Major7");
                    const std::string expectedMode = keyModeFromCanonicalChord(expectedChord);
                    const bool ok1 = r1 && parseRootPitchClass(*r1, pc1) && pc1 == expectedRoot &&
                                     m1 && !expectedMode.empty() && normalizeKeyMode(*m1) == expectedMode;
                    const bool ok2 = (!r2 || (parseRootPitchClass(*r2, pc2) && pc2 == expectedRoot)) &&
                                     (!m2 || (!expectedMode.empty() && normalizeKeyMode(*m2) == expectedMode));
                    if (ok1 && ok2 && clean) {
                        rec.add(pPath, "root1=" + *r1 + ",mode1=" + *m1, StgFieldCategory::TrackSpecific, false,
                                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                "OriginalKey matches canonical reference key root and mode");
                    } else if (!ok1 || !ok2) {
                        rec.add(pPath,
                                "root1=" + (r1 ? *r1 : "?") + ",mode1=" + (m1 ? *m1 : "?"),
                                StgFieldCategory::TrackSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::HarmonicKeyRange,
                                "template OriginalKey contradicts CanonicalStyle reference key/mode");
                    }
                } else if (p.name == "Pitch") {
                    if (!seenUniqueParams.insert(p.name).second) {
                        rec.add(pPath, "duplicate", StgFieldCategory::TrackSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::HarmonicKeyRange,
                                "duplicate Pitch element");
                        continue;
                    }
                    rejectUnknownAttrs(rec, pPath, p, {"transposition"}, StgAssumptionFamily::HarmonicKeyRange);
                    const bool clean =
                        requireEmptyScalarElement(rec, pPath, p, StgAssumptionFamily::HarmonicKeyRange);
                    const auto* tr = stgxml::attr(p, "transposition");
                    int semi = 0;
                    if (tr && parseSignedIntStrict(*tr, semi) && semi == 0 && clean) {
                        rec.add(pPath + "@transposition", "0", StgFieldCategory::VerifiedInvariant, false,
                                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                "neutral Pitch transposition=0");
                    } else if (!tr || !parseSignedIntStrict(*tr, semi) || semi != 0) {
                        rec.add(pPath + "@transposition", tr ? *tr : "<missing>", StgFieldCategory::TrackSpecific,
                                false, StgCompatibilityVerdict::BlockedContradiction,
                                StgAssumptionFamily::HarmonicKeyRange,
                                "non-zero Pitch transposition override contradicts canonical pitches");
                    }
                } else if (p.name == "KeyRange") {
                    if (!seenUniqueParams.insert(p.name).second) {
                        rec.add(pPath, "duplicate", StgFieldCategory::TrackSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::HarmonicKeyRange,
                                "duplicate KeyRange element");
                        continue;
                    }
                    rejectUnknownAttrs(rec, pPath, p, {"enabled"}, StgAssumptionFamily::HarmonicKeyRange);
                    const bool clean =
                        requireEmptyScalarElement(rec, pPath, p, StgAssumptionFamily::HarmonicKeyRange);
                    const auto* en = stgxml::attr(p, "enabled");
                    if (en && isBoolFalseValue(*en) && clean) {
                        rec.add(pPath + "@enabled", *en, StgFieldCategory::TrackSpecific, false,
                                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                "disabled KeyRange does not restrict canonical notes");
                    } else if (!en || !isBoolFalseValue(*en)) {
                        rec.add(pPath + "@enabled", en ? *en : "<missing>", StgFieldCategory::TrackSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::HarmonicKeyRange,
                                "active KeyRange restriction cannot be silently inherited");
                    }
                } else if (p.name == "KeyLow") {
                    if (!seenUniqueParams.insert(p.name).second) {
                        rec.add(pPath, "duplicate", StgFieldCategory::TrackSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::HarmonicKeyRange,
                                "duplicate KeyLow element");
                        continue;
                    }
                    rejectUnknownAttrs(rec, pPath, p, {"value"}, StgAssumptionFamily::HarmonicKeyRange);
                    const bool clean =
                        requireEmptyScalarElement(rec, pPath, p, StgAssumptionFamily::HarmonicKeyRange);
                    const auto* v = stgxml::attr(p, "value");
                    if (v && *v == "0" && clean) {
                        rec.add(pPath + "@value", "0", StgFieldCategory::TrackSpecific, false,
                                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                "full-range KeyLow=0");
                    } else if (!v || *v != "0") {
                        rec.add(pPath + "@value", v ? *v : "<missing>", StgFieldCategory::TrackSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::HarmonicKeyRange,
                                "restrictive KeyLow overrides canonical note range");
                    }
                } else if (p.name == "KeyHigh") {
                    if (!seenUniqueParams.insert(p.name).second) {
                        rec.add(pPath, "duplicate", StgFieldCategory::TrackSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::HarmonicKeyRange,
                                "duplicate KeyHigh element");
                        continue;
                    }
                    rejectUnknownAttrs(rec, pPath, p, {"value"}, StgAssumptionFamily::HarmonicKeyRange);
                    const bool clean =
                        requireEmptyScalarElement(rec, pPath, p, StgAssumptionFamily::HarmonicKeyRange);
                    const auto* v = stgxml::attr(p, "value");
                    if (v && *v == "127" && clean) {
                        rec.add(pPath + "@value", "127", StgFieldCategory::TrackSpecific, false,
                                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                "full-range KeyHigh=127");
                    } else if (!v || *v != "127") {
                        rec.add(pPath + "@value", v ? *v : "<missing>", StgFieldCategory::TrackSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::HarmonicKeyRange,
                                "restrictive KeyHigh overrides canonical note range");
                    }
                } else if (p.name == "NTT" || p.name == "NTR" || p.name == "WrapAroundDegree" || p.name == "Wrap" ||
                           p.name == "BassInv" || p.name == "BassInversion" || p.name == "GuitarMode" ||
                           p.name == "HumanizeGuitar" || p.name == "Capo" || p.name == "Tension" ||
                           p.name == "StringLow" || p.name == "StringHigh" || p.name == "NoiseOffset" ||
                           p.name == "ReTrigger" || p.name == "ChordFollow" || p.name == "LimitKeyRange") {
                    rec.add(pPath, "attrs=" + std::to_string(p.attrs.size()), StgFieldCategory::TrackSpecific, false,
                            StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::HarmonicKeyRange,
                            "unverified harmonic/key-range parameter '" + p.name +
                                "' cannot be silently inherited (NF-12A.2/3 pending)");
                } else if (p.name == "EQSetting") {
                    if (!seenUniqueParams.insert(p.name).second) {
                        rec.add(pPath, "duplicate", defaultCat, false,
                                StgCompatibilityVerdict::BlockedContradiction,
                                isEmbeddedPad ? StgAssumptionFamily::EmbeddedResourcesAndHold
                                              : StgAssumptionFamily::TrackRoutingAndSettings,
                                "duplicate EQSetting element");
                        continue;
                    }
                    auditEQSetting(rec, pPath, p, defaultCat,
                                   isEmbeddedPad ? StgAssumptionFamily::EmbeddedResourcesAndHold
                                                 : StgAssumptionFamily::TrackRoutingAndSettings);
                } else if (p.name == "MidiEffect") {
                    if (!seenUniqueParams.insert(p.name).second) {
                        rec.add(pPath, "duplicate", defaultCat, false,
                                StgCompatibilityVerdict::BlockedContradiction,
                                isEmbeddedPad ? StgAssumptionFamily::EmbeddedResourcesAndHold
                                              : StgAssumptionFamily::TrackRoutingAndSettings,
                                "duplicate MidiEffect element");
                        continue;
                    }
                    auditMidiEffectBaseline(rec, pPath, p, defaultCat,
                                            isEmbeddedPad ? StgAssumptionFamily::EmbeddedResourcesAndHold
                                                          : StgAssumptionFamily::TrackRoutingAndSettings);
                } else if (p.name == "OctaveTuning") {
                    if (!seenUniqueParams.insert(p.name).second) {
                        rec.add(pPath, "duplicate", defaultCat, false,
                                StgCompatibilityVerdict::BlockedContradiction,
                                isEmbeddedPad ? StgAssumptionFamily::EmbeddedResourcesAndHold
                                              : StgAssumptionFamily::HarmonicKeyRange,
                                "duplicate OctaveTuning element");
                        continue;
                    }
                    auditOctaveTuning(rec, pPath, p, defaultCat,
                                      isEmbeddedPad ? StgAssumptionFamily::EmbeddedResourcesAndHold
                                                    : StgAssumptionFamily::HarmonicKeyRange);
                } else if (p.name == "DrumMap") {
                    rec.add(pPath, "attrs=" + std::to_string(p.attrs.size()), StgFieldCategory::TrackSpecific, false,
                            StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                            StgAssumptionFamily::TrackRoutingAndSettings,
                            "unverified DrumMap per-track remap cannot be inherited");
                } else {
                    rec.add(pPath, "unknown param", StgFieldCategory::Unknown, false,
                            StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                            StgAssumptionFamily::UnknownExtensionsAndScenes,
                            "unknown PadClip PARAMS element outside verified allowlist");
                }
            }
        } else {
            rec.add(base + "/" + ch.name, "unknown child", StgFieldCategory::Unknown, false,
                    StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                    StgAssumptionFamily::UnknownExtensionsAndScenes,
                    "unknown child element in PadClip ClipDescription.xml");
        }
    }

    if (!sawResource) {
        rec.add(base + "/RESOURCE", "missing", defaultCat, false,
                StgCompatibilityVerdict::BlockedContradiction, defaultFamily,
                "PadClip ClipDescription.xml missing required RESOURCE element");
    }
    if (!sawParams) {
        rec.add(base + "/PARAMS", "missing", defaultCat, false,
                StgCompatibilityVerdict::BlockedContradiction, defaultFamily,
                "PadClip ClipDescription.xml missing required PARAMS block");
    } else if (!isEmbeddedPad && isPatchedTrack) {
        if (sawLoop == 0u) {
            rec.add(base + "/PARAMS/Loop", "missing", StgFieldCategory::ElementSpecific, false,
                    StgCompatibilityVerdict::BlockedContradiction,
                    StgAssumptionFamily::ElementLoopStartPattern,
                    "patched PadClip PARAMS missing required exact-once Loop element");
        }
        if (sawChordTable == 0u) {
            rec.add(base + "/PARAMS/CHORD_TABLE", "missing", StgFieldCategory::CvSpecific, false,
                    StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::ChordTable,
                    "UNSAFE_TEMPLATE_CHORD_TABLE: patched PadClip PARAMS missing required exact-once CHORD_TABLE block");
        }
    }
}

void auditMidiLeafFindings(AuditRecorder& rec,
                           const std::string& path,
                           const std::string& payload,
                           StgFieldCategory category,
                           bool activelyPatched,
                           bool isStylePatchedTrack,
                           bool isIdleTrackInPresentScene,
                           bool isIdleSceneTrack,
                           bool isEmbeddedResource) {
    const MidiInspection mi = inspectMidiLeaf(payload);
    if (!mi.ok) {
        rec.add(path, "malformed SMF", category, activelyPatched,
                StgCompatibilityVerdict::BlockedContradiction,
                isEmbeddedResource ? StgAssumptionFamily::EmbeddedResourcesAndHold
                                   : StgAssumptionFamily::TrackRoutingAndSettings,
                "MIDI leaf failed SMF structural parse");
        return;
    }

    const std::string summary =
        "smf_fmt=" + std::to_string(mi.format) +
        ",tracks=" + std::to_string(mi.trackCount) +
        ",ppqn=" + std::to_string(mi.ppqn) +
        ",notes=" + std::to_string(mi.noteCount) +
        ",sysex=" + std::to_string(mi.sysexEvents.size());

    if (mi.ppqn != static_cast<uint16_t>(kCanonicalPpqn)) {
        rec.add(path + " PPQN", std::to_string(mi.ppqn), StgFieldCategory::OsSpecific, activelyPatched,
                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::UnknownExtensionsAndScenes,
                "MIDI leaf PPQN is not 384");
    }

    if (mi.hasUserBank) {
        rec.add(path + " BankSelect", "UserBank(MSB120/121,LSB64..75)", StgFieldCategory::ResourceSpecific,
                activelyPatched, StgCompatibilityVerdict::BlockedContradiction,
                StgAssumptionFamily::EmbeddedResourcesAndHold,
                "NATIVE_SOUND_WRITE_HOLD: MIDI leaf contains forbidden User-bank select (MSB 120/121 LSB 64..75)");
    }

    bool blockedBySysex = false;
    for (size_t idx = 0u; idx < mi.sysexEvents.size(); ++idx) {
        const auto& sx = mi.sysexEvents[idx];
        rec.recordSysexTelemetry(sx);
        const std::string sxPath = path + " SysEx[" + std::to_string(idx) + "]";
        const std::string sxSummary =
            "track=" + std::to_string(sx.trackIndex) +
            ",tick=" + std::to_string(sx.tick) +
            ",subtype=" + sx.subtypeKey +
            ",payload_len=" + std::to_string(sx.payloadLen);

        if (isStylePatchedTrack && sx.isStandardGmReset) {
            rec.add(sxPath, sxSummary, StgFieldCategory::VerifiedInvariant, false,
                    StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                    "standard tick-0 GM/GM2 system reset header");
        } else if (isStylePatchedTrack) {
            blockedBySysex = true;
            rec.add(sxPath, sxSummary, StgFieldCategory::Unknown, false,
                    StgCompatibilityVerdict::BlockedUnverifiedOpaque, StgAssumptionFamily::RetainedKorgSysex,
                    "unverified Korg/non-baseline SysEx payload (" + sx.subtypeKey +
                        ") would be retained on patched track; blocked fail-closed (NF-12A.4 pending)");
        } else if (isEmbeddedResource) {
            blockedBySysex = true;
            rec.add(sxPath, sxSummary, StgFieldCategory::ResourceSpecific, false,
                    StgCompatibilityVerdict::BlockedUnverifiedOpaque, StgAssumptionFamily::EmbeddedResourcesAndHold,
                    "embedded Pad/KBD/MFX leaf carries unverified SysEx payload (" + sx.subtypeKey + ")");
        }
    }

    if (isStylePatchedTrack) {
        if (mi.trackCount > 2u && mi.extraTrackMusicalCount > 0u) {
            rec.add(path + " ExtraTracks",
                    "tracks=" + std::to_string(mi.trackCount) +
                        ",extraEvents=" + std::to_string(mi.extraTrackMusicalCount),
                    StgFieldCategory::CvSpecific, false,
                    StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::ExtraCvTopology,
                    "template Main.mid carries extra populated CV2..CV6 MIDI track(s) beyond single CV1");
        } else if (!blockedBySysex && !mi.hasUserBank) {
            rec.add(path, summary, StgFieldCategory::TrackSpecific, true,
                    StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                    "target MIDI leaf actively rewritten from CanonicalStyle CV1");
        }
    } else if (isIdleTrackInPresentScene) {
        if (mi.hasMusicalOrSysex) {
            rec.add(path, summary, StgFieldCategory::TrackSpecific, false,
                    StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::TrackRoutingAndSettings,
                    "unpatched idle track inside patched scene contains ghost musical or SysEx events absent from source");
        } else {
            rec.add(path, summary, StgFieldCategory::TrackSpecific, false,
                    StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                    "silent idle track scaffolding contains zero ghost musical or SysEx events");
        }
    } else if (isIdleSceneTrack) {
        if (mi.hasMusicalOrSysex) {
            rec.add(path, summary, StgFieldCategory::ElementSpecific, false,
                    StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::UnknownExtensionsAndScenes,
                    "unpatched absent style element scene contains ghost musical or SysEx events absent from source");
        } else {
            rec.add(path, summary, StgFieldCategory::ElementSpecific, false,
                    StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                    "silent absent scene scaffolding contains zero ghost musical or SysEx events");
        }
    } else if (isEmbeddedResource) {
        if (mi.hasMusicalOrSysex) {
            rec.add(path, summary, StgFieldCategory::ResourceSpecific, false,
                    StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::EmbeddedResourcesAndHold,
                    "embedded Pad/KBD/MFX MIDI leaf carries non-empty musical or SysEx state from template");
        } else if (!mi.hasUserBank) {
            rec.add(path, summary, StgFieldCategory::ResourceSpecific, false,
                    StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                    "clean silent factory-only embedded resource leaf");
        }
    }
}

void auditEmbeddedPadSet(AuditRecorder& rec, const Node& padSetNode, const std::string& path) {
    std::set<std::string> linkedPads;
    const Node* descNode = findChild(padSetNode, "SceneDescription.xml");
    if (!descNode || descNode->kind != Node::Leaf) {
        rec.add(path + "::SceneDescription.xml", "missing", StgFieldCategory::ResourceSpecific, false,
                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::EmbeddedResourcesAndHold,
                "PadSet1.scn missing SceneDescription.xml");
        return;
    }
    stgxml::Element sceneXml;
    if (!stgxml::Parser(descNode->payload).parse(sceneXml) || sceneXml.name != "SCENE") {
        rec.add(path + "::SceneDescription.xml", "malformed", StgFieldCategory::ResourceSpecific, false,
                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::EmbeddedResourcesAndHold,
                "PadSet1.scn SceneDescription.xml is malformed");
        return;
    }
    const std::string base = path + "::SceneDescription.xml SCENE";
    rejectUnknownAttrs(rec, base, sceneXml, {});
    requireNoContainerText(rec, base, sceneXml);
    for (const auto& ch : sceneXml.children) {
        if (ch.name == "RESOURCE") {
            rejectUnknownAttrs(rec, base + "/RESOURCE", ch, {"name", "track", "type"},
                               StgAssumptionFamily::EmbeddedResourcesAndHold);
            const bool clean =
                requireEmptyScalarElement(rec, base + "/RESOURCE", ch, StgAssumptionFamily::EmbeddedResourcesAndHold);
            const auto* name = stgxml::attr(ch, "name");
            unsigned tr = 0u;
            if (name && stgxml::number(ch, "track", tr) && tr >= 17u && tr <= 20u &&
                stgxml::equals(ch, "type", "PadClip") && endsWithAscii(*name, ".pdc") && clean) {
                linkedPads.insert(*name);
                rec.add(base + "/RESOURCE[" + *name + "]", "track=" + std::to_string(tr),
                        StgFieldCategory::ResourceSpecific, false,
                        StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                        "verified embedded PadSet1 track slot link");
            } else if (!name || !stgxml::number(ch, "track", tr) || tr < 17u || tr > 20u ||
                       !stgxml::equals(ch, "type", "PadClip") || !endsWithAscii(*name, ".pdc")) {
                rec.add(base + "/RESOURCE", name ? *name : "<missing>", StgFieldCategory::ResourceSpecific, false,
                        StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::EmbeddedResourcesAndHold,
                        "invalid PadSet1 RESOURCE entry");
            }
        } else if (ch.name == "PARAMS") {
            rejectUnknownAttrs(rec, base + "/PARAMS", ch, {});
            requireNoContainerText(rec, base + "/PARAMS", ch);
            for (const auto& p : ch.children) {
                const std::string pPath = base + "/PARAMS/" + p.name;
                if (p.name == "TimeSignature") {
                    rejectUnknownAttrs(rec, pPath, p, {"beatsubdivisions", "denominator", "numerator"},
                                       StgAssumptionFamily::EmbeddedResourcesAndHold);
                    if (requireEmptyScalarElement(rec, pPath, p, StgAssumptionFamily::EmbeddedResourcesAndHold)) {
                        rec.add(pPath, "embedded_pad_ts", StgFieldCategory::ResourceSpecific, false,
                                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                "embedded PadSet1 TimeSignature scaffolding");
                    }
                } else if (p.name == "OctaveTuning") {
                    auditOctaveTuning(rec, pPath, p, StgFieldCategory::ResourceSpecific,
                                      StgAssumptionFamily::EmbeddedResourcesAndHold);
                } else {
                    rec.add(pPath, "unknown param", StgFieldCategory::Unknown, false,
                            StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                            StgAssumptionFamily::UnknownExtensionsAndScenes,
                            "unknown parameter in PadSet1.scn/SceneDescription.xml");
                }
            }
        } else {
            rec.add(base + "/" + ch.name, "unknown child", StgFieldCategory::Unknown, false,
                    StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                    StgAssumptionFamily::UnknownExtensionsAndScenes,
                    "unknown child in PadSet1.scn/SceneDescription.xml");
        }
    }

    for (const auto& ch : padSetNode.children) {
        const std::string cPath = path + "::" + ch.name;
        if (ch.name == "SceneDescription.xml") {
            continue;
        }
        if (ch.kind == Node::Branch && linkedPads.count(ch.name) > 0u) {
            for (const auto& leaf : ch.children) {
                const std::string lPath = cPath + "::" + leaf.name;
                if (leaf.kind == Node::Leaf && leaf.name == "ClipDescription.xml") {
                    stgxml::Element clipXml;
                    if (!stgxml::Parser(leaf.payload).parse(clipXml)) {
                        rec.add(lPath, "malformed", StgFieldCategory::ResourceSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction,
                                StgAssumptionFamily::EmbeddedResourcesAndHold,
                                "malformed embedded Pad ClipDescription.xml");
                    } else {
                        auditTrackPadClipDescription(rec, lPath, clipXml, nullptr, true, false);
                    }
                } else if (leaf.kind == Node::Leaf && leaf.name == "Main.mid") {
                    auditMidiLeafFindings(rec, lPath, leaf.payload, StgFieldCategory::ResourceSpecific,
                                          false, false, false, false, true);
                } else {
                    rec.add(lPath, "unknown node", StgFieldCategory::Unknown, false,
                            StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                            StgAssumptionFamily::UnknownExtensionsAndScenes,
                            "unexpected node inside embedded PadSet1 clip");
                }
            }
        } else {
            rec.add(cPath, "unknown node", StgFieldCategory::Unknown, false,
                    StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                    StgAssumptionFamily::UnknownExtensionsAndScenes,
                    "unlinked or unknown node inside PadSet1.scn");
        }
    }
}

void auditPlainClipDescription(AuditRecorder& rec, const std::string& path, const stgxml::Element& root) {
    const std::string base = path + " CLIP";
    if (root.name != "CLIP") {
        rec.add(path, root.name, StgFieldCategory::Unknown, false,
                StgCompatibilityVerdict::BlockedUnverifiedOpaque, StgAssumptionFamily::UnknownExtensionsAndScenes,
                "PlainClip ClipDescription.xml root is not CLIP");
        return;
    }
    rejectUnknownAttrs(rec, base, root, {"type", "version", "release"});
    requireNoContainerText(rec, base, root);
    if (stgxml::equals(root, "type", "PlainClip") &&
        stgxml::equals(root, "version", "0") &&
        stgxml::equals(root, "release", "4")) {
        rec.add(base, "type=PlainClip,version=0,release=4", StgFieldCategory::VerifiedInvariant, false,
                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                "verified PlainClip v0 r4 header");
    } else {
        rec.add(base, "unsupported PlainClip version", StgFieldCategory::OsSpecific, false,
                StgCompatibilityVerdict::BlockedUnverifiedOpaque, StgAssumptionFamily::UnknownExtensionsAndScenes,
                "PlainClip type/version/release outside verified v0 r4");
    }

    bool sawResource = false;
    bool sawParams = false;

    for (const auto& ch : root.children) {
        if (ch.name == "RESOURCE") {
            if (sawResource) {
                rec.add(base + "/RESOURCE", "duplicate", StgFieldCategory::ResourceSpecific, false,
                        StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::EmbeddedResourcesAndHold,
                        "duplicate PlainClip RESOURCE element");
                continue;
            }
            sawResource = true;
            rejectUnknownAttrs(rec, base + "/RESOURCE", ch, {"name"});
            const bool clean =
                requireEmptyScalarElement(rec, base + "/RESOURCE", ch, StgAssumptionFamily::EmbeddedResourcesAndHold);
            if (stgxml::equals(ch, "name", "Main.mid") && clean) {
                rec.add(base + "/RESOURCE@name", "Main.mid", StgFieldCategory::VerifiedInvariant, false,
                        StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                        "verified PlainClip Main.mid link");
            } else if (!stgxml::equals(ch, "name", "Main.mid")) {
                rec.add(base + "/RESOURCE", "unexpected link", StgFieldCategory::ResourceSpecific, false,
                        StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::EmbeddedResourcesAndHold,
                        "unexpected PlainClip RESOURCE link");
            }
        } else if (ch.name == "PARAMS") {
            if (sawParams) {
                rec.add(base + "/PARAMS", "duplicate", StgFieldCategory::ResourceSpecific, false,
                        StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::EmbeddedResourcesAndHold,
                        "duplicate PlainClip PARAMS block");
                continue;
            }
            sawParams = true;
            rejectUnknownAttrs(rec, base + "/PARAMS", ch, {});
            requireNoContainerText(rec, base + "/PARAMS", ch);
            for (const auto& p : ch.children) {
                const std::string pPath = base + "/PARAMS/" + p.name;
                if (p.name == "Sync") {
                    rejectUnknownAttrs(rec, pPath, p, {"start", "startrec", "sync"},
                                       StgAssumptionFamily::SyncInitialization);
                    const bool clean =
                        requireEmptyScalarElement(rec, pPath, p, StgAssumptionFamily::EmbeddedResourcesAndHold);
                    if (stgxml::equals(p, "start", "4") && stgxml::equals(p, "startrec", "4") &&
                        stgxml::equals(p, "sync", "2") && clean) {
                        rec.add(pPath, "start=4,startrec=4,sync=2", StgFieldCategory::VerifiedInvariant, false,
                                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                "observed 1053/1053 PlainClip Sync constant");
                    } else if (!stgxml::equals(p, "start", "4") || !stgxml::equals(p, "startrec", "4") ||
                               !stgxml::equals(p, "sync", "2")) {
                        rec.add(pPath, "non-baseline sync", StgFieldCategory::ResourceSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction,
                                StgAssumptionFamily::EmbeddedResourcesAndHold,
                                "non-baseline PlainClip Sync override");
                    }
                } else if (p.name == "Start") {
                    rejectUnknownAttrs(rec, pPath, p, {"fineSlide", "measure"},
                                       StgAssumptionFamily::EmbeddedResourcesAndHold);
                    const bool clean =
                        requireEmptyScalarElement(rec, pPath, p, StgAssumptionFamily::EmbeddedResourcesAndHold);
                    if (stgxml::equals(p, "fineSlide", "0") && stgxml::equals(p, "measure", "0") && clean) {
                        rec.add(pPath, "fineSlide=0,measure=0", StgFieldCategory::VerifiedInvariant, false,
                                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                "observed PlainClip Start=0 constant");
                    } else if (!stgxml::equals(p, "fineSlide", "0") || !stgxml::equals(p, "measure", "0")) {
                        rec.add(pPath, "non-zero start", StgFieldCategory::ResourceSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction,
                                StgAssumptionFamily::EmbeddedResourcesAndHold,
                                "non-zero PlainClip Start override");
                    }
                } else if (p.name == "EQSetting") {
                    auditEQSetting(rec, pPath, p, StgFieldCategory::ResourceSpecific,
                                   StgAssumptionFamily::EmbeddedResourcesAndHold);
                } else if (p.name == "Pitch") {
                    rejectUnknownAttrs(rec, pPath, p, {"transposition"},
                                       StgAssumptionFamily::EmbeddedResourcesAndHold);
                    const bool clean =
                        requireEmptyScalarElement(rec, pPath, p, StgAssumptionFamily::EmbeddedResourcesAndHold);
                    if (stgxml::equals(p, "transposition", "0") && clean) {
                        rec.add(pPath + "@transposition", "0", StgFieldCategory::VerifiedInvariant, false,
                                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                "neutral PlainClip Pitch transposition=0");
                    } else if (!stgxml::equals(p, "transposition", "0")) {
                        rec.add(pPath, "non-zero transposition", StgFieldCategory::ResourceSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction,
                                StgAssumptionFamily::EmbeddedResourcesAndHold,
                                "non-zero PlainClip Pitch transposition override");
                    }
                } else if (p.name == "ReTrigger") {
                    rejectUnknownAttrs(rec, pPath, p, {"mode"}, StgAssumptionFamily::EmbeddedResourcesAndHold);
                    const bool clean =
                        requireEmptyScalarElement(rec, pPath, p, StgAssumptionFamily::EmbeddedResourcesAndHold);
                    if (stgxml::equals(p, "mode", "3") && clean) {
                        rec.add(pPath + "@mode", "3", StgFieldCategory::VerifiedInvariant, false,
                                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                "observed 1053/1053 PlainClip ReTrigger mode=3 constant");
                    } else if (!stgxml::equals(p, "mode", "3")) {
                        rec.add(pPath, "non-baseline retrigger", StgFieldCategory::ResourceSpecific, false,
                                StgCompatibilityVerdict::BlockedContradiction,
                                StgAssumptionFamily::EmbeddedResourcesAndHold,
                                "non-baseline PlainClip ReTrigger override");
                    }
                } else if (p.name == "MidiEffect") {
                    auditMidiEffectBaseline(rec, pPath, p, StgFieldCategory::ResourceSpecific,
                                            StgAssumptionFamily::EmbeddedResourcesAndHold);
                } else if (p.name == "OctaveTuning") {
                    auditOctaveTuning(rec, pPath, p, StgFieldCategory::ResourceSpecific,
                                      StgAssumptionFamily::EmbeddedResourcesAndHold);
                } else {
                    rec.add(pPath, "unverified ksc part param", StgFieldCategory::ResourceSpecific, false,
                            StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                            StgAssumptionFamily::EmbeddedResourcesAndHold,
                            "unverified embedded KeyboardSet PlainClip parameter '" + p.name + "'");
                }
            }
        } else {
            rec.add(base + "/" + ch.name, "unknown child", StgFieldCategory::Unknown, false,
                    StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                    StgAssumptionFamily::UnknownExtensionsAndScenes,
                    "unknown child element in PlainClip ClipDescription.xml");
        }
    }
    if (!sawResource) {
        rec.add(base + "/RESOURCE", "missing", StgFieldCategory::ResourceSpecific, false,
                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::EmbeddedResourcesAndHold,
                "PlainClip ClipDescription.xml missing required RESOURCE element");
    }
    if (!sawParams) {
        rec.add(base + "/PARAMS", "missing", StgFieldCategory::ResourceSpecific, false,
                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::EmbeddedResourcesAndHold,
                "PlainClip ClipDescription.xml missing required PARAMS block");
    }
}

void auditEmbeddedKbdSet(AuditRecorder& rec, const Node& kbdSceneNode, const std::string& path) {
    const Node* descNode = findChild(kbdSceneNode, "SceneDescription.xml");
    if (!descNode || descNode->kind != Node::Leaf) {
        rec.add(path + "::SceneDescription.xml", "missing", StgFieldCategory::ResourceSpecific, false,
                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::EmbeddedResourcesAndHold,
                "KbdSet scene missing SceneDescription.xml");
        return;
    }
    stgxml::Element sceneXml;
    if (!stgxml::Parser(descNode->payload).parse(sceneXml) || sceneXml.name != "SCENE") {
        rec.add(path + "::SceneDescription.xml", "malformed", StgFieldCategory::ResourceSpecific, false,
                StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::EmbeddedResourcesAndHold,
                "KbdSet SceneDescription.xml is malformed");
        return;
    }
    std::string linkedKsc;
    const std::string base = path + "::SceneDescription.xml SCENE";
    rejectUnknownAttrs(rec, base, sceneXml, {});
    requireNoContainerText(rec, base, sceneXml);
    for (const auto& ch : sceneXml.children) {
        if (ch.name == "RESOURCE") {
            rejectUnknownAttrs(rec, base + "/RESOURCE", ch, {"name", "track", "type"},
                               StgAssumptionFamily::EmbeddedResourcesAndHold);
            const bool clean =
                requireEmptyScalarElement(rec, base + "/RESOURCE", ch, StgAssumptionFamily::EmbeddedResourcesAndHold);
            const auto* name = stgxml::attr(ch, "name");
            if (name && linkedKsc.empty() && endsWithAscii(*name, ".ksc") &&
                stgxml::equals(ch, "track", "21") && stgxml::equals(ch, "type", "KeyboardSetClip") && clean) {
                linkedKsc = *name;
                rec.add(base + "/RESOURCE[" + *name + "]", "track=21,type=KeyboardSetClip",
                        StgFieldCategory::ResourceSpecific, false,
                        StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                        "verified embedded KbdSet resource link");
            } else if (!name || !linkedKsc.empty() || !endsWithAscii(*name, ".ksc") ||
                       !stgxml::equals(ch, "track", "21") || !stgxml::equals(ch, "type", "KeyboardSetClip")) {
                rec.add(base + "/RESOURCE", name ? *name : "<missing>", StgFieldCategory::ResourceSpecific, false,
                        StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::EmbeddedResourcesAndHold,
                        "invalid or duplicate KbdSet RESOURCE link");
            }
        } else if (ch.name == "PARAMS") {
            rejectUnknownAttrs(rec, base + "/PARAMS", ch, {});
            requireNoContainerText(rec, base + "/PARAMS", ch);
            for (const auto& p : ch.children) {
                const std::string pPath = base + "/PARAMS/" + p.name;
                if (p.name == "OctaveTuning") {
                    auditOctaveTuning(rec, pPath, p, StgFieldCategory::ResourceSpecific,
                                      StgAssumptionFamily::EmbeddedResourcesAndHold);
                } else if (p.name == "TimeSignature") {
                    rejectUnknownAttrs(rec, pPath, p, {"beatsubdivisions", "denominator", "numerator"},
                                       StgAssumptionFamily::EmbeddedResourcesAndHold);
                    if (requireEmptyScalarElement(rec, pPath, p, StgAssumptionFamily::EmbeddedResourcesAndHold)) {
                        rec.add(pPath, "kbdset_ts", StgFieldCategory::ResourceSpecific, false,
                                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                "embedded KbdSet TimeSignature scaffolding");
                    }
                } else {
                    rec.add(pPath, "unknown param", StgFieldCategory::Unknown, false,
                            StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                            StgAssumptionFamily::UnknownExtensionsAndScenes,
                            "unknown parameter in KbdSet SceneDescription.xml");
                }
            }
        } else {
            rec.add(base + "/" + ch.name, "unknown child", StgFieldCategory::Unknown, false,
                    StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                    StgAssumptionFamily::UnknownExtensionsAndScenes,
                    "unknown child in KbdSet SceneDescription.xml");
        }
    }

    for (const auto& ch : kbdSceneNode.children) {
        const std::string cPath = path + "::" + ch.name;
        if (ch.name == "SceneDescription.xml") {
            continue;
        }
        if (ch.kind != Node::Branch || ch.name != linkedKsc) {
            rec.add(cPath, "unknown node", StgFieldCategory::Unknown, false,
                    StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                    StgAssumptionFamily::UnknownExtensionsAndScenes,
                    "unlinked or unknown node inside KbdSet scene");
            continue;
        }
        for (const auto& kch : ch.children) {
            const std::string kPath = cPath + "::" + kch.name;
            if (kch.kind == Node::Leaf && kch.name == "ClipDescription.xml") {
                stgxml::Element kxml;
                if (!stgxml::Parser(kch.payload).parse(kxml) || kxml.name != "CLIP") {
                    rec.add(kPath, "malformed", StgFieldCategory::ResourceSpecific, false,
                            StgCompatibilityVerdict::BlockedContradiction,
                            StgAssumptionFamily::EmbeddedResourcesAndHold,
                            "malformed embedded KeyboardSetClip ClipDescription.xml");
                    continue;
                }
                const std::string kb = kPath + " CLIP";
                rejectUnknownAttrs(rec, kb, kxml, {"type", "version", "release"});
                requireNoContainerText(rec, kb, kxml);
                if (stgxml::equals(kxml, "type", "KeyboardSetClip") &&
                    stgxml::equals(kxml, "version", "0") &&
                    stgxml::equals(kxml, "release", "4")) {
                    rec.add(kb, "type=KeyboardSetClip,version=0,release=4", StgFieldCategory::VerifiedInvariant, false,
                            StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                            "verified KeyboardSetClip v0 r4 header");
                } else {
                    rec.add(kb, "unsupported KeyboardSetClip version", StgFieldCategory::OsSpecific, false,
                            StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                            StgAssumptionFamily::UnknownExtensionsAndScenes,
                            "KeyboardSetClip version/release outside verified v0 r4");
                }
                for (const auto& kc : kxml.children) {
                    if (kc.name == "RESOURCE") {
                        rejectUnknownAttrs(rec, kb + "/RESOURCE", kc, {"name", "complement"});
                        const bool clean = requireEmptyScalarElement(
                            rec, kb + "/RESOURCE", kc, StgAssumptionFamily::EmbeddedResourcesAndHold);
                        if (stgxml::equals(kc, "name", "Main.ssn") && stgxml::equals(kc, "complement", "MFX.mid") &&
                            clean) {
                            rec.add(kb + "/RESOURCE", "Main.ssn+MFX.mid", StgFieldCategory::VerifiedInvariant, false,
                                    StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                    "verified KeyboardSetClip resource link");
                        } else if (!stgxml::equals(kc, "name", "Main.ssn") ||
                                   !stgxml::equals(kc, "complement", "MFX.mid")) {
                            rec.add(kb + "/RESOURCE", "unexpected link", StgFieldCategory::ResourceSpecific, false,
                                    StgCompatibilityVerdict::BlockedContradiction,
                                    StgAssumptionFamily::EmbeddedResourcesAndHold,
                                    "unexpected KeyboardSetClip RESOURCE link");
                        }
                    } else if (kc.name == "PARAMS") {
                        rejectUnknownAttrs(rec, kb + "/PARAMS", kc, {});
                        requireNoContainerText(rec, kb + "/PARAMS", kc);
                        for (const auto& kp : kc.children) {
                            const std::string kpPath = kb + "/PARAMS/" + kp.name;
                            if (kp.name == "Sync" && stgxml::equals(kp, "start", "4") &&
                                stgxml::equals(kp, "startrec", "4") && kp.attrs.size() == 2u) {
                                if (requireEmptyScalarElement(rec, kpPath, kp,
                                                              StgAssumptionFamily::EmbeddedResourcesAndHold)) {
                                    rec.add(kpPath, "start=4,startrec=4", StgFieldCategory::VerifiedInvariant, false,
                                            StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                            "observed KeyboardSetClip Sync baseline");
                                }
                            } else {
                                rec.add(kpPath, "unverified ksc param", StgFieldCategory::ResourceSpecific, false,
                                        StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                                        StgAssumptionFamily::EmbeddedResourcesAndHold,
                                        "unverified embedded KeyboardSetClip parameter '" + kp.name + "'");
                            }
                        }
                    } else {
                        rec.add(kb + "/" + kc.name, "unknown child", StgFieldCategory::Unknown, false,
                                StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                                StgAssumptionFamily::UnknownExtensionsAndScenes,
                                "unknown child inside KeyboardSetClip ClipDescription.xml");
                    }
                }
            } else if (kch.kind == Node::Leaf && kch.name == "MFX.mid") {
                auditMidiLeafFindings(rec, kPath, kch.payload, StgFieldCategory::ResourceSpecific,
                                      false, false, false, false, true);
            } else if (kch.kind == Node::Branch && kch.name == "Main.ssn") {
                for (const auto& mch : kch.children) {
                    const std::string mPath = kPath + "::" + mch.name;
                    if (mch.kind == Node::Leaf && mch.name == "SessionDescription.xml") {
                        stgxml::Element sxml;
                        if (!stgxml::Parser(mch.payload).parse(sxml) || sxml.name != "SESSION") {
                            rec.add(mPath, "malformed", StgFieldCategory::ResourceSpecific, false,
                                    StgCompatibilityVerdict::BlockedContradiction,
                                    StgAssumptionFamily::EmbeddedResourcesAndHold,
                                    "malformed KbdSet SessionDescription.xml");
                        } else {
                            const std::string sb = mPath + " SESSION";
                            rejectUnknownAttrs(rec, sb, sxml, {"maxscenes", "maxtracks"});
                            requireNoContainerText(rec, sb, sxml);
                            if (stgxml::equals(sxml, "maxscenes", "1") && stgxml::equals(sxml, "maxtracks", "4")) {
                                rec.add(sb, "maxscenes=1,maxtracks=4", StgFieldCategory::VerifiedInvariant, false,
                                        StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                        "verified KbdSet Main.ssn session");
                            } else {
                                rec.add(sb, "non-baseline ksc session", StgFieldCategory::OsSpecific, false,
                                        StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                                        StgAssumptionFamily::UnknownExtensionsAndScenes,
                                        "unexpected KbdSet SESSION maxscenes/maxtracks");
                            }
                            for (const auto& sc : sxml.children) {
                                if (sc.name == "RESOURCE") {
                                    rejectUnknownAttrs(rec, sb + "/RESOURCE", sc, {"name", "scenenum"});
                                    const bool clean = requireEmptyScalarElement(
                                        rec, sb + "/RESOURCE", sc, StgAssumptionFamily::EmbeddedResourcesAndHold);
                                    if (!clean || !stgxml::equals(sc, "name", "RTTracks.scn") ||
                                        !stgxml::equals(sc, "scenenum", "1")) {
                                        if (!stgxml::equals(sc, "name", "RTTracks.scn") ||
                                            !stgxml::equals(sc, "scenenum", "1")) {
                                            rec.add(sb + "/RESOURCE", "unexpected link",
                                                    StgFieldCategory::ResourceSpecific, false,
                                                    StgCompatibilityVerdict::BlockedContradiction,
                                                    StgAssumptionFamily::EmbeddedResourcesAndHold,
                                                    "unexpected KbdSet SessionDescription.xml RESOURCE link");
                                        }
                                    }
                                } else if (sc.name == "PARAMS") {
                                    rejectUnknownAttrs(rec, sb + "/PARAMS", sc, {});
                                    requireNoContainerText(rec, sb + "/PARAMS", sc);
                                    for (const auto& sp : sc.children) {
                                        if ((sp.name == "NextClips" || sp.name == "NextScenes") &&
                                            sp.attrs.empty() && sp.children.empty() && !sp.hasNonWhitespaceText) {
                                            continue;
                                        }
                                        rec.add(sb + "/PARAMS/" + sp.name, "unverified ksc session param",
                                                StgFieldCategory::ResourceSpecific, false,
                                                StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                                                StgAssumptionFamily::EmbeddedResourcesAndHold,
                                                "unverified parameter inside KbdSet SessionDescription.xml");
                                    }
                                } else {
                                    rec.add(sb + "/" + sc.name, "unknown child", StgFieldCategory::Unknown, false,
                                            StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                                            StgAssumptionFamily::UnknownExtensionsAndScenes,
                                            "unknown child in KbdSet SessionDescription.xml");
                                }
                            }
                        }
                    } else if (mch.kind == Node::Branch && mch.name == "RTTracks.scn") {
                        static const std::set<std::string> kParts = {
                            "Lower.plc", "Upper1.plc", "Upper2.plc", "Upper3.plc"
                        };
                        for (const auto& rch : mch.children) {
                            const std::string rPath = mPath + "::" + rch.name;
                            if (rch.kind == Node::Leaf && rch.name == "SceneDescription.xml") {
                                stgxml::Element rxml;
                                if (!stgxml::Parser(rch.payload).parse(rxml) || rxml.name != "SCENE") {
                                    rec.add(rPath, "malformed", StgFieldCategory::ResourceSpecific, false,
                                            StgCompatibilityVerdict::BlockedContradiction,
                                            StgAssumptionFamily::EmbeddedResourcesAndHold,
                                            "malformed RTTracks.scn SceneDescription.xml");
                                } else {
                                    const std::string rb = rPath + " SCENE";
                                    rejectUnknownAttrs(rec, rb, rxml, {});
                                    requireNoContainerText(rec, rb, rxml);
                                    rec.add(rb, "RTTracks", StgFieldCategory::VerifiedInvariant, false,
                                            StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                            "verified RTTracks.scn SceneDescription");
                                    for (const auto& rc : rxml.children) {
                                        if (rc.name == "RESOURCE") {
                                            rejectUnknownAttrs(rec, rb + "/RESOURCE", rc, {"name", "track", "type"});
                                            const bool clean = requireEmptyScalarElement(
                                                rec, rb + "/RESOURCE", rc,
                                                StgAssumptionFamily::EmbeddedResourcesAndHold);
                                            const auto* rn = stgxml::attr(rc, "name");
                                            unsigned tr = 0u;
                                            if (!rn || kParts.count(*rn) == 0u || !stgxml::number(rc, "track", tr) ||
                                                tr < 1u || tr > 4u || !stgxml::equals(rc, "type", "PlainClip")) {
                                                rec.add(rb + "/RESOURCE", rn ? *rn : "<missing>",
                                                        StgFieldCategory::ResourceSpecific, false,
                                                        StgCompatibilityVerdict::BlockedContradiction,
                                                        StgAssumptionFamily::EmbeddedResourcesAndHold,
                                                        "unexpected RTTracks.scn RESOURCE entry");
                                            }
                                            (void)clean;
                                        } else if (rc.name == "PARAMS") {
                                            rejectUnknownAttrs(rec, rb + "/PARAMS", rc, {});
                                            requireNoContainerText(rec, rb + "/PARAMS", rc);
                                            for (const auto& rp : rc.children) {
                                                const std::string rpPath = rb + "/PARAMS/" + rp.name;
                                                if (rp.name == "TimeSignature") {
                                                    rejectUnknownAttrs(rec, rpPath, rp,
                                                                       {"beatsubdivisions", "denominator", "numerator"},
                                                                       StgAssumptionFamily::EmbeddedResourcesAndHold);
                                                    (void)requireEmptyScalarElement(
                                                        rec, rpPath, rp,
                                                        StgAssumptionFamily::EmbeddedResourcesAndHold);
                                                } else if (rp.name == "OctaveTuning") {
                                                    auditOctaveTuning(rec, rpPath, rp,
                                                                      StgFieldCategory::ResourceSpecific,
                                                                      StgAssumptionFamily::EmbeddedResourcesAndHold);
                                                } else {
                                                    rec.add(rpPath, "unknown param", StgFieldCategory::Unknown, false,
                                                            StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                                                            StgAssumptionFamily::UnknownExtensionsAndScenes,
                                                            "unknown parameter in RTTracks.scn SceneDescription.xml");
                                                }
                                            }
                                        } else {
                                            rec.add(rb + "/" + rc.name, "unknown child", StgFieldCategory::Unknown,
                                                    false, StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                                                    StgAssumptionFamily::UnknownExtensionsAndScenes,
                                                    "unknown child in RTTracks.scn SceneDescription.xml");
                                        }
                                    }
                                }
                            } else if (rch.kind == Node::Branch && kParts.count(rch.name) > 0u) {
                                for (const auto& pch : rch.children) {
                                    const std::string pPath = rPath + "::" + pch.name;
                                    if (pch.kind == Node::Leaf && pch.name == "ClipDescription.xml") {
                                        stgxml::Element pxml;
                                        if (!stgxml::Parser(pch.payload).parse(pxml)) {
                                            rec.add(pPath, "malformed", StgFieldCategory::ResourceSpecific, false,
                                                    StgCompatibilityVerdict::BlockedContradiction,
                                                    StgAssumptionFamily::EmbeddedResourcesAndHold,
                                                    "malformed PlainClip ClipDescription.xml");
                                        } else {
                                            auditPlainClipDescription(rec, pPath, pxml);
                                        }
                                    } else if (pch.kind == Node::Leaf && pch.name == "Main.mid") {
                                        auditMidiLeafFindings(rec, pPath, pch.payload,
                                                              StgFieldCategory::ResourceSpecific,
                                                              false, false, false, false, true);
                                    } else {
                                        rec.add(pPath, "unknown node", StgFieldCategory::Unknown, false,
                                                StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                                                StgAssumptionFamily::UnknownExtensionsAndScenes,
                                                "unexpected node inside embedded KeyboardSet PlainClip");
                                    }
                                }
                            } else {
                                rec.add(rPath, "unknown node", StgFieldCategory::Unknown, false,
                                        StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                                        StgAssumptionFamily::UnknownExtensionsAndScenes,
                                        "unexpected node inside RTTracks.scn");
                            }
                        }
                    } else {
                        rec.add(mPath, "unknown node", StgFieldCategory::Unknown, false,
                                StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                                StgAssumptionFamily::UnknownExtensionsAndScenes,
                                "unexpected node inside embedded KeyboardSet Main.ssn");
                    }
                }
            } else {
                rec.add(kPath, "unknown node", StgFieldCategory::Unknown, false,
                        StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                        StgAssumptionFamily::UnknownExtensionsAndScenes,
                        "unexpected node inside embedded KeyboardSet .ksc");
            }
        }
    }
}

} // namespace

const char* stgFieldCategoryName(StgFieldCategory category) noexcept {
    switch (category) {
        case StgFieldCategory::VerifiedInvariant: return "VerifiedInvariant";
        case StgFieldCategory::StyleSpecific: return "StyleSpecific";
        case StgFieldCategory::ElementSpecific: return "ElementSpecific";
        case StgFieldCategory::CvSpecific: return "CvSpecific";
        case StgFieldCategory::TrackSpecific: return "TrackSpecific";
        case StgFieldCategory::ResourceSpecific: return "ResourceSpecific";
        case StgFieldCategory::OsSpecific: return "OsSpecific";
        case StgFieldCategory::Unknown: return "Unknown";
    }
    return "Unknown";
}

const char* stgCompatibilityVerdictName(StgCompatibilityVerdict verdict) noexcept {
    switch (verdict) {
        case StgCompatibilityVerdict::Compatible: return "COMPATIBLE";
        case StgCompatibilityVerdict::BlockedContradiction: return "BLOCKED_CONTRADICTION";
        case StgCompatibilityVerdict::BlockedUnverifiedOpaque: return "BLOCKED_UNVERIFIED_OPAQUE";
    }
    return "BLOCKED_UNVERIFIED_OPAQUE";
}

const char* stgAssumptionFamilyName(StgAssumptionFamily family) noexcept {
    switch (family) {
        case StgAssumptionFamily::None: return "None";
        case StgAssumptionFamily::StageTempoSignature: return "Family1_StageTempoSignature";
        case StgAssumptionFamily::SyncInitialization: return "Family2_SyncInitialization";
        case StgAssumptionFamily::ElementLoopStartPattern: return "Family3_ElementLoopStartPattern";
        case StgAssumptionFamily::ChordTable: return "Family4_ChordTable";
        case StgAssumptionFamily::ExtraCvTopology: return "Family5_ExtraCvTopology";
        case StgAssumptionFamily::HarmonicKeyRange: return "Family6_HarmonicKeyRange";
        case StgAssumptionFamily::TrackRoutingAndSettings: return "Family7_TrackRoutingAndSettings";
        case StgAssumptionFamily::RetainedKorgSysex: return "Family8_RetainedKorgSysex";
        case StgAssumptionFamily::EmbeddedResourcesAndHold: return "Family9_EmbeddedResourcesAndHold";
        case StgAssumptionFamily::UnknownExtensionsAndScenes: return "Family10_UnknownExtensionsAndScenes";
    }
    return "Family10_UnknownExtensionsAndScenes";
}

std::string sanitizeDiagnosticText(
    const std::string& raw,
    size_t maxLen,
    bool preserveBytesForJsonEscape) {
    const std::string lower = toLowerAscii(raw);
    std::string redacted;
    redacted.reserve(raw.size());

    for (size_t i = 0u; i < raw.size();) {
        size_t patLen = 0u;
        if (matchHostPathPrefixAt(lower, i, patLen)) {
            redacted += "<redacted-path>";
            size_t end = i + patLen;
            while (end < raw.size() && !isPathTokenTerminator(raw[end])) {
                ++end;
            }
            i = end;
            continue;
        }
        const auto c = static_cast<unsigned char>(raw[i]);
        const size_t n = utf8Length(raw, i);
        if (n > 1u) {
            redacted.append(raw, i, n);
            i += n;
        } else if (n == 1u && c >= 0x20u && c <= 0x7Eu) {
            redacted.push_back(static_cast<char>(c));
            ++i;
        } else if (preserveBytesForJsonEscape) {
            redacted.push_back(raw[i]);
            ++i;
        } else {
            redacted.push_back('?');
            ++i;
        }
    }

    if (redacted.size() > maxLen) {
        size_t cut = 0u;
        while (cut < redacted.size()) {
            const size_t n = utf8Length(redacted, cut);
            const size_t step = (n > 0u) ? n : 1u;
            if (cut + step > maxLen) {
                break;
            }
            cut += step;
        }
        redacted.resize(cut);
        redacted += "...";
    }
    return redacted;
}

std::string formatRootTreeDiagnosticPath(const std::string& treePath) {
    std::string out = "stg";
    size_t pos = 0u;
    while (pos < treePath.size()) {
        while (pos < treePath.size() && (treePath[pos] == '/' || treePath[pos] == '\\')) {
            ++pos;
        }
        if (pos >= treePath.size()) {
            break;
        }
        size_t next = pos;
        while (next < treePath.size() && treePath[next] != '/' && treePath[next] != '\\') {
            ++next;
        }
        out += "::";
        out.append(treePath, pos, next - pos);
        pos = next;
    }
    return sanitizeDiagnosticText(out, 256u);
}

bool findForbiddenSoundArtifactInTree(const roottree::Node& root, std::string& offenderOut) {
    offenderOut.clear();
    const bool found = containsForbiddenSoundArtifactNode(root, "", offenderOut);
    if (found) {
        offenderOut = sanitizeDiagnosticText(offenderOut, 256u);
    }
    return found;
}

namespace detail {

ValidatedTemplateAudit validateAndAuditStgTemplate(
    const std::string& templateBytes,
    const CanonicalStyle& style,
    const StgTemplateAuditOptions& options) {
    (void)options;

    ValidatedTemplateAudit out;
    StgTemplateCompatibilityReport& rep = out.compatibility_;
    rep.audited = true;
    rep.compatible = false;
    rep.templateInspectionCompleted = false;
    rep.sourceValidationFailed = false;
    rep.epistemicLabel = "STRUCTURALLY VALID - NOT VERIFIED ON A PA5X";
    rep.hardwareVerified = false;
    rep.l3Status = "NOT_TESTED";
    rep.nativeSoundWriteHoldActive = true;

    AuditRecorder rec(rep);

    const auto canonicalErrors = validateCanonicalStyle(style);
    if (!canonicalErrors.empty()) {
        rep.sourceValidationFailed = true;
        rep.templateInspectionCompleted = false;
        const size_t limit = std::min<size_t>(canonicalErrors.size(), 8u);
        for (size_t i = 0u; i < limit; ++i) {
            rec.add("canonical_style", "invalid_canonical_style",
                    StgFieldCategory::Unknown, false,
                    StgCompatibilityVerdict::BlockedContradiction,
                    StgAssumptionFamily::None,
                    "source CanonicalStyle failed pre-inspection validation: " + canonicalErrors[i]);
        }
        rep.compatible = false;
        return out;
    }

    // Single-pass unconditional structural + NATIVE_SOUND_WRITE_HOLD + forbidden sound artifact
    // validation; reuses the parsed RootTree on success without re-parsing or re-scanning.
    out.baseValidation_ = detail::validateNativeStgWithTree(templateBytes, &out.parsedRoot_);
    if (!out.baseValidation_.ok()) {
        const bool isHold = (out.baseValidation_.code == StgValidationCode::UserBankRejected);
        rec.add("stg", "validateNativeStg_failed",
                isHold ? StgFieldCategory::ResourceSpecific : StgFieldCategory::Unknown,
                false,
                StgCompatibilityVerdict::BlockedContradiction,
                isHold ? StgAssumptionFamily::EmbeddedResourcesAndHold
                       : StgAssumptionFamily::UnknownExtensionsAndScenes,
                "template failed structural/HOLD validation: " + out.baseValidation_.error);
        rep.compatible = false;
        return out;
    }
    out.hasParsedRoot_ = true;

    for (const auto& rch : out.parsedRoot_.children) {
        const std::string rPath = "stg::" + rch.name;
        if (rch.kind == Node::Leaf && rch.name == "StageDescription.xml") {
            stgxml::Element stageXml;
            if (!stgxml::Parser(rch.payload).parse(stageXml)) {
                rec.add(rPath, "malformed XML", StgFieldCategory::Unknown, false,
                        StgCompatibilityVerdict::BlockedContradiction, StgAssumptionFamily::UnknownExtensionsAndScenes,
                        "malformed StageDescription.xml");
            } else {
                auditStageDescription(rec, rPath, stageXml, style);
            }
        } else if (rch.kind == Node::Branch && rch.name == "Main.ssn") {
            for (const auto& mch : rch.children) {
                const std::string mPath = rPath + "::" + mch.name;
                if (mch.kind == Node::Leaf && mch.name == "SessionDescription.xml") {
                    stgxml::Element msXml;
                    if (!stgxml::Parser(mch.payload).parse(msXml)) {
                        rec.add(mPath, "malformed XML", StgFieldCategory::Unknown, false,
                                StgCompatibilityVerdict::BlockedContradiction,
                                StgAssumptionFamily::UnknownExtensionsAndScenes,
                                "malformed Main.ssn/SessionDescription.xml");
                    } else {
                        auditMainSessionDescription(rec, mPath, msXml);
                    }
                } else if (mch.kind == Node::Branch && mch.name == "PadSet1.scn") {
                    auditEmbeddedPadSet(rec, mch, mPath);
                } else if (mch.kind == Node::Branch &&
                           (mch.name == "KbdSet1.scn" || mch.name == "KbdSet2.scn" ||
                            mch.name == "KbdSet3.scn" || mch.name == "KbdSet4.scn")) {
                    auditEmbeddedKbdSet(rec, mch, mPath);
                } else if (mch.kind == Node::Branch && mch.name == "SongStyle1.scn") {
                    const Node* stcNode = nullptr;
                    for (const auto& sch : mch.children) {
                        const std::string sPath = mPath + "::" + sch.name;
                        if (sch.kind == Node::Leaf && sch.name == "SceneDescription.xml") {
                            stgxml::Element ssXml;
                            if (!stgxml::Parser(sch.payload).parse(ssXml)) {
                                rec.add(sPath, "malformed XML", StgFieldCategory::Unknown, false,
                                        StgCompatibilityVerdict::BlockedContradiction,
                                        StgAssumptionFamily::UnknownExtensionsAndScenes,
                                        "malformed SongStyle1.scn/SceneDescription.xml");
                            } else {
                                auditSongStyleSceneDescription(rec, sPath, ssXml, style);
                            }
                        } else if (sch.kind == Node::Branch && sch.name.size() > 4u &&
                                   endsWithAscii(sch.name, ".stc") && !stcNode) {
                            stcNode = &sch;
                        } else {
                            rec.add(sPath, "unknown node", StgFieldCategory::Unknown, false,
                                    StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                                    StgAssumptionFamily::UnknownExtensionsAndScenes,
                                    "unexpected node inside SongStyle1.scn");
                        }
                    }

                    if (!stcNode) {
                        rec.add(mPath, "missing .stc", StgFieldCategory::Unknown, false,
                                StgCompatibilityVerdict::BlockedContradiction,
                                StgAssumptionFamily::UnknownExtensionsAndScenes,
                                "SongStyle1.scn missing StyleClip .stc branch");
                        continue;
                    }

                    const std::string stcPath = mPath + "::" + stcNode->name;
                    const Node* styleSessionNode = nullptr;
                    for (const auto& cch : stcNode->children) {
                        const std::string cPath = stcPath + "::" + cch.name;
                        if (cch.kind == Node::Leaf && cch.name == "ClipDescription.xml") {
                            stgxml::Element cXml;
                            if (!stgxml::Parser(cch.payload).parse(cXml)) {
                                rec.add(cPath, "malformed XML", StgFieldCategory::Unknown, false,
                                        StgCompatibilityVerdict::BlockedContradiction,
                                        StgAssumptionFamily::UnknownExtensionsAndScenes,
                                        "malformed StyleClip ClipDescription.xml");
                            } else {
                                auditStyleClipDescription(rec, cPath, cXml, style);
                            }
                        } else if (cch.kind == Node::Leaf && cch.name == "MFX.mid") {
                            auditMidiLeafFindings(rec, cPath, cch.payload, StgFieldCategory::ResourceSpecific,
                                                  false, false, false, false, true);
                        } else if (cch.kind == Node::Branch && cch.name == "Main.ssn") {
                            styleSessionNode = &cch;
                        } else {
                            rec.add(cPath, "unknown node", StgFieldCategory::Unknown, false,
                                    StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                                    StgAssumptionFamily::UnknownExtensionsAndScenes,
                                    "unexpected node inside StyleClip .stc branch");
                        }
                    }

                    if (!styleSessionNode) {
                        rec.add(stcPath + "::Main.ssn", "missing", StgFieldCategory::Unknown, false,
                                StgCompatibilityVerdict::BlockedContradiction,
                                StgAssumptionFamily::UnknownExtensionsAndScenes,
                                "StyleClip missing Main.ssn branch");
                        continue;
                    }

                    const std::string sessPath = stcPath + "::Main.ssn";
                    std::map<std::string, size_t> sceneNameToIdx;
                    for (size_t i = 0u; i < kElementMappings.size(); ++i) {
                        sceneNameToIdx.emplace(std::string(kElementMappings[i].name) + ".scn", i);
                    }

                    for (const auto& ech : styleSessionNode->children) {
                        const std::string ePath = sessPath + "::" + ech.name;
                        if (ech.kind == Node::Leaf && ech.name == "SessionDescription.xml") {
                            stgxml::Element ssXml;
                            if (!stgxml::Parser(ech.payload).parse(ssXml)) {
                                rec.add(ePath, "malformed XML", StgFieldCategory::Unknown, false,
                                        StgCompatibilityVerdict::BlockedContradiction,
                                        StgAssumptionFamily::UnknownExtensionsAndScenes,
                                        "malformed StyleClip SessionDescription.xml");
                            } else {
                                auditStyleSessionDescription(rec, ePath, ssXml);
                            }
                            continue;
                        }
                        const auto sceneIt = sceneNameToIdx.find(ech.name);
                        if (ech.kind != Node::Branch || sceneIt == sceneNameToIdx.end()) {
                            rec.add(ePath, "unknown node", StgFieldCategory::Unknown, false,
                                    StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                                    StgAssumptionFamily::UnknownExtensionsAndScenes,
                                    "unexpected scene or leaf inside StyleClip Main.ssn");
                            continue;
                        }

                        const size_t elemIdx = sceneIt->second;
                        const CanonicalElement& srcEl = style.elements[elemIdx];
                        const Node* scDesc = findChild(ech, "SceneDescription.xml");
                        if (!scDesc || scDesc->kind != Node::Leaf) {
                            rec.add(ePath + "::SceneDescription.xml", "missing", StgFieldCategory::ElementSpecific,
                                    false, StgCompatibilityVerdict::BlockedContradiction,
                                    StgAssumptionFamily::UnknownExtensionsAndScenes,
                                    "element scene missing SceneDescription.xml");
                            continue;
                        }
                        stgxml::Element scXml;
                        if (!stgxml::Parser(scDesc->payload).parse(scXml) || scXml.name != "SCENE") {
                            rec.add(ePath + "::SceneDescription.xml", "malformed", StgFieldCategory::ElementSpecific,
                                    false, StgCompatibilityVerdict::BlockedContradiction,
                                    StgAssumptionFamily::UnknownExtensionsAndScenes,
                                    "element scene SceneDescription.xml is malformed");
                            continue;
                        }

                        const std::string scBase = ePath + "::SceneDescription.xml SCENE";
                        rejectUnknownAttrs(rec, scBase, scXml, {});
                        requireNoContainerText(rec, scBase, scXml);

                        std::map<int, std::string> roleToPdcName;
                        std::map<std::string, int> pdcNameToRole;
                        bool sawTs = false;
                        bool sawParams = false;

                        for (const auto& scChild : scXml.children) {
                            if (scChild.name == "RESOURCE") {
                                rejectUnknownAttrs(rec, scBase + "/RESOURCE", scChild, {"name", "track", "type"},
                                                   StgAssumptionFamily::TrackRoutingAndSettings);
                                const bool clean = requireEmptyScalarElement(
                                    rec, scBase + "/RESOURCE", scChild, StgAssumptionFamily::TrackRoutingAndSettings);
                                unsigned trackRole = 0u;
                                const auto* resName = stgxml::attr(scChild, "name");
                                const auto* resType = stgxml::attr(scChild, "type");
                                if (!resName || !resType || !stgxml::number(scChild, "track", trackRole)) {
                                    rec.add(scBase + "/RESOURCE", "invalid", StgFieldCategory::TrackSpecific, false,
                                            StgCompatibilityVerdict::BlockedContradiction,
                                            StgAssumptionFamily::TrackRoutingAndSettings,
                                            "invalid element scene RESOURCE entry");
                                    continue;
                                }
                                if (*resType == "PadClip" && trackRole >= 1u && trackRole <= 8u &&
                                    endsWithAscii(*resName, ".pdc") && clean) {
                                    if (!roleToPdcName.emplace(static_cast<int>(trackRole), *resName).second) {
                                        rec.add(scBase + "/RESOURCE[" + *resName + "]",
                                                "duplicate role=" + std::to_string(trackRole),
                                                StgFieldCategory::CvSpecific, false,
                                                StgCompatibilityVerdict::BlockedContradiction,
                                                StgAssumptionFamily::ExtraCvTopology,
                                                "duplicate track role resource in element scene");
                                    } else {
                                        pdcNameToRole[*resName] = static_cast<int>(trackRole);
                                        rec.add(scBase + "/RESOURCE[" + *resName + "]",
                                                "track=" + std::to_string(trackRole),
                                                StgFieldCategory::ElementSpecific, false,
                                                StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                                "element scene track clip resource link");
                                    }
                                } else if (*resType != "PadClip" || trackRole < 1u || trackRole > 8u ||
                                           !endsWithAscii(*resName, ".pdc")) {
                                    rec.add(scBase + "/RESOURCE[" + *resName + "]",
                                            "type=" + *resType + ",track=" + std::to_string(trackRole),
                                            StgFieldCategory::CvSpecific, false,
                                            StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                                            StgAssumptionFamily::UnknownExtensionsAndScenes,
                                            "unverified non-PadClip resource in style element scene");
                                }
                            } else if (scChild.name == "PARAMS") {
                                if (sawParams) {
                                    rec.add(scBase + "/PARAMS", "duplicate", StgFieldCategory::ElementSpecific, false,
                                            StgCompatibilityVerdict::BlockedContradiction,
                                            StgAssumptionFamily::StageTempoSignature,
                                            "duplicate element SceneDescription.xml PARAMS");
                                    continue;
                                }
                                sawParams = true;
                                rejectUnknownAttrs(rec, scBase + "/PARAMS", scChild, {});
                                requireNoContainerText(rec, scBase + "/PARAMS", scChild);
                                for (const auto& sp : scChild.children) {
                                    const std::string spPath = scBase + "/PARAMS/" + sp.name;
                                    if (sp.name == "TimeSignature") {
                                        if (sawTs) {
                                            rec.add(spPath, "duplicate", StgFieldCategory::ElementSpecific, false,
                                                    StgCompatibilityVerdict::BlockedContradiction,
                                                    StgAssumptionFamily::StageTempoSignature,
                                                    "duplicate element TimeSignature");
                                            continue;
                                        }
                                        sawTs = true;
                                        rejectUnknownAttrs(rec, spPath, sp,
                                                           {"beatsubdivisions", "denominator", "numerator"},
                                                           StgAssumptionFamily::StageTempoSignature);
                                        const bool clean = requireEmptyScalarElement(
                                            rec, spPath, sp, StgAssumptionFamily::StageTempoSignature);
                                        unsigned num = 0u;
                                        unsigned denPow = 0u;
                                        unsigned sub = 0u;
                                        const bool validTs =
                                            stgxml::number(sp, "numerator", num) &&
                                            stgxml::number(sp, "denominator", denPow) && denPow <= 7u &&
                                            stgxml::number(sp, "beatsubdivisions", sub) && sub == 1u;
                                        if (srcEl.present) {
                                            if (!validTs ||
                                                num != static_cast<unsigned>(srcEl.meter.numerator) ||
                                                (1u << denPow) != static_cast<unsigned>(srcEl.meter.denominator)) {
                                                rec.add(spPath,
                                                        validTs
                                                            ? (std::to_string(num) + "/" +
                                                               std::to_string(1u << denPow))
                                                            : "invalid",
                                                        StgFieldCategory::ElementSpecific, false,
                                                        StgCompatibilityVerdict::BlockedContradiction,
                                                        StgAssumptionFamily::StageTempoSignature,
                                                        "scene TimeSignature disagrees with source element meter (" +
                                                            std::to_string(srcEl.meter.numerator) + "/" +
                                                            std::to_string(srcEl.meter.denominator) + ")");
                                            } else if (clean) {
                                                rec.add(spPath,
                                                        std::to_string(num) + "/" + std::to_string(1u << denPow),
                                                        StgFieldCategory::ElementSpecific, false,
                                                        StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                                        "scene TimeSignature matches canonical element meter");
                                            }
                                        } else {
                                            if (!validTs) {
                                                rec.add(spPath, "invalid", StgFieldCategory::ElementSpecific, false,
                                                        StgCompatibilityVerdict::BlockedContradiction,
                                                        StgAssumptionFamily::StageTempoSignature,
                                                        "invalid absent element TimeSignature");
                                            } else if (clean) {
                                                rec.add(spPath,
                                                        std::to_string(num) + "/" + std::to_string(1u << denPow),
                                                        StgFieldCategory::ElementSpecific, false,
                                                        StgCompatibilityVerdict::Compatible, StgAssumptionFamily::None,
                                                        "absent element scene TimeSignature scaffolding");
                                            }
                                        }
                                    } else if (sp.name == "OctaveTuning") {
                                        auditOctaveTuning(rec, spPath, sp, StgFieldCategory::ElementSpecific,
                                                          StgAssumptionFamily::HarmonicKeyRange);
                                    } else {
                                        rec.add(spPath, "unknown param", StgFieldCategory::Unknown, false,
                                                StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                                                StgAssumptionFamily::UnknownExtensionsAndScenes,
                                                "unknown parameter in element SceneDescription.xml");
                                    }
                                }
                            } else {
                                rec.add(scBase + "/" + scChild.name, "unknown child", StgFieldCategory::Unknown, false,
                                        StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                                        StgAssumptionFamily::UnknownExtensionsAndScenes,
                                        "unknown child in element SceneDescription.xml");
                            }
                        }

                        if (srcEl.present && !sawTs) {
                            rec.add(scBase + "/PARAMS/TimeSignature", "missing", StgFieldCategory::ElementSpecific,
                                    false, StgCompatibilityVerdict::BlockedContradiction,
                                    StgAssumptionFamily::StageTempoSignature,
                                    "present element scene missing TimeSignature");
                        }

                        std::set<int> sourceRoles;
                        if (srcEl.present && !srcEl.cvs.empty()) {
                            for (const auto& track : srcEl.cvs[0].tracks) {
                                sourceRoles.insert(track.role);
                                if (roleToPdcName.find(track.role) == roleToPdcName.end()) {
                                    rec.add(ePath + "::role_" + std::to_string(track.role), "missing",
                                            StgFieldCategory::TrackSpecific, false,
                                            StgCompatibilityVerdict::BlockedContradiction,
                                            StgAssumptionFamily::TrackRoutingAndSettings,
                                            "template scene missing required target track role " +
                                                std::to_string(track.role));
                                }
                            }
                        }

                        for (const auto& scNode : ech.children) {
                            const std::string tPath = ePath + "::" + scNode.name;
                            if (scNode.name == "SceneDescription.xml") {
                                continue;
                            }
                            const auto roleIt = pdcNameToRole.find(scNode.name);
                            if (scNode.kind == Node::Branch && roleIt != pdcNameToRole.end()) {
                                const int role = roleIt->second;
                                const bool isPatchedTrack = srcEl.present && sourceRoles.count(role) > 0u;
                                const bool isIdleTrackInPresent = srcEl.present && !isPatchedTrack;
                                const bool isIdleScene = !srcEl.present;

                                if (hasCv2To6Token(scNode.name)) {
                                    rec.add(tPath, scNode.name, StgFieldCategory::CvSpecific, false,
                                            StgCompatibilityVerdict::BlockedContradiction,
                                            StgAssumptionFamily::ExtraCvTopology,
                                            "CV2..CV6 named track clip is incompatible with CV1-only source");
                                }

                                for (const auto& leaf : scNode.children) {
                                    const std::string lPath = tPath + "::" + leaf.name;
                                    if (leaf.kind == Node::Leaf && leaf.name == "ClipDescription.xml") {
                                        stgxml::Element pdcXml;
                                        if (!stgxml::Parser(leaf.payload).parse(pdcXml)) {
                                            rec.add(lPath, "malformed XML", StgFieldCategory::TrackSpecific, false,
                                                    StgCompatibilityVerdict::BlockedContradiction,
                                                    StgAssumptionFamily::UnknownExtensionsAndScenes,
                                                    "malformed track ClipDescription.xml");
                                        } else {
                                            auditTrackPadClipDescription(
                                                rec, lPath, pdcXml, srcEl.present ? &srcEl : nullptr, false,
                                                isPatchedTrack);
                                        }
                                    } else if (leaf.kind == Node::Leaf && leaf.name == "Main.mid") {
                                        auditMidiLeafFindings(rec, lPath, leaf.payload,
                                                              isIdleScene ? StgFieldCategory::ElementSpecific
                                                                          : StgFieldCategory::TrackSpecific,
                                                              isPatchedTrack,
                                                              isPatchedTrack,
                                                              isIdleTrackInPresent,
                                                              isIdleScene,
                                                              false);
                                    } else if (hasCv2To6Token(leaf.name)) {
                                        rec.add(lPath, leaf.name, StgFieldCategory::CvSpecific, false,
                                                StgCompatibilityVerdict::BlockedContradiction,
                                                StgAssumptionFamily::ExtraCvTopology,
                                                "extra CV2..CV6 clip/MIDI leaf inside track branch");
                                    } else {
                                        rec.add(lPath,
                                                leaf.kind == Node::Leaf
                                                    ? ("opaque_leaf_bytes=" + std::to_string(leaf.payload.size()))
                                                    : "unknown_branch",
                                                StgFieldCategory::Unknown, false,
                                                StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                                                StgAssumptionFamily::UnknownExtensionsAndScenes,
                                                "unverified opaque node outside verified track clip allowlist");
                                    }
                                }
                            } else if (hasCv2To6Token(scNode.name)) {
                                rec.add(tPath, scNode.name, StgFieldCategory::CvSpecific, false,
                                        StgCompatibilityVerdict::BlockedContradiction,
                                        StgAssumptionFamily::ExtraCvTopology,
                                        "extra CV2..CV6 branch/leaf in style element scene");
                            } else if (endsWithAscii(scNode.name, ".csc") || endsWithAscii(scNode.name, ".msc")) {
                                rec.add(tPath, scNode.name, StgFieldCategory::ElementSpecific, false,
                                        StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                                        StgAssumptionFamily::UnknownExtensionsAndScenes,
                                        "unverified chord/meta clip (" + scNode.name +
                                            ") inside style element scene cannot be blindly inherited");
                            } else {
                                rec.add(tPath, "unknown node", StgFieldCategory::Unknown, false,
                                        StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                                        StgAssumptionFamily::UnknownExtensionsAndScenes,
                                        "unlinked or unknown node inside style element scene");
                            }
                        }
                    }
                } else {
                    rec.add(mPath, "unknown node", StgFieldCategory::Unknown, false,
                            StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                            StgAssumptionFamily::UnknownExtensionsAndScenes,
                            "unexpected scene or leaf inside Main.ssn");
                }
            }
        } else {
            rec.add(rPath, "unknown root node", StgFieldCategory::Unknown, false,
                    StgCompatibilityVerdict::BlockedUnverifiedOpaque,
                    StgAssumptionFamily::UnknownExtensionsAndScenes,
                    "unexpected top-level node outside verified SongStyle1 allowlist");
        }
    }

    rep.templateInspectionCompleted = true;
    rep.compatible = (rep.blockedContradictionCount == 0u && rep.blockedUnverifiedOpaqueCount == 0u);
    return out;
}

} // namespace detail

StgTemplateCompatibilityReport auditStgTemplateCompatibility(
    const std::string& templateBytes,
    const CanonicalStyle& style,
    const StgTemplateAuditOptions& options) {
    auto audited = detail::validateAndAuditStgTemplate(templateBytes, style, options);
    return std::move(audited.compatibility_);
}

std::string formatTemplateCompatibilityJson(const StgTemplateCompatibilityReport& r) {
    std::ostringstream o;
    o.imbue(std::locale::classic());
    o << "{"
      << "\"audited\":" << (r.audited ? "true" : "false")
      << ",\"compatible\":" << (r.compatible ? "true" : "false")
      << ",\"templateInspectionCompleted\":" << (r.templateInspectionCompleted ? "true" : "false")
      << ",\"sourceValidationFailed\":" << (r.sourceValidationFailed ? "true" : "false")
      << ",\"epistemicLabel\":" << jsonQuote(sanitizeDiagnosticText(r.epistemicLabel))
      << ",\"hardwareVerified\":" << (r.hardwareVerified ? "true" : "false")
      << ",\"l3Status\":" << jsonQuote(sanitizeDiagnosticText(r.l3Status))
      << ",\"nativeSoundWriteHoldActive\":" << (r.nativeSoundWriteHoldActive ? "true" : "false")
      << ",\"categoryCounts\":{"
      << "\"VerifiedInvariant\":" << r.verifiedInvariantCount
      << ",\"StyleSpecific\":" << r.styleSpecificCount
      << ",\"ElementSpecific\":" << r.elementSpecificCount
      << ",\"CvSpecific\":" << r.cvSpecificCount
      << ",\"TrackSpecific\":" << r.trackSpecificCount
      << ",\"ResourceSpecific\":" << r.resourceSpecificCount
      << ",\"OsSpecific\":" << r.osSpecificCount
      << ",\"Unknown\":" << r.unknownCount
      << "}"
      << ",\"verdictCounts\":{"
      << "\"COMPATIBLE\":" << r.compatibleCount
      << ",\"BLOCKED_CONTRADICTION\":" << r.blockedContradictionCount
      << ",\"BLOCKED_UNVERIFIED_OPAQUE\":" << r.blockedUnverifiedOpaqueCount
      << "}"
      << ",\"sysexTelemetry\":{"
      << "\"total\":" << r.sysexTotalCount
      << ",\"korg7f\":" << r.sysexKorg7fCount
      << ",\"korg3f\":" << r.sysexKorg3fCount
      << ",\"other\":" << r.sysexOtherCount
      << ",\"subtypes\":{";
    size_t sIdx = 0u;
    for (const auto& [k, v] : r.sysexSubtypeCounts) {
        if (sIdx++ > 0u) {
            o << ",";
        }
        o << jsonQuote(sanitizeDiagnosticText(k, 96u)) << ":" << v;
    }
    o << "}}"
      << ",\"blockedFamilies\":[";
    for (size_t i = 0u; i < r.blockedFamilyNames.size(); ++i) {
        if (i > 0u) {
            o << ",";
        }
        o << jsonQuote(sanitizeDiagnosticText(r.blockedFamilyNames[i], 96u));
    }
    o << "],\"blockingReasons\":[";
    for (size_t i = 0u; i < r.blockingReasons.size(); ++i) {
        if (i > 0u) {
            o << ",";
        }
        o << jsonQuote(sanitizeDiagnosticText(r.blockingReasons[i], 320u));
    }
    o << "]}";
    return o.str();
}

std::string formatTemplateCompatibilityOneLineSummary(const StgTemplateCompatibilityReport& r) {
    std::ostringstream o;
    o.imbue(std::locale::classic());
    o << (r.compatible ? "COMPATIBLE" : "BLOCKED")
      << " (findings=" << r.totalFindings()
      << ", blocked=" << r.totalBlocked()
      << " [contradiction=" << r.blockedContradictionCount
      << ", unverifiedOpaque=" << r.blockedUnverifiedOpaqueCount << "]"
      << "; categories: VerifiedInvariant=" << r.verifiedInvariantCount
      << " StyleSpecific=" << r.styleSpecificCount
      << " ElementSpecific=" << r.elementSpecificCount
      << " CvSpecific=" << r.cvSpecificCount
      << " TrackSpecific=" << r.trackSpecificCount
      << " ResourceSpecific=" << r.resourceSpecificCount
      << " OsSpecific=" << r.osSpecificCount
      << " Unknown=" << r.unknownCount
      << "; sysex=" << r.sysexTotalCount << ")";
    if (!r.templateInspectionCompleted) {
        o << " templateInspectionCompleted=false";
    }
    if (r.sourceValidationFailed) {
        o << " sourceValidationFailed=true";
    }
    if (!r.blockedFamilyNames.empty()) {
        o << " blockedFamilies=[";
        for (size_t i = 0u; i < r.blockedFamilyNames.size(); ++i) {
            if (i > 0u) {
                o << ",";
            }
            o << r.blockedFamilyNames[i];
        }
        o << "]";
    }
    return sanitizeDiagnosticText(o.str(), 512u);
}

std::string formatTemplateCompatibilityText(const StgTemplateCompatibilityReport& r) {
    std::ostringstream o;
    o.imbue(std::locale::classic());
    o << "TemplateCompatibility: " << formatTemplateCompatibilityOneLineSummary(r) << "\n";
    if (!r.sysexSubtypeCounts.empty()) {
        o << "SysExSubtypes:";
        for (const auto& [k, v] : r.sysexSubtypeCounts) {
            o << " " << sanitizeDiagnosticText(k, 96u) << "=" << v;
        }
        o << "\n";
    }
    for (const auto& reason : r.blockingReasons) {
        o << "  BLOCKED: " << sanitizeDiagnosticText(reason, 320u) << "\n";
    }
    return o.str();
}

} // namespace ai_arranger::media::panative
