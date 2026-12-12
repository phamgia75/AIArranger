#include "media/panative/stg_differential_analyzer.h"

#include "media/panative/canonical_style.h"
#include "media/panative/ccr_canonical_stg_bridge.h"
#include "media/panative/root_tree.h"
#include "media/panative/stg_xml.h"
#include "media/sha256.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iomanip>
#include <limits>
#include <locale>
#include <map>
#include <set>
#include <sstream>
#include <tuple>
#include <unordered_set>
#include <utility>

namespace ai_arranger::media::panative {
namespace {

constexpr size_t kMaxChannelEventDeltasPerLeaf = 2048;
constexpr size_t kMaxPairedControllerDeltasPerLeaf = 2048;
constexpr size_t kMaxMetaEventDeltasPerLeaf = 2048;
constexpr size_t kMaxSysexChangedOffsets = 512;
constexpr size_t kMaxMarkdownCcPcRows = 64;
constexpr size_t kMaxMarkdownMetaRows = 64;
constexpr size_t kMaxMarkdownResourceRefRows = 256;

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

bool endsWithInsensitive(const std::string& value, const std::string& lowerSuffix) {
    if (value.size() < lowerSuffix.size()) {
        return false;
    }
    const size_t start = value.size() - lowerSuffix.size();
    for (size_t i = 0; i < lowerSuffix.size(); ++i) {
        const char c = static_cast<char>(std::tolower(static_cast<unsigned char>(value[start + i])));
        if (c != lowerSuffix[i]) {
            return false;
        }
    }
    return true;
}

std::string trimAsciiWs(const std::string& s) {
    size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) {
        ++b;
    }
    size_t e = s.size();
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) {
        --e;
    }
    return s.substr(b, e - b);
}

std::string sha256Hex(const void* data, size_t len) {
    Sha256 h;
    if (len > 0) {
        h.update(data, len);
    }
    return h.hex();
}

std::string sha256Hex(const std::string& bytes) {
    return sha256Hex(bytes.data(), bytes.size());
}

std::string sha256Hex(const std::vector<uint8_t>& bytes) {
    return sha256Hex(bytes.data(), bytes.size());
}

std::string formatHexByte(uint8_t v) {
    char buf[8];
    std::snprintf(buf, sizeof(buf), "0x%02X", static_cast<unsigned>(v));
    return buf;
}

std::string formatHexByteBare(uint8_t v) {
    char buf[4];
    std::snprintf(buf, sizeof(buf), "%02X", static_cast<unsigned>(v));
    return buf;
}

bool isMidiMagicPayload(const std::string& payload) noexcept {
    return payload.size() >= 4 && std::memcmp(payload.data(), "MThd", 4) == 0;
}

// Detect SMF payloads by suffix OR MThd magic header regardless of leaf filename.
bool isMidiLeafCandidate(const std::string& pathOrName, const std::string& payload) {
    return endsWithInsensitive(pathOrName, ".mid") || isMidiMagicPayload(payload);
}

bool isUserBankAddress(int msb, int lsb) noexcept {
    return (msb == 120 || msb == 121) && lsb >= 64 && lsb <= 75;
}

bool isAsciiWordChar(char c) noexcept {
    const auto u = static_cast<unsigned char>(c);
    return std::isalnum(u) != 0 || c == '_';
}

bool isPathStopDelimiter(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
           c == '"' || c == '\'' || c == ',' || c == ';' ||
           c == ')' || c == ']' || c == '}' || c == '>' || c == '`';
}

// Strict RFC 3629 UTF-8 sequence length check at s[pos]; returns 0 if invalid.
size_t validUtf8SeqLen(const std::string& s, size_t pos) noexcept {
    if (pos >= s.size()) {
        return 0;
    }
    const uint8_t b0 = static_cast<uint8_t>(s[pos]);
    if (b0 < 0x80u) {
        return 1;
    }
    if (b0 >= 0xC2u && b0 <= 0xDFu) {
        if (pos + 1 < s.size() && (static_cast<uint8_t>(s[pos + 1]) & 0xC0u) == 0x80u) {
            return 2;
        }
        return 0;
    }
    if (b0 >= 0xE0u && b0 <= 0xEFu) {
        if (pos + 2 < s.size()) {
            const uint8_t b1 = static_cast<uint8_t>(s[pos + 1]);
            const uint8_t b2 = static_cast<uint8_t>(s[pos + 2]);
            if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u) {
                const uint32_t cp =
                    ((uint32_t(b0 & 0x0Fu) << 12) | (uint32_t(b1 & 0x3Fu) << 6) | uint32_t(b2 & 0x3Fu));
                if (cp >= 0x800u && !(cp >= 0xD800u && cp <= 0xDFFFu)) {
                    return 3;
                }
            }
        }
        return 0;
    }
    if (b0 >= 0xF0u && b0 <= 0xF4u) {
        if (pos + 3 < s.size()) {
            const uint8_t b1 = static_cast<uint8_t>(s[pos + 1]);
            const uint8_t b2 = static_cast<uint8_t>(s[pos + 2]);
            const uint8_t b3 = static_cast<uint8_t>(s[pos + 3]);
            if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u && (b3 & 0xC0u) == 0x80u) {
                const uint32_t cp =
                    ((uint32_t(b0 & 0x07u) << 18) | (uint32_t(b1 & 0x3Fu) << 12) |
                     (uint32_t(b2 & 0x3Fu) << 6) | uint32_t(b3 & 0x3Fu));
                if (cp >= 0x10000u && cp <= 0x10FFFFu) {
                    return 4;
                }
            }
        }
        return 0;
    }
    return 0;
}

bool startsWithCaseInsensitive(const std::string& s, size_t pos, const char* lowerPrefix) noexcept {
    const size_t len = std::strlen(lowerPrefix);
    if (pos + len > s.size()) {
        return false;
    }
    for (size_t i = 0; i < len; ++i) {
        const char c = static_cast<char>(std::tolower(static_cast<unsigned char>(s[pos + i])));
        if (c != lowerPrefix[i]) {
            return false;
        }
    }
    return true;
}

bool hasTokenWithBoundary(
    const std::string& text,
    const char* token,
    bool requireLeftWordBoundary,
    bool requireRightWordBoundary,
    bool allowRightDigits = false,
    bool allowRightUnderscore = false) {
    const size_t tokLen = std::strlen(token);
    if (tokLen == 0 || text.size() < tokLen) {
        return false;
    }
    size_t pos = 0;
    while ((pos = text.find(token, pos)) != std::string::npos) {
        bool leftOk = true;
        if (requireLeftWordBoundary && pos > 0) {
            leftOk = !isAsciiWordChar(text[pos - 1]);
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
        pos += 1;
    }
    return false;
}

bool containsForbiddenSoundToken(const std::string& lowerText) {
    if (hasTokenWithBoundary(lowerText, "pcm/", true, false) ||
        hasTokenWithBoundary(lowerText, "pcm\\", true, false)) {
        return true;
    }
    if (hasTokenWithBoundary(lowerText, "ram.kmp", true, true)) {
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

// Single-pass O(N) XML character/entity reference decoder.
bool decodeXmlEntitiesSinglePass(const std::string& input, bool strictXml, std::string& out) {
    out.clear();
    out.reserve(input.size());
    const size_t n = input.size();
    for (size_t i = 0; i < n;) {
        if (input[i] != '&') {
            out += input[i++];
            continue;
        }
        if (i + 1 >= n) {
            if (strictXml) {
                return false;
            }
            out += input[i++];
            continue;
        }
        if (input[i + 1] == '#') {
            size_t k = i + 2;
            uint32_t base = 10;
            bool badUpperHex = false;
            if (k < n && (input[k] == 'x' || input[k] == 'X')) {
                if (strictXml && input[k] == 'X') {
                    badUpperHex = true;
                }
                base = 16;
                ++k;
            }
            bool sawDigit = false;
            bool overflow = false;
            uint32_t cp = 0;
            while (k < n) {
                const char c = input[k];
                uint32_t digit = 99;
                if (c >= '0' && c <= '9') {
                    digit = static_cast<uint32_t>(c - '0');
                } else if (base == 16 && c >= 'a' && c <= 'f') {
                    digit = static_cast<uint32_t>(c - 'a' + 10);
                } else if (base == 16 && c >= 'A' && c <= 'F') {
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
                hasSemi && !badUpperHex && sawDigit && !overflow && cp != 0 &&
                !(cp < 32u && cp != 9u && cp != 10u && cp != 13u) &&
                cp <= 0x10FFFFu &&
                !(cp >= 0xD800u && cp <= 0xDFFFu) &&
                cp != 0xFFFEu && cp != 0xFFFFu;
            if (validXmlChar) {
                if (cp < 0x80u) {
                    out += static_cast<char>(cp);
                } else if (cp < 0x800u) {
                    out += static_cast<char>(0xC0u | (cp >> 6));
                    out += static_cast<char>(0x80u | (cp & 0x3Fu));
                } else if (cp < 0x10000u) {
                    out += static_cast<char>(0xE0u | (cp >> 12));
                    out += static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu));
                    out += static_cast<char>(0x80u | (cp & 0x3Fu));
                } else {
                    out += static_cast<char>(0xF0u | (cp >> 18));
                    out += static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu));
                    out += static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu));
                    out += static_cast<char>(0x80u | (cp & 0x3Fu));
                }
                i = k + 1;
            } else {
                if (strictXml) {
                    return false;
                }
                out.append(input, i, k - i);
                i = k;
            }
        } else {
            size_t k = i + 1;
            while (k < n && (k - (i + 1)) < 5 && std::isalpha(static_cast<unsigned char>(input[k])) != 0) {
                ++k;
            }
            char decodedChar = 0;
            if (k < n && input[k] == ';') {
                const size_t len = k - (i + 1);
                if (len == 3 && input.compare(i + 1, 3, "amp") == 0) {
                    decodedChar = '&';
                } else if (len == 2 && input.compare(i + 1, 2, "lt") == 0) {
                    decodedChar = '<';
                } else if (len == 2 && input.compare(i + 1, 2, "gt") == 0) {
                    decodedChar = '>';
                } else if (len == 4 && input.compare(i + 1, 4, "quot") == 0) {
                    decodedChar = '"';
                } else if (len == 4 && input.compare(i + 1, 4, "apos") == 0) {
                    decodedChar = '\'';
                }
            }
            if (decodedChar != 0) {
                out += decodedChar;
                i = k + 1;
            } else {
                if (strictXml) {
                    return false;
                }
                const size_t step = (k > i) ? (k - i) : 1;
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
    for (size_t i = 0; i < input.size();) {
        if (!noMoreCommentEnd && input.compare(i, 4, "<!--") == 0) {
            const size_t end = input.find("-->", i + 4);
            if (end != std::string::npos) {
                i = end + 3;
                continue;
            }
            noMoreCommentEnd = true;
        } else if (!noMorePiEnd && input.compare(i, 2, "<?") == 0) {
            const size_t end = input.find("?>", i + 2);
            if (end != std::string::npos) {
                i = end + 2;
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
    if (!el.text.empty() && containsForbiddenSoundToken(toLowerAscii(el.text))) {
        return true;
    }
    for (const auto& [k, v] : el.attrs) {
        if (containsForbiddenSoundToken(toLowerAscii(k)) ||
            containsForbiddenSoundToken(toLowerAscii(v))) {
            return true;
        }
    }
    for (const auto& child : el.children) {
        if (xmlElementContainsForbiddenToken(child)) {
            return true;
        }
    }
    return false;
}

std::string nodeKindName(roottree::Node::Kind k) {
    switch (k) {
        case roottree::Node::Root:
            return "Root";
        case roottree::Node::Branch:
            return "Branch";
        case roottree::Node::Leaf:
            return "Leaf";
    }
    return "Unknown";
}

// ── Dimension 1 helpers: unambiguous non-slash "::" structured paths with bijective %XX escaping ──

std::string encodeRootTreePathSegment(const std::string& rawName) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    out.reserve(rawName.size());
    for (size_t i = 0; i < rawName.size();) {
        const unsigned char c = static_cast<unsigned char>(rawName[i]);
        if (c < 0x80u) {
            if (c == '%' || c == '/' || c == '\\' || c == ':' || c == '[' || c == ']' || c < 0x20u || c == 0x7Fu) {
                out += '%';
                out += kHex[(c >> 4) & 0x0Fu];
                out += kHex[c & 0x0Fu];
            } else {
                out += static_cast<char>(c);
            }
            ++i;
            continue;
        }
        const size_t seqLen = validUtf8SeqLen(rawName, i);
        if (seqLen > 0) {
            out.append(rawName, i, seqLen);
            i += seqLen;
        } else {
            out += '%';
            out += kHex[(c >> 4) & 0x0Fu];
            out += kHex[c & 0x0Fu];
            ++i;
        }
    }
    return out;
}

struct IndexedNode {
    std::string path;
    std::string name;
    roottree::Node::Kind kind = roottree::Node::Leaf;
    int siblingIndex = -1;
    size_t byteSize = 0; // Exact RootTree payload length
    std::string sha256;
    const roottree::Node* node = nullptr;
};

struct SubtreeDigest {
    size_t payloadSize = 0;
    std::string sha256;
};

void insertIndexedNodeChecked(
    std::map<std::string, IndexedNode>& outMap,
    IndexedNode entry) {
    const std::string basePath = entry.path;
    if (outMap.emplace(basePath, entry).second) {
        return;
    }
    // Defensive guarantee: never silently drop a node even under hypothetical key collision.
    for (size_t suffix = 1;; ++suffix) {
        std::string uniquePath = basePath + "#collision" + std::to_string(suffix);
        entry.path = uniquePath;
        if (outMap.emplace(uniquePath, entry).second) {
            return;
        }
    }
}

SubtreeDigest indexRootTreeRecursive(
    const roottree::Node& node,
    const std::string& parentPath,
    int siblingIndex,
    bool isRoot,
    std::map<std::string, IndexedNode>& outMap) {
    if (node.kind == roottree::Node::Leaf) {
        SubtreeDigest d;
        d.payloadSize = node.payload.size();
        d.sha256 = sha256Hex(node.payload);
        if (!isRoot) {
            IndexedNode entry;
            entry.path = parentPath;
            entry.name = node.name;
            entry.kind = node.kind;
            entry.siblingIndex = siblingIndex;
            entry.byteSize = d.payloadSize;
            entry.sha256 = d.sha256;
            entry.node = &node;
            insertIndexedNodeChecked(outMap, std::move(entry));
        }
        return d;
    }

    // Count duplicate sibling names under this Branch/Root; literal '['/']'/'/'/'%' are
    // percent-escaped so generated `[occ]` suffixes can never collide with literal names.
    std::map<std::string, size_t> nameCounts;
    for (const auto& c : node.children) {
        ++nameCounts[c.name];
    }
    std::map<std::string, size_t> seenCounts;

    Sha256 branchHash;
    const std::string headerTag =
        nodeKindName(node.kind) + ":" + node.name + ":" + std::to_string(node.children.size()) + "\n";
    branchHash.update(headerTag.data(), headerTag.size());

    size_t totalChildPayloadBytes = 0;
    for (size_t i = 0; i < node.children.size(); ++i) {
        const auto& child = node.children[i];
        std::string seg = encodeRootTreePathSegment(child.name);
        if (nameCounts[child.name] > 1) {
            const size_t occ = seenCounts[child.name]++;
            seg += "[" + std::to_string(occ) + "]";
        }
        const std::string childPath = isRoot ? seg : (parentPath + "::" + seg);
        const SubtreeDigest childDigest =
            indexRootTreeRecursive(child, childPath, static_cast<int>(i), false, outMap);

        const size_t tagLen = (child.kind == roottree::Node::Branch) ? 6u : 4u;
        totalChildPayloadBytes += tagLen + 1u + child.name.size() + 1u + 4u + childDigest.payloadSize;

        std::string childSummary = nodeKindName(child.kind);
        childSummary += '\0';
        childSummary += child.name;
        childSummary += '\0';
        childSummary += std::to_string(childDigest.payloadSize);
        childSummary += '\0';
        childSummary += childDigest.sha256;
        childSummary += '\n';
        branchHash.update(childSummary.data(), childSummary.size());
    }

    SubtreeDigest d;
    d.payloadSize = totalChildPayloadBytes;
    d.sha256 = branchHash.hex();
    if (!isRoot) {
        IndexedNode entry;
        entry.path = parentPath;
        entry.name = node.name;
        entry.kind = node.kind;
        entry.siblingIndex = siblingIndex;
        entry.byteSize = d.payloadSize;
        entry.sha256 = d.sha256;
        entry.node = &node;
        insertIndexedNodeChecked(outMap, std::move(entry));
    }
    return d;
}

// ── Dimension 2 & 3 helpers: XML parsing, ordered mixed-content diff (P1 #7), <PARAMS> extraction ──

bool isXmlCandidateLeaf(const std::string& path, const std::string& payload) {
    if (isMidiLeafCandidate(path, payload)) {
        return false;
    }
    if (endsWithInsensitive(path, ".xml") || endsWithInsensitive(path, ".stc")) {
        return true;
    }
    const std::string trimmed = trimAsciiWs(payload);
    return !trimmed.empty() && trimmed[0] == '<' && trimmed.find('>') != std::string::npos;
}

struct MixedContentView {
    std::vector<std::string> textRuns; // Ordered verbatim non-empty XML text nodes (including whitespace-only nodes)
    std::vector<std::string> sequence; // Ordered tokens: "#text" or "<tagName>"
};

MixedContentView extractMixedContent(const stgxml::Element& elem) {
    MixedContentView v;
    if (!elem.content.empty()) {
        for (const auto& item : elem.content) {
            if (item.isElement) {
                if (item.childIndex < elem.children.size()) {
                    v.sequence.push_back("<" + elem.children[item.childIndex].name + ">");
                }
            } else if (!item.text.empty()) {
                // Preserve EVERY non-empty XML text node verbatim, including whitespace-only nodes
                // (e.g. "<a><b/> <c/></a>" vs "<a><b/><c/></a>" and "<a>x <b/> y</a>" vs "<a>x<b/>y</a>").
                v.textRuns.push_back(item.text);
                v.sequence.push_back("#text");
            }
        }
    } else {
        if (!elem.text.empty()) {
            v.textRuns.push_back(elem.text);
            v.sequence.push_back("#text");
        }
        for (const auto& c : elem.children) {
            v.sequence.push_back("<" + c.name + ">");
        }
    }
    return v;
}

std::string joinStrings(const std::vector<std::string>& items, const char* sep) {
    std::string out;
    for (size_t i = 0; i < items.size(); ++i) {
        if (i > 0) {
            out += sep;
        }
        out += items[i];
    }
    return out;
}

void emitWholeXmlSubtree(
    const std::string& leafPath,
    const std::string& elemPath,
    const stgxml::Element& elem,
    bool added,
    std::vector<XmlChange>& out) {
    XmlChange self;
    self.leafPath = leafPath;
    self.elementPath = elemPath;
    self.changeKind = added ? "element_added" : "element_removed";
    if (added) {
        self.variantValue = "<" + elem.name + ">";
    } else {
        self.baselineValue = "<" + elem.name + ">";
    }
    out.push_back(std::move(self));

    for (const auto& [k, v] : elem.attrs) {
        XmlChange ac;
        ac.leafPath = leafPath;
        ac.elementPath = elemPath + "::@" + encodeRootTreePathSegment(k);
        ac.changeKind = added ? "attr_added" : "attr_removed";
        if (added) {
            ac.variantValue = v;
        } else {
            ac.baselineValue = v;
        }
        out.push_back(std::move(ac));
    }

    const MixedContentView mixed = extractMixedContent(elem);
    for (size_t i = 0; i < mixed.textRuns.size(); ++i) {
        XmlChange tc;
        tc.leafPath = leafPath;
        tc.elementPath = (mixed.textRuns.size() == 1u)
                             ? (elemPath + "::#text")
                             : (elemPath + "::#text[" + std::to_string(i) + "]");
        tc.changeKind = added ? "text_added" : "text_removed";
        if (added) {
            tc.variantValue = mixed.textRuns[i];
        } else {
            tc.baselineValue = mixed.textRuns[i];
        }
        out.push_back(std::move(tc));
    }

    std::map<std::string, size_t> tagCounts;
    for (const auto& c : elem.children) {
        ++tagCounts[c.name];
    }
    std::map<std::string, size_t> tagIdx;
    for (const auto& c : elem.children) {
        std::string seg = encodeRootTreePathSegment(c.name);
        if (tagCounts[c.name] > 1) {
            seg += "[" + std::to_string(tagIdx[c.name]++) + "]";
        }
        emitWholeXmlSubtree(leafPath, elemPath + "::" + seg, c, added, out);
    }
}

void diffXmlElements(
    const std::string& leafPath,
    const std::string& elemPath,
    const stgxml::Element& base,
    const stgxml::Element& var,
    std::vector<XmlChange>& out) {
    // Attributes
    auto bi = base.attrs.begin();
    auto vi = var.attrs.begin();
    while (bi != base.attrs.end() || vi != var.attrs.end()) {
        if (vi == var.attrs.end() || (bi != base.attrs.end() && bi->first < vi->first)) {
            out.push_back({leafPath, elemPath + "::@" + encodeRootTreePathSegment(bi->first), "attr_removed", bi->second, ""});
            ++bi;
        } else if (bi == base.attrs.end() || vi->first < bi->first) {
            out.push_back({leafPath, elemPath + "::@" + encodeRootTreePathSegment(vi->first), "attr_added", "", vi->second});
            ++vi;
        } else {
            if (bi->second != vi->second) {
                out.push_back({leafPath, elemPath + "::@" + encodeRootTreePathSegment(bi->first), "attr_changed", bi->second, vi->second});
            }
            ++bi;
            ++vi;
        }
    }

    // Ordered mixed-content text runs & interleaving with child elements (P1 #7)
    const MixedContentView bMixed = extractMixedContent(base);
    const MixedContentView vMixed = extractMixedContent(var);
    const size_t maxTextRuns = std::max(bMixed.textRuns.size(), vMixed.textRuns.size());
    for (size_t i = 0; i < maxTextRuns; ++i) {
        const std::string textPath = (maxTextRuns == 1u)
                                         ? (elemPath + "::#text")
                                         : (elemPath + "::#text[" + std::to_string(i) + "]");
        if (i >= bMixed.textRuns.size()) {
            out.push_back({leafPath, textPath, "text_added", "", vMixed.textRuns[i]});
        } else if (i >= vMixed.textRuns.size()) {
            out.push_back({leafPath, textPath, "text_removed", bMixed.textRuns[i], ""});
        } else if (bMixed.textRuns[i] != vMixed.textRuns[i]) {
            out.push_back({leafPath, textPath, "text_changed", bMixed.textRuns[i], vMixed.textRuns[i]});
        }
    }

    const bool hasMixedContent =
        (!bMixed.textRuns.empty() || !vMixed.textRuns.empty()) &&
        (!base.children.empty() || !var.children.empty());
    if (hasMixedContent && bMixed.sequence != vMixed.sequence) {
        out.push_back({
            leafPath,
            elemPath,
            "mixed_content_reordered",
            joinStrings(bMixed.sequence, ","),
            joinStrings(vMixed.sequence, ",")
        });
    }

    // Children grouped by tag name (canonical order & sibling reorder detection)
    std::vector<std::string> bTagOrder;
    std::vector<std::string> vTagOrder;
    std::map<std::string, std::vector<const stgxml::Element*>> bGroups;
    std::map<std::string, std::vector<const stgxml::Element*>> vGroups;
    for (const auto& c : base.children) {
        bTagOrder.push_back(c.name);
        bGroups[c.name].push_back(&c);
    }
    for (const auto& c : var.children) {
        vTagOrder.push_back(c.name);
        vGroups[c.name].push_back(&c);
    }

    if (bTagOrder.size() == vTagOrder.size() && bTagOrder != vTagOrder) {
        auto bSorted = bTagOrder;
        auto vSorted = vTagOrder;
        std::sort(bSorted.begin(), bSorted.end());
        std::sort(vSorted.begin(), vSorted.end());
        if (bSorted == vSorted) {
            out.push_back({
                leafPath,
                elemPath,
                "element_reordered",
                joinStrings(bTagOrder, ","),
                joinStrings(vTagOrder, ",")
            });
        }
    }

    std::set<std::string> allTags;
    for (const auto& [k, _] : bGroups) {
        allTags.insert(k);
    }
    for (const auto& [k, _] : vGroups) {
        allTags.insert(k);
    }

    for (const auto& tag : allTags) {
        const auto& bList = bGroups[tag];
        const auto& vList = vGroups[tag];
        const size_t maxCount = std::max(bList.size(), vList.size());
        for (size_t i = 0; i < maxCount; ++i) {
            const std::string encTag = encodeRootTreePathSegment(tag);
            const std::string seg = (maxCount == 1) ? encTag : (encTag + "[" + std::to_string(i) + "]");
            const std::string childPath = elemPath + "::" + seg;
            if (i >= bList.size()) {
                emitWholeXmlSubtree(leafPath, childPath, *vList[i], true, out);
            } else if (i >= vList.size()) {
                emitWholeXmlSubtree(leafPath, childPath, *bList[i], false, out);
            } else {
                diffXmlElements(leafPath, childPath, *bList[i], *vList[i], out);
            }
        }
    }
}

bool isTrackedNativeParamName(const std::string& name) {
    const std::string low = toLowerAscii(name);
    static const char* kTracked[] = {
        "chord_table", "chordtable", "chordfollow", "limitkeyrange", "timesignature",
        "tempo", "sync", "loop", "pattern", "ntt", "ntr", "wrap", "wraparounddegree",
        "highkey", "keylow", "keyhigh", "keyrange", "capo", "stringlow", "stringhigh",
        "humanizeguitar", "original_chord", "originalchord", "originalkey",
        "bassinv", "bassinversion", "guitarmode", "retrigger", "octavetuning",
        "trackrole", "eqsetting", "timestretching", "start", "midieffect", "pitch",
        "initial", "signature", "controlfunctions", "keyboardprocessing",
        "bassparams", "drumparams", "percparams", "acc1params", "acc2params",
        "acc3params", "acc4params", "acc5params"
    };
    for (const char* k : kTracked) {
        if (low == k) {
            return true;
        }
    }
    return false;
}

struct ParamEntry {
    std::string leafPath;
    std::string elementPath;
    std::string paramName;
    std::string attributeName;
    std::string value;
    bool isTracked = false;
};

void collectParamsDescendants(
    const std::string& leafPath,
    const std::string& currentPath,
    const stgxml::Element& elem,
    bool ancestorTracked,
    std::map<std::string, ParamEntry>& out) {
    const bool elemTracked = ancestorTracked || isTrackedNativeParamName(elem.name);
    bool emittedForElem = false;
    for (const auto& [k, v] : elem.attrs) {
        const std::string encK = encodeRootTreePathSegment(k);
        const std::string fullPath = currentPath + "::@" + encK;
        const std::string key = leafPath + "\n" + fullPath;
        out[key] = {leafPath, fullPath, elem.name, "@" + k, v, elemTracked || isTrackedNativeParamName(k)};
        emittedForElem = true;
    }
    const MixedContentView mixed = extractMixedContent(elem);
    for (size_t i = 0; i < mixed.textRuns.size(); ++i) {
        const std::string attrTag = (mixed.textRuns.size() == 1u)
                                        ? std::string("#text")
                                        : ("#text[" + std::to_string(i) + "]");
        const std::string fullPath = currentPath + "::" + attrTag;
        const std::string key = leafPath + "\n" + fullPath;
        out[key] = {leafPath, fullPath, elem.name, attrTag, mixed.textRuns[i], elemTracked};
        emittedForElem = true;
    }
    if (!emittedForElem && elem.children.empty()) {
        const std::string key = leafPath + "\n" + currentPath;
        out[key] = {leafPath, currentPath, elem.name, "", "<present>", elemTracked};
    }

    std::map<std::string, size_t> tagCounts;
    for (const auto& c : elem.children) {
        ++tagCounts[c.name];
    }
    std::map<std::string, size_t> tagIdx;
    for (const auto& c : elem.children) {
        std::string seg = encodeRootTreePathSegment(c.name);
        if (tagCounts[c.name] > 1) {
            seg += "[" + std::to_string(tagIdx[c.name]++) + "]";
        }
        collectParamsDescendants(leafPath, currentPath + "::" + seg, c, elemTracked, out);
    }
}

void scanXmlForParams(
    const std::string& leafPath,
    const std::string& currentPath,
    const stgxml::Element& elem,
    std::map<std::string, ParamEntry>& out) {
    if (toLowerAscii(elem.name) == "params") {
        for (const auto& [k, v] : elem.attrs) {
            const std::string encK = encodeRootTreePathSegment(k);
            const std::string fullPath = currentPath + "::@" + encK;
            const std::string key = leafPath + "\n" + fullPath;
            out[key] = {leafPath, fullPath, k, "@" + k, v, isTrackedNativeParamName(k)};
        }
        const MixedContentView mixed = extractMixedContent(elem);
        for (size_t i = 0; i < mixed.textRuns.size(); ++i) {
            const std::string attrTag = (mixed.textRuns.size() == 1u)
                                            ? std::string("#text")
                                            : ("#text[" + std::to_string(i) + "]");
            const std::string fullPath = currentPath + "::" + attrTag;
            const std::string key = leafPath + "\n" + fullPath;
            out[key] = {leafPath, fullPath, "PARAMS", attrTag, mixed.textRuns[i], false};
        }
        std::map<std::string, size_t> tagCounts;
        for (const auto& c : elem.children) {
            ++tagCounts[c.name];
        }
        std::map<std::string, size_t> tagIdx;
        for (const auto& c : elem.children) {
            std::string seg = encodeRootTreePathSegment(c.name);
            if (tagCounts[c.name] > 1) {
                seg += "[" + std::to_string(tagIdx[c.name]++) + "]";
            }
            collectParamsDescendants(leafPath, currentPath + "::" + seg, c, false, out);
        }
        return;
    }
    std::map<std::string, size_t> tagCounts;
    for (const auto& c : elem.children) {
        ++tagCounts[c.name];
    }
    std::map<std::string, size_t> tagIdx;
    for (const auto& c : elem.children) {
        std::string seg = encodeRootTreePathSegment(c.name);
        if (tagCounts[c.name] > 1) {
            seg += "[" + std::to_string(tagIdx[c.name]++) + "]";
        }
        scanXmlForParams(leafPath, currentPath + "::" + seg, c, out);
    }
}

// ── Dimension 4 & 5 helpers: Style Session, 15 Elements, CV1..CV6 discovery ──

const roottree::Node* findChildByName(const roottree::Node& node, const std::string& name) {
    for (const auto& c : node.children) {
        if (c.name == name) {
            return &c;
        }
    }
    return nullptr;
}

const roottree::Node* locateStyleSession(const roottree::Node& root, std::string& outPath) {
    outPath.clear();
    if (const auto* mainSsn = findChildByName(root, "Main.ssn")) {
        if (const auto* songScn = findChildByName(*mainSsn, "SongStyle1.scn")) {
            for (const auto& c : songScn->children) {
                if (c.kind == roottree::Node::Branch && endsWithInsensitive(c.name, ".stc")) {
                    if (const auto* stcMain = findChildByName(c, "Main.ssn")) {
                        outPath = "Main.ssn::SongStyle1.scn::" + encodeRootTreePathSegment(c.name) + "::Main.ssn";
                        return stcMain;
                    }
                }
            }
        }
    }
    return nullptr;
}

bool isKnownStyleElementName(const std::string& stem) {
    for (const auto& m : kElementMappings) {
        if (stem == m.name) {
            return true;
        }
    }
    return false;
}

int extractCvIndexFromToken(const std::string& token) {
    const std::string low = toLowerAscii(token);
    for (size_t i = 0; i + 2 < low.size(); ++i) {
        if (low[i] == 'c' && low[i + 1] == 'v' && low[i + 2] >= '1' && low[i + 2] <= '6') {
            const bool leftOk = (i == 0) || !std::isalpha(static_cast<unsigned char>(low[i - 1]));
            const bool rightOk = (i + 3 == low.size()) || !std::isdigit(static_cast<unsigned char>(low[i + 3]));
            if (leftOk && rightOk) {
                return low[i + 2] - '0';
            }
        }
    }
    return 0;
}

std::string inferElementNameFromPath(const std::string& path) {
    std::string fallbackScn;
    size_t pos = 0;
    while (pos < path.size()) {
        const size_t sep = path.find("::", pos);
        const size_t next = (sep == std::string::npos) ? path.size() : sep;
        const std::string seg = path.substr(pos, next - pos);
        if (seg.size() > 4 && endsWithInsensitive(seg, ".scn")) {
            const std::string stem = seg.substr(0, seg.size() - 4);
            if (isKnownStyleElementName(stem)) {
                return stem;
            }
            if (stem != "SongStyle1") {
                fallbackScn = stem;
            }
        }
        if (sep == std::string::npos) {
            break;
        }
        pos = sep + 2;
    }
    return fallbackScn.empty() ? std::string("<root>") : fallbackScn;
}

void scanXmlForCvObservations(
    const std::string& leafPath,
    const std::string& elemName,
    const std::string& currentPath,
    const stgxml::Element& elem,
    bool underChordTable,
    std::vector<CvNodeObservation>& out) {
    const std::string lowerTag = toLowerAscii(elem.name);
    const bool inChordTable = underChordTable || lowerTag == "chord_table" || lowerTag == "chordtable";
    const int tagCv = extractCvIndexFromToken(elem.name);
    if (tagCv >= 1 && tagCv <= 6) {
        std::string canonicalSig = elem.name;
        for (const auto& [k, v] : elem.attrs) {
            canonicalSig += ";" + k + "=" + v;
        }
        canonicalSig += ";" + trimAsciiWs(elem.text);
        out.push_back({
            elemName,
            tagCv,
            leafPath + "#" + currentPath,
            "XmlElement",
            "xml_element",
            canonicalSig.size(),
            sha256Hex(canonicalSig),
            false,
            false
        });
    }
    for (const auto& [k, v] : elem.attrs) {
        const std::string lk = toLowerAscii(k);
        if (lk == "cv" || lk == "cvindex" || lk == "chordvariation") {
            unsigned num = 0;
            if (stgxml::number(elem, k, num) && num >= 1 && num <= 6) {
                const std::string sig = k + "=" + v;
                out.push_back({
                    elemName,
                    static_cast<int>(num),
                    leafPath + "#" + currentPath + "::@" + encodeRootTreePathSegment(k),
                    "XmlAttr",
                    inChordTable ? "chord_table_ref" : "xml_attr",
                    sig.size(),
                    sha256Hex(sig),
                    false,
                    inChordTable
                });
            }
        }
    }
    std::map<std::string, size_t> tagCounts;
    for (const auto& c : elem.children) {
        ++tagCounts[c.name];
    }
    std::map<std::string, size_t> tagIdx;
    for (const auto& c : elem.children) {
        std::string seg = encodeRootTreePathSegment(c.name);
        if (tagCounts[c.name] > 1) {
            seg += "[" + std::to_string(tagIdx[c.name]++) + "]";
        }
        scanXmlForCvObservations(leafPath, elemName, currentPath + "::" + seg, c, inChordTable, out);
    }
}

bool isPdcMainMidPath(const std::string& path) {
    const size_t lastSep = path.rfind("::");
    if (lastSep == std::string::npos) {
        return false;
    }
    const std::string leafSeg = path.substr(lastSep + 2);
    if (toLowerAscii(leafSeg) != "main.mid") {
        return false;
    }
    const size_t prevSep = path.rfind("::", lastSep - 1);
    const size_t parentStart = (prevSep == std::string::npos) ? 0u : (prevSep + 2u);
    std::string parentSeg = path.substr(parentStart, lastSep - parentStart);
    if (!parentSeg.empty() && parentSeg.back() == ']') {
        const size_t openBr = parentSeg.rfind('[');
        if (openBr != std::string::npos) {
            parentSeg.resize(openBr);
        }
    }
    return endsWithInsensitive(parentSeg, ".pdc");
}

// ── Dimensions 6, 7, 8: Unified strict SMF parser with multi-packet SysEx reassembly & incremental bank resolution ──

struct ParsedSysexEvent {
    size_t trackIdx = 0;
    uint64_t absTick = 0;
    std::string korgClass;
    std::string manufacturerId;
    std::string modelOrFormatId;
    std::string subtypeId;
    std::string korgHeader;
    std::vector<uint64_t> packetTicks;
    std::vector<size_t> packetLengths;
    std::vector<uint8_t> logicalBytes;
};

struct ParsedBankOrPcRaw {
    uint64_t absTick = 0;
    uint32_t trackIdx = 0;
    uint32_t fileOrder = 0;
    int8_t cc = -1;     // 0, 32, or -1 for Program Change
    uint8_t channel = 0; // 1..16
    uint8_t value = 0;
};

enum class SelectScope : uint8_t {
    DanglingBank = 0, // "dangling_bank"
    InClip = 1,       // "in_clip"
    Tick0 = 2,        // "tick0"
};

const char* selectScopeName(SelectScope s) noexcept {
    switch (s) {
        case SelectScope::DanglingBank:
            return "dangling_bank";
        case SelectScope::InClip:
            return "in_clip";
        case SelectScope::Tick0:
            return "tick0";
    }
    return "unknown";
}

struct ParsedSelectEvent {
    uint64_t absTick = 0;
    uint32_t trackIdx = 0;
    int16_t msb = -1;
    int16_t lsb = -1;
    int16_t program = -1;
    SelectScope scope = SelectScope::InClip;
    uint8_t channel = 0;
    bool isUserBank = false;
};

struct SideMidiBudget {
    size_t remainingChannelEvents = kMaxTotalChannelEventsPerSide;
    size_t remainingMetaEvents = kMaxTotalMetaEventsPerSide;
    size_t remainingSysexEvents = kMaxTotalSysexEventsPerSide;
    size_t remainingSelectEvents = kMaxTotalSelectEventsPerSide;
};

// Enum values ordered alphabetically by their string serialization names so multiset sort
// order matches prior std::string-based ordering while shrinking per-event storage to 16 bytes (R1).
enum class ChannelEventKind : uint8_t {
    Cc = 0,
    ChannelPressure = 1,
    NoteOff = 2,
    NoteOn = 3,
    Pc = 4,
    PitchBend = 5,
    PolyAftertouch = 6,
};

const char* channelEventKindName(ChannelEventKind k) noexcept {
    switch (k) {
        case ChannelEventKind::Cc:
            return "cc";
        case ChannelEventKind::ChannelPressure:
            return "channel_pressure";
        case ChannelEventKind::NoteOff:
            return "note_off";
        case ChannelEventKind::NoteOn:
            return "note_on";
        case ChannelEventKind::Pc:
            return "pc";
        case ChannelEventKind::PitchBend:
            return "pitch_bend";
        case ChannelEventKind::PolyAftertouch:
            return "poly_aftertouch";
    }
    return "unknown";
}

struct ParsedChannelEvent {
    uint64_t absTick = 0;
    uint32_t trackIdx = 0;
    int16_t data1 = 0;
    uint8_t data2 = 0;
    uint8_t channelKind = 0; // low 4 bits: channel - 1 (0..15); high 4 bits: ChannelEventKind

    static ParsedChannelEvent make(
        size_t track, uint64_t tick, ChannelEventKind kind, int ch, int d1, int d2) noexcept {
        ParsedChannelEvent ev;
        ev.absTick = tick;
        ev.trackIdx = static_cast<uint32_t>(track);
        ev.data1 = static_cast<int16_t>(d1);
        ev.data2 = static_cast<uint8_t>(d2 & 0x7F);
        ev.channelKind = static_cast<uint8_t>(
            (static_cast<uint8_t>(kind) << 4u) | static_cast<uint8_t>((ch - 1) & 0x0F));
        return ev;
    }

    ChannelEventKind kind() const noexcept {
        return static_cast<ChannelEventKind>((channelKind >> 4u) & 0x0Fu);
    }

    int channel() const noexcept {
        return static_cast<int>(channelKind & 0x0Fu) + 1;
    }

    auto keyTuple() const noexcept {
        return std::make_tuple(
            trackIdx, absTick, static_cast<uint8_t>(kind()), channel(), data1, data2);
    }
};
static_assert(sizeof(ParsedChannelEvent) == 16, "ParsedChannelEvent must remain 16 bytes for R1 memory bound");

struct ParsedMetaEvent {
    uint64_t absTick = 0;
    uint32_t trackIdx = 0;
    uint32_t payloadLength = 0;
    uint8_t metaType = 0;
    std::array<char, 16> sha256Prefix{};

    auto keyTuple() const noexcept {
        return std::make_tuple(trackIdx, absTick, metaType, payloadLength, sha256Prefix);
    }
};

struct MidiTrackDigest {
    size_t byteSize = 0;
    std::string sha256;
    bool hasSysex = false;
};

struct ParsedMidiLeaf {
    bool present = false;
    bool parseOk = false;
    std::string parseError;
    MidiTimingSnapshot timing;
    std::vector<MidiTrackDigest> trackDigests;
    std::vector<ParsedSysexEvent> sysexEvents;
    std::vector<ParsedSelectEvent> selects;
    std::vector<ParsedChannelEvent> channelEvents;
    std::vector<ParsedMetaEvent> metaEvents;
    std::vector<std::string> userBankViolationDetails;
    size_t totalUserBankViolationCount = 0;
};

std::vector<CvNodeObservation> discoverCvTopology(
    const std::map<std::string, IndexedNode>& nodes,
    const std::map<std::string, stgxml::Element>& parsedXmls,
    const std::map<std::string, ParsedMidiLeaf>& midiLeaves,
    const std::map<std::string, ElementSnapshot>& elementSnapshots) {
    std::vector<CvNodeObservation> obs;
    std::map<std::string, std::set<int>> explicitPerElem;

    for (const auto& [path, info] : nodes) {
        const std::string elemName = inferElementNameFromPath(path);
        const int cvIdx = extractCvIndexFromToken(info.name);
        if (cvIdx >= 1 && cvIdx <= 6) {
            obs.push_back({
                elemName,
                cvIdx,
                path,
                nodeKindName(info.kind),
                "node_name",
                info.byteSize,
                info.sha256,
                false,
                false
            });
            explicitPerElem[elemName].insert(cvIdx);
        }
    }

    for (const auto& [leafPath, rootElem] : parsedXmls) {
        const std::string elemName = inferElementNameFromPath(leafPath);
        const size_t before = obs.size();
        scanXmlForCvObservations(
            leafPath, elemName, encodeRootTreePathSegment(rootElem.name), rootElem, false, obs);
        for (size_t i = before; i < obs.size(); ++i) {
            if (!obs[i].isReferenceOnly) {
                explicitPerElem[obs[i].elementName].insert(obs[i].cvIndex);
            }
        }
    }

    // F3: Observe SMF tracks k >= 1 (CV1..CV6) inside every *.pdc::Main.mid leaf,
    // tagging empty placeholder tracks (e.g. sparse CV6 gap) via emptyPlaceholder=true.
    for (const auto& [leafPath, parsedMidi] : midiLeaves) {
        if (!parsedMidi.parseOk || !isPdcMainMidPath(leafPath)) {
            continue;
        }
        const std::string elemName = inferElementNameFromPath(leafPath);
        const size_t trackCount = std::min(parsedMidi.timing.trackSpans.size(), parsedMidi.trackDigests.size());
        for (size_t trackIdx = 1; trackIdx < trackCount && trackIdx <= 6u; ++trackIdx) {
            const auto& span = parsedMidi.timing.trackSpans[trackIdx];
            const auto& digest = parsedMidi.trackDigests[trackIdx];
            const bool isEmpty = !span.hasChannelEvents && !digest.hasSysex;
            obs.push_back({
                elemName,
                static_cast<int>(trackIdx),
                leafPath + "#track[" + std::to_string(trackIdx) + "]",
                "SmfTrack",
                "smf_track",
                digest.byteSize,
                digest.sha256,
                isEmpty,
                false
            });
            if (!isEmpty) {
                explicitPerElem[elemName].insert(static_cast<int>(trackIdx));
            }
        }
    }

    for (const auto& [elemName, snap] : elementSnapshots) {
        if (snap.present && snap.trackCount > 0 && explicitPerElem[elemName].count(1) == 0) {
            std::string clipSig;
            for (const auto& l : snap.clipLinks) {
                clipSig += l + "\n";
            }
            obs.push_back({
                elemName,
                1,
                elemName + ".scn::<implicit-CV1>",
                "ImplicitCV1",
                "implicit_cv1",
                snap.trackCount,
                sha256Hex(clipSig),
                false,
                false
            });
        }
    }

    std::sort(obs.begin(), obs.end(), [](const CvNodeObservation& a, const CvNodeObservation& b) {
        return std::tie(a.elementName, a.cvIndex, a.nodePath, a.source) <
               std::tie(b.elementName, b.cvIndex, b.nodePath, b.source);
    });
    return obs;
}

std::string classifySysexBytes(const std::vector<uint8_t>& bytes) {
    if (bytes.size() >= 3 && bytes[0] == 0xF0u && bytes[1] == 0x42u && bytes[2] == 0x7Fu) {
        return "KORG_SYSEX_F0_42_7F";
    }
    if (bytes.size() >= 3 && bytes[0] == 0xF0u && bytes[1] == 0x42u && bytes[2] == 0x3Fu) {
        return "KORG_SYSEX_F0_42_3F";
    }
    if (bytes.size() >= 2 && bytes[0] == 0xF0u && bytes[1] == 0x42u) {
        return "KORG_SYSEX_F0_42_OTHER";
    }
    return "OTHER_SYSEX";
}

// Extracts ONLY structural SysEx header metadata (manufacturer / model-or-format / subtype IDs),
// never echoing arbitrary payload bytes.
void extractSysexHeaderMetadata(
    const std::vector<uint8_t>& bytes,
    std::string& manufacturerId,
    std::string& modelOrFormatId,
    std::string& subtypeId) {
    manufacturerId = "unknown";
    modelOrFormatId.clear();
    subtypeId.clear();
    if (bytes.size() < 2 || bytes[0] != 0xF0u) {
        return;
    }
    size_t next = 1;
    if (bytes[1] == 0x00u && bytes.size() >= 4) {
        manufacturerId = formatHexByte(bytes[1]) + " " + formatHexByte(bytes[2]) + " " + formatHexByte(bytes[3]);
        next = 4;
    } else if (bytes[1] != 0xF7u) {
        manufacturerId = formatHexByte(bytes[1]);
        next = 2;
    } else {
        return;
    }
    if (next < bytes.size() && bytes[next] != 0xF7u) {
        modelOrFormatId = formatHexByte(bytes[next]);
        ++next;
    }
    if (next < bytes.size() && bytes[next] != 0xF7u && (next + 1 < bytes.size())) {
        subtypeId = formatHexByte(bytes[next]);
    }
}

// Extracts ONLY the structural Korg SysEx family prefix (e.g. "42 7F 78 06 01", "42 7F 78 02 20",
// "42 3F 78 01 00"), NEVER raw private payload bytes.
std::string extractKorgHeaderPrefix(const std::vector<uint8_t>& bytes) {
    if (bytes.size() < 4 || bytes[0] != 0xF0u || bytes[1] != 0x42u) {
        return {};
    }
    size_t bodyEnd = bytes.size();
    if (bytes[bodyEnd - 1] == 0xF7u) {
        --bodyEnd;
    }
    if (bodyEnd <= 1u) {
        return {};
    }
    size_t headerBytes = 2u;
    if (bodyEnd >= 4u && (bytes[2] == 0x7Fu || bytes[2] == 0x3Fu) && bytes[3] == 0x78u) {
        headerBytes = std::min<size_t>(5u, bodyEnd - 1u);
    } else if (bodyEnd >= 4u && bytes.size() > 4u) {
        headerBytes = 3u;
    } else {
        headerBytes = std::min<size_t>(2u, bodyEnd - 1u);
    }
    std::string out;
    out.reserve(headerBytes * 3u);
    for (size_t i = 0; i < headerBytes; ++i) {
        if (i > 0) {
            out += ' ';
        }
        out += formatHexByteBare(bytes[1u + i]);
    }
    return out;
}

struct UserBankEventKey {
    uint64_t absTick = 0;
    uint32_t trackIdx = 0;
    int16_t msb = -1;
    int16_t lsb = -1;
    int16_t pc = -1; // -1 for CC0/CC32 bank event, 0..127 for Program Change
    uint8_t channel = 0;
    bool operator==(const UserBankEventKey&) const = default;
};

struct UserBankEventKeyHash {
    size_t operator()(const UserBankEventKey& k) const noexcept {
        uint64_t h = k.absTick;
        h ^= static_cast<uint64_t>(k.trackIdx) * 0x9E3779B97F4A7C15ULL;
        const uint64_t packed =
            (static_cast<uint64_t>(static_cast<uint16_t>(k.msb)) << 48u) |
            (static_cast<uint64_t>(static_cast<uint16_t>(k.lsb)) << 32u) |
            (static_cast<uint64_t>(static_cast<uint16_t>(k.pc)) << 16u) |
            static_cast<uint64_t>(k.channel);
        h ^= packed + 0x9E3779B97F4A7C15ULL + (h << 6u) + (h >> 2u);
        h ^= (h >> 33u);
        h *= 0xff51afd7ed558ccdULL;
        h ^= (h >> 33u);
        return static_cast<size_t>(h);
    }
};

struct UserBankEventCollector {
    std::unordered_set<UserBankEventKey, UserBankEventKeyHash> seen;
    size_t maxStored = kMaxHygieneViolationsStored;

    void recordCc(ParsedMidiLeaf& out, int msb, int lsb, int ch, size_t trackIdx, uint64_t absTick) {
        const UserBankEventKey key{
            absTick,
            static_cast<uint32_t>(trackIdx),
            static_cast<int16_t>(msb),
            static_cast<int16_t>(lsb),
            static_cast<int16_t>(-1),
            static_cast<uint8_t>(ch)
        };
        if (!seen.insert(key).second) {
            return;
        }
        ++out.totalUserBankViolationCount;
        if (out.userBankViolationDetails.size() < maxStored) {
            out.userBankViolationDetails.push_back(
                "User-bank CC0/CC32 address MSB=" + std::to_string(msb) +
                " LSB=" + std::to_string(lsb) +
                " on ch=" + std::to_string(ch) +
                " track=" + std::to_string(trackIdx) +
                " tick=" + std::to_string(absTick));
        }
    }

    void recordPc(ParsedMidiLeaf& out, int msb, int lsb, int pc, int ch, size_t trackIdx, uint64_t absTick) {
        const UserBankEventKey key{
            absTick,
            static_cast<uint32_t>(trackIdx),
            static_cast<int16_t>(msb),
            static_cast<int16_t>(lsb),
            static_cast<int16_t>(pc),
            static_cast<uint8_t>(ch)
        };
        if (!seen.insert(key).second) {
            return;
        }
        ++out.totalUserBankViolationCount;
        if (out.userBankViolationDetails.size() < maxStored) {
            out.userBankViolationDetails.push_back(
                "User-bank Program Change MSB=" + std::to_string(msb) +
                " LSB=" + std::to_string(lsb) +
                " PC=" + std::to_string(pc) +
                " on ch=" + std::to_string(ch) +
                " track=" + std::to_string(trackIdx) +
                " tick=" + std::to_string(absTick));
        }
    }
};

// Returns false if collectSelects is true and select count exceeds maxSelects.
bool resolveCrossTrackBankEvents(
    std::vector<ParsedBankOrPcRaw> rawBankPc,
    ParsedMidiLeaf& out,
    UserBankEventCollector& ubCollector,
    bool collectSelects,
    size_t maxSelects) {
    if (rawBankPc.empty()) {
        return true;
    }
    std::stable_sort(rawBankPc.begin(), rawBankPc.end(), [](const ParsedBankOrPcRaw& a, const ParsedBankOrPcRaw& b) {
        return std::tie(a.absTick, a.trackIdx, a.fileOrder) < std::tie(b.absTick, b.trackIdx, b.fileOrder);
    });

    std::array<int, 17> msb;
    std::array<int, 17> lsb;
    std::array<bool, 17> dirtyBank;
    std::array<uint64_t, 17> lastBankTick;
    std::array<uint32_t, 17> lastBankTrack;
    msb.fill(-1);
    lsb.fill(-1);
    dirtyBank.fill(false);
    lastBankTick.fill(0);
    lastBankTrack.fill(0);

    bool selectCapExceeded = false;
    for (const auto& ev : rawBankPc) {
        const size_t chIdx = static_cast<size_t>(ev.channel);
        if (ev.cc == 0) {
            msb[chIdx] = static_cast<int>(ev.value);
            dirtyBank[chIdx] = true;
            lastBankTick[chIdx] = ev.absTick;
            lastBankTrack[chIdx] = ev.trackIdx;
            if (isUserBankAddress(msb[chIdx], lsb[chIdx])) {
                ubCollector.recordCc(out, msb[chIdx], lsb[chIdx], static_cast<int>(ev.channel),
                                     static_cast<size_t>(ev.trackIdx), ev.absTick);
            }
        } else if (ev.cc == 32) {
            lsb[chIdx] = static_cast<int>(ev.value);
            dirtyBank[chIdx] = true;
            lastBankTick[chIdx] = ev.absTick;
            lastBankTrack[chIdx] = ev.trackIdx;
            if (isUserBankAddress(msb[chIdx], lsb[chIdx])) {
                ubCollector.recordCc(out, msb[chIdx], lsb[chIdx], static_cast<int>(ev.channel),
                                     static_cast<size_t>(ev.trackIdx), ev.absTick);
            }
        } else {
            const bool ub = isUserBankAddress(msb[chIdx], lsb[chIdx]);
            if (collectSelects) {
                if (out.selects.size() >= maxSelects) {
                    selectCapExceeded = true;
                } else {
                    out.selects.push_back({
                        ev.absTick,
                        ev.trackIdx,
                        static_cast<int16_t>(msb[chIdx]),
                        static_cast<int16_t>(lsb[chIdx]),
                        static_cast<int16_t>(ev.value),
                        (ev.absTick == 0) ? SelectScope::Tick0 : SelectScope::InClip,
                        ev.channel,
                        ub
                    });
                }
            }
            dirtyBank[chIdx] = false;
            if (ub) {
                ubCollector.recordPc(out, msb[chIdx], lsb[chIdx], static_cast<int>(ev.value),
                                     static_cast<int>(ev.channel), static_cast<size_t>(ev.trackIdx), ev.absTick);
            }
        }
    }

    for (int ch = 1; ch <= 16; ++ch) {
        const size_t chIdx = static_cast<size_t>(ch);
        if (dirtyBank[chIdx]) {
            const bool ub = isUserBankAddress(msb[chIdx], lsb[chIdx]);
            if (collectSelects) {
                if (out.selects.size() >= maxSelects) {
                    selectCapExceeded = true;
                } else {
                    out.selects.push_back({
                        lastBankTick[chIdx],
                        lastBankTrack[chIdx],
                        static_cast<int16_t>(msb[chIdx]),
                        static_cast<int16_t>(lsb[chIdx]),
                        static_cast<int16_t>(-1),
                        SelectScope::DanglingBank,
                        static_cast<uint8_t>(ch),
                        ub
                    });
                }
            }
        }
    }
    return !selectCapExceeded;
}

ParsedMidiLeaf parseMidiLeafBytes(const std::string& bytes, SideMidiBudget& sideBudget) {
    ParsedMidiLeaf out;
    out.present = true;
    out.timing.present = true;

    const auto* p = reinterpret_cast<const uint8_t*>(bytes.data());
    const size_t n = bytes.size();
    std::vector<ParsedBankOrPcRaw> rawBankPc;
    UserBankEventCollector ubCollector;
    uint32_t rawOrder = 0;
    size_t totalMetaEventCount = 0;
    size_t leafPcCount = 0;

    auto fail = [&](const std::string& err) {
        // Resolve any bank/program events observed prior to truncation/error (P1 #1) for
        // User-bank hygiene only, without retaining select vectors on a failed leaf.
        if (!rawBankPc.empty()) {
            (void)resolveCrossTrackBankEvents(std::move(rawBankPc), out, ubCollector, false, 0u);
            rawBankPc.clear();
        }
        out.channelEvents.clear();
        out.channelEvents.shrink_to_fit();
        out.metaEvents.clear();
        out.metaEvents.shrink_to_fit();
        out.sysexEvents.clear();
        out.sysexEvents.shrink_to_fit();
        out.selects.clear();
        out.selects.shrink_to_fit();
        out.parseOk = false;
        out.parseError = err;
        out.timing.parseOk = false;
        out.timing.parseError = err;
        return out;
    };

    if (n < 14 || std::memcmp(p, "MThd", 4) != 0) {
        return fail("not a Standard MIDI File (missing MThd header)");
    }
    auto be16 = [&](size_t i) -> uint16_t {
        return static_cast<uint16_t>((uint16_t(p[i]) << 8) | uint16_t(p[i + 1]));
    };
    auto be32 = [&](size_t i) -> uint32_t {
        return (uint32_t(p[i]) << 24) | (uint32_t(p[i + 1]) << 16) |
               (uint32_t(p[i + 2]) << 8) | uint32_t(p[i + 3]);
    };
    auto readVlq = [&](size_t& o, size_t end, uint32_t& v) -> bool {
        v = 0;
        for (int i = 0; i < 4; ++i) {
            if (o >= end) {
                return false;
            }
            const uint8_t b = p[o++];
            v = (v << 7) | (b & 0x7Fu);
            if ((b & 0x80u) == 0) {
                return true;
            }
        }
        return false;
    };

    const uint32_t headerLen = be32(4);
    if (headerLen < 6 || headerLen > n - 8) {
        return fail("invalid SMF header length");
    }
    const uint16_t format = be16(8);
    const uint16_t declaredTracks = be16(10);
    const uint16_t rawDivision = be16(12);
    if (format > 1) {
        return fail("unsupported SMF format " + std::to_string(format) + " (expected 0 or 1)");
    }
    if (format == 0 && declaredTracks != 1) {
        return fail("SMF format 0 must declare exactly 1 track");
    }

    out.timing.format = format;
    out.timing.trackCount = declaredTracks;
    if ((rawDivision & 0x8000u) != 0) {
        out.timing.isSmpteDivision = true;
        out.timing.ppqn = 0;
    } else {
        out.timing.isSmpteDivision = false;
        out.timing.ppqn = rawDivision;
    }

    size_t o = 8 + static_cast<size_t>(headerLen);
    size_t foundTracks = 0;

    while (n - o >= 8) {
        if (std::memcmp(p + o, "MTrk", 4) != 0) {
            return fail("unexpected non-MTrk chunk in SMF");
        }
        const uint32_t chunkLen = be32(o + 4);
        o += 8;
        if (chunkLen > n - o) {
            return fail("MTrk chunk runs past end of MIDI leaf");
        }
        const size_t trackEnd = o + static_cast<size_t>(chunkLen);
        const size_t trackIdx = foundTracks++;

        MidiTrackDigest trackDigest;
        trackDigest.byteSize = static_cast<size_t>(chunkLen);
        trackDigest.sha256 = sha256Hex(p + o, static_cast<size_t>(chunkLen));

        MidiTrackTimingSpan span;
        span.trackIdx = trackIdx;
        bool hasAnyEvent = false;
        bool endOfTrackSeen = false;
        uint8_t runningStatus = 0;
        uint64_t absTick = 0;

        // Per-track incremental bank state (catches User-bank immediately even if track truncates later).
        std::array<int, 17> trackMsb;
        std::array<int, 17> trackLsb;
        trackMsb.fill(-1);
        trackLsb.fill(-1);

        // Per-track multi-packet F0/F7 SysEx continuation reassembly state (P1 #6 & #8).
        bool sysexActive = false;
        uint64_t sysexStartTick = 0;
        std::vector<uint64_t> sysexPacketTicks;
        std::vector<size_t> sysexPacketLengths;
        std::vector<uint8_t> sysexBuffer;

        auto emitReassembledSysex = [&](uint64_t startTick,
                                        std::vector<uint64_t> packetTicks,
                                        std::vector<size_t> packetLengths,
                                        std::vector<uint8_t> logicalBytes,
                                        std::string& outCapErr) -> bool {
            if (out.sysexEvents.size() >= kMaxSysexEventsPerLeaf) {
                outCapErr = "SMF SysEx event count exceeds per-leaf limit (" +
                            std::to_string(kMaxSysexEventsPerLeaf) + ")";
                return false;
            }
            if (out.sysexEvents.size() >= sideBudget.remainingSysexEvents) {
                sideBudget.remainingSysexEvents = 0;
                outCapErr = "aggregate SMF SysEx event count exceeds per-side limit (" +
                            std::to_string(kMaxTotalSysexEventsPerSide) + ")";
                return false;
            }
            ParsedSysexEvent ev;
            ev.trackIdx = trackIdx;
            ev.absTick = startTick;
            ev.korgClass = classifySysexBytes(logicalBytes);
            extractSysexHeaderMetadata(logicalBytes, ev.manufacturerId, ev.modelOrFormatId, ev.subtypeId);
            ev.korgHeader = extractKorgHeaderPrefix(logicalBytes);
            ev.packetTicks = std::move(packetTicks);
            ev.packetLengths = std::move(packetLengths);
            ev.logicalBytes = std::move(logicalBytes);
            out.sysexEvents.push_back(std::move(ev));
            trackDigest.hasSysex = true;
            return true;
        };

        auto flushCompletedSysex = [&](std::string& outCapErr) -> bool {
            if (!sysexActive) {
                return true;
            }
            const bool ok = emitReassembledSysex(
                sysexStartTick,
                std::move(sysexPacketTicks),
                std::move(sysexPacketLengths),
                std::move(sysexBuffer),
                outCapErr);
            sysexActive = false;
            sysexStartTick = 0;
            sysexPacketTicks.clear();
            sysexPacketLengths.clear();
            sysexBuffer.clear();
            return ok;
        };

        while (o < trackEnd) {
            if (endOfTrackSeen) {
                return fail("event encountered after End of Track in track " + std::to_string(trackIdx));
            }
            uint32_t delta = 0;
            if (!readVlq(o, trackEnd, delta) || o >= trackEnd) {
                return fail("truncated delta-time in track " + std::to_string(trackIdx));
            }
            if (absTick > std::numeric_limits<uint64_t>::max() - delta) {
                return fail("tick overflow in track " + std::to_string(trackIdx));
            }
            absTick += delta;
            if (!hasAnyEvent) {
                span.minAnyTick = absTick;
                span.maxAnyTick = absTick;
                hasAnyEvent = true;
            } else {
                span.maxAnyTick = std::max(span.maxAnyTick, absTick);
            }
            ++span.eventCount;

            const uint8_t b0 = p[o];
            if (b0 == 0xFFu) {
                if (trackEnd - o < 2) {
                    return fail("truncated meta event in track " + std::to_string(trackIdx));
                }
                const uint8_t metaType = p[o + 1];
                o += 2;
                uint32_t metaLen = 0;
                if (!readVlq(o, trackEnd, metaLen) || metaLen > trackEnd - o) {
                    return fail("meta event runs past end of track " + std::to_string(trackIdx));
                }
                ++totalMetaEventCount;
                if (totalMetaEventCount > kMaxMetaEventsPerLeaf) {
                    return fail("SMF meta event count exceeds per-leaf limit (" +
                                std::to_string(kMaxMetaEventsPerLeaf) + ")");
                }
                if (totalMetaEventCount > sideBudget.remainingMetaEvents) {
                    sideBudget.remainingMetaEvents = 0;
                    return fail("aggregate SMF meta event count exceeds per-side limit (" +
                                std::to_string(kMaxTotalMetaEventsPerSide) + ")");
                }
                if (metaType == 0x2Fu && metaLen == 0) {
                    if (sysexActive) {
                        return fail("unterminated SysEx: 0xF0 message missing terminating 0xF7 before End of Track in track " +
                                    std::to_string(trackIdx));
                    }
                    endOfTrackSeen = true;
                    span.endOfTrackTick = absTick;
                } else if (metaType == 0x58u && metaLen == 4) {
                    const int num = static_cast<int>(p[o]);
                    const int denPow = static_cast<int>(p[o + 1]);
                    const int den = (denPow >= 0 && denPow < 16) ? (1 << denPow) : 0;
                    out.timing.timeSignatures.push_back({
                        trackIdx,
                        absTick,
                        num,
                        den,
                        static_cast<int>(p[o + 2]),
                        static_cast<int>(p[o + 3])
                    });
                } else if (metaType == 0x51u && metaLen == 3) {
                    const uint32_t us = (uint32_t(p[o]) << 16) | (uint32_t(p[o + 1]) << 8) | uint32_t(p[o + 2]);
                    const double bpm = (us > 0) ? (60000000.0 / static_cast<double>(us)) : 0.0;
                    out.timing.tempos.push_back({trackIdx, absTick, us, bpm});
                } else {
                    // F8: Structural record only (meta type + track + tick + payload length + SHA-256 prefix;
                    // ZERO raw meta text/bytes ever retained or emitted).
                    ParsedMetaEvent me;
                    me.absTick = absTick;
                    me.trackIdx = static_cast<uint32_t>(trackIdx);
                    me.payloadLength = metaLen;
                    me.metaType = metaType;
                    const std::string digest = sha256Hex(p + o, static_cast<size_t>(metaLen));
                    for (size_t k = 0; k < me.sha256Prefix.size() && k < digest.size(); ++k) {
                        me.sha256Prefix[k] = digest[k];
                    }
                    out.metaEvents.push_back(me);
                }
                o += metaLen;
                runningStatus = 0;
                continue;
            }

            if (b0 == 0xF0u || b0 == 0xF7u) {
                ++o;
                uint32_t sysexLen = 0;
                if (!readVlq(o, trackEnd, sysexLen) || sysexLen > trackEnd - o) {
                    return fail("SysEx event runs past end of track " + std::to_string(trackIdx));
                }
                if (b0 == 0xF0u) {
                    if (sysexActive) {
                        return fail("interrupted SysEx: new 0xF0 started before terminating 0xF7 in track " +
                                    std::to_string(trackIdx));
                    }
                    sysexStartTick = absTick;
                    sysexPacketTicks = {absTick};
                    sysexPacketLengths = {1u + static_cast<size_t>(sysexLen)};
                    sysexBuffer.clear();
                    sysexBuffer.reserve(1u + static_cast<size_t>(sysexLen));
                    sysexBuffer.push_back(0xF0u);
                    sysexBuffer.insert(sysexBuffer.end(), p + o, p + o + sysexLen);
                    if (sysexLen > 0 && p[o + sysexLen - 1] == 0xF7u) {
                        sysexActive = true;
                        std::string sysexCapErr;
                        if (!flushCompletedSysex(sysexCapErr)) {
                            return fail(sysexCapErr);
                        }
                    } else {
                        sysexActive = true;
                    }
                } else {
                    if (sysexActive) {
                        sysexPacketTicks.push_back(absTick);
                        sysexPacketLengths.push_back(static_cast<size_t>(sysexLen));
                        sysexBuffer.insert(sysexBuffer.end(), p + o, p + o + sysexLen);
                        if (sysexLen > 0 && p[o + sysexLen - 1] == 0xF7u) {
                            std::string sysexCapErr;
                            if (!flushCompletedSysex(sysexCapErr)) {
                                return fail(sysexCapErr);
                            }
                        }
                    } else {
                        std::vector<uint8_t> escapeBytes;
                        escapeBytes.reserve(1u + static_cast<size_t>(sysexLen));
                        escapeBytes.push_back(0xF7u);
                        escapeBytes.insert(escapeBytes.end(), p + o, p + o + sysexLen);
                        std::string sysexCapErr;
                        if (!emitReassembledSysex(
                                absTick,
                                {absTick},
                                {1u + static_cast<size_t>(sysexLen)},
                                std::move(escapeBytes),
                                sysexCapErr)) {
                            return fail(sysexCapErr);
                        }
                    }
                }
                o += sysexLen;
                runningStatus = 0;
                continue;
            }

            if ((b0 & 0x80u) != 0) {
                runningStatus = b0;
                ++o;
            }
            if (runningStatus < 0x80u || runningStatus >= 0xF0u) {
                return fail("invalid channel status or missing running status in track " + std::to_string(trackIdx));
            }
            const uint8_t hi = static_cast<uint8_t>(runningStatus & 0xF0u);
            const int ch = static_cast<int>(runningStatus & 0x0Fu) + 1;
            const size_t chIdx = static_cast<size_t>(ch);
            const size_t dataCount = (hi == 0xC0u || hi == 0xD0u) ? 1u : 2u;
            if (dataCount > trackEnd - o) {
                return fail("channel event runs past end of track " + std::to_string(trackIdx));
            }
            for (size_t d = 0; d < dataCount; ++d) {
                if ((p[o + d] & 0x80u) != 0) {
                    return fail("channel data byte has high bit set in track " + std::to_string(trackIdx));
                }
            }

            // R1: Explicit per-leaf & per-side aggregate channel-event caps failing closed via MIDI_PARSE_FAILED.
            if (out.channelEvents.size() >= kMaxChannelEventsPerLeaf) {
                return fail("SMF channel event count exceeds per-leaf limit (" +
                            std::to_string(kMaxChannelEventsPerLeaf) + ")");
            }
            if (out.channelEvents.size() >= sideBudget.remainingChannelEvents) {
                sideBudget.remainingChannelEvents = 0;
                return fail("aggregate SMF channel event count exceeds per-side limit (" +
                            std::to_string(kMaxTotalChannelEventsPerSide) + ")");
            }

            if (!span.hasChannelEvents) {
                span.hasChannelEvents = true;
                span.minChannelTick = absTick;
                span.maxChannelTick = absTick;
            } else {
                span.maxChannelTick = std::max(span.maxChannelTick, absTick);
            }

            const int d1 = static_cast<int>(p[o]);
            const int d2 = (dataCount == 2u) ? static_cast<int>(p[o + 1]) : 0;
            o += dataCount;

            if (hi == 0x90u && d2 > 0) {
                out.channelEvents.push_back(
                    ParsedChannelEvent::make(trackIdx, absTick, ChannelEventKind::NoteOn, ch, d1, d2));
            } else if (hi == 0x80u || (hi == 0x90u && d2 == 0)) {
                out.channelEvents.push_back(
                    ParsedChannelEvent::make(trackIdx, absTick, ChannelEventKind::NoteOff, ch, d1, d2));
            } else if (hi == 0xA0u) {
                out.channelEvents.push_back(
                    ParsedChannelEvent::make(trackIdx, absTick, ChannelEventKind::PolyAftertouch, ch, d1, d2));
            } else if (hi == 0xB0u) {
                out.channelEvents.push_back(
                    ParsedChannelEvent::make(trackIdx, absTick, ChannelEventKind::Cc, ch, d1, d2));
                if (d1 == 0 || d1 == 32) {
                    rawBankPc.push_back({
                        absTick,
                        static_cast<uint32_t>(trackIdx),
                        rawOrder++,
                        static_cast<int8_t>(d1),
                        static_cast<uint8_t>(ch),
                        static_cast<uint8_t>(d2)
                    });
                    if (d1 == 0) {
                        trackMsb[chIdx] = d2;
                    } else {
                        trackLsb[chIdx] = d2;
                    }
                    if (isUserBankAddress(trackMsb[chIdx], trackLsb[chIdx])) {
                        ubCollector.recordCc(out, trackMsb[chIdx], trackLsb[chIdx], ch, trackIdx, absTick);
                    }
                }
            } else if (hi == 0xC0u) {
                out.channelEvents.push_back(
                    ParsedChannelEvent::make(trackIdx, absTick, ChannelEventKind::Pc, ch, d1, 0));
                rawBankPc.push_back({
                    absTick,
                    static_cast<uint32_t>(trackIdx),
                    rawOrder++,
                    static_cast<int8_t>(-1),
                    static_cast<uint8_t>(ch),
                    static_cast<uint8_t>(d1)
                });
                if (isUserBankAddress(trackMsb[chIdx], trackLsb[chIdx])) {
                    ubCollector.recordPc(out, trackMsb[chIdx], trackLsb[chIdx], d1, ch, trackIdx, absTick);
                }
                ++leafPcCount;
                if (leafPcCount > kMaxSelectEventsPerLeaf) {
                    return fail("SMF bank/program select count exceeds per-leaf limit (" +
                                std::to_string(kMaxSelectEventsPerLeaf) + ")");
                }
                if (leafPcCount > sideBudget.remainingSelectEvents) {
                    sideBudget.remainingSelectEvents = 0;
                    return fail("aggregate SMF bank/program select count exceeds per-side limit (" +
                                std::to_string(kMaxTotalSelectEventsPerSide) + ")");
                }
            } else if (hi == 0xD0u) {
                out.channelEvents.push_back(
                    ParsedChannelEvent::make(trackIdx, absTick, ChannelEventKind::ChannelPressure, ch, d1, 0));
            } else if (hi == 0xE0u) {
                const int bend = d1 | (d2 << 7);
                out.channelEvents.push_back(
                    ParsedChannelEvent::make(trackIdx, absTick, ChannelEventKind::PitchBend, ch, bend, 0));
            }
        }

        if (sysexActive) {
            return fail("unterminated SysEx: 0xF0 message missing terminating 0xF7 at end of track " +
                        std::to_string(trackIdx));
        }

        if (!endOfTrackSeen) {
            return fail("track " + std::to_string(trackIdx) + " missing End of Track meta event");
        }
        out.timing.trackSpans.push_back(span);
        out.trackDigests.push_back(std::move(trackDigest));
    }

    if (o != n) {
        return fail("trailing bytes after final MTrk chunk");
    }
    if (foundTracks != declaredTracks) {
        return fail("SMF header declares " + std::to_string(declaredTracks) +
                    " tracks but found " + std::to_string(foundTracks));
    }

    const size_t maxLeafSelects = std::min(kMaxSelectEventsPerLeaf, sideBudget.remainingSelectEvents);
    const bool selectsOk =
        resolveCrossTrackBankEvents(std::move(rawBankPc), out, ubCollector, true, maxLeafSelects);
    rawBankPc.clear();
    if (!selectsOk) {
        if (sideBudget.remainingSelectEvents < kMaxSelectEventsPerLeaf) {
            sideBudget.remainingSelectEvents = 0;
            return fail("aggregate SMF bank/program select count exceeds per-side limit (" +
                        std::to_string(kMaxTotalSelectEventsPerSide) + ")");
        }
        return fail("SMF bank/program select count exceeds per-leaf limit (" +
                    std::to_string(kMaxSelectEventsPerLeaf) + ")");
    }
    std::sort(out.channelEvents.begin(), out.channelEvents.end(),
              [](const ParsedChannelEvent& a, const ParsedChannelEvent& b) {
                  return a.keyTuple() < b.keyTuple();
              });
    std::sort(out.metaEvents.begin(), out.metaEvents.end(),
              [](const ParsedMetaEvent& a, const ParsedMetaEvent& b) {
                  return a.keyTuple() < b.keyTuple();
              });
    sideBudget.remainingChannelEvents -= out.channelEvents.size();
    sideBudget.remainingMetaEvents -= totalMetaEventCount;
    sideBudget.remainingSysexEvents -= out.sysexEvents.size();
    sideBudget.remainingSelectEvents -= out.selects.size();
    out.parseOk = true;
    out.timing.parseOk = true;
    return out;
}

// ── Hygiene scanner (NATIVE_SOUND_WRITE_HOLD) — O(N) hash-set dedup + bounded storage (R2) ──

struct HygieneViolationKey {
    std::string side;
    std::string category;
    std::string path;
    std::string detail;
    bool operator==(const HygieneViolationKey&) const = default;
};

struct HygieneViolationKeyHash {
    size_t operator()(const HygieneViolationKey& k) const noexcept {
        const std::hash<std::string> sh;
        size_t h = sh(k.side);
        h ^= sh(k.category) + 0x9e3779b9u + (h << 6u) + (h >> 2u);
        h ^= sh(k.path) + 0x9e3779b9u + (h << 6u) + (h >> 2u);
        h ^= sh(k.detail) + 0x9e3779b9u + (h << 6u) + (h >> 2u);
        return h;
    }
};

struct HygieneCollector {
    std::unordered_set<HygieneViolationKey, HygieneViolationKeyHash> seen;
    std::vector<HygieneViolation> stored;
    size_t totalCount = 0;
    bool truncated = false;
    size_t maxStored = kMaxHygieneViolationsStored;

    void add(HygieneViolation v) {
        HygieneViolationKey key{v.side, v.category, v.path, v.detail};
        if (!seen.insert(std::move(key)).second) {
            return;
        }
        ++totalCount;
        if (stored.size() < maxStored) {
            stored.push_back(std::move(v));
        } else {
            truncated = true;
        }
    }

    void addTruncatedOverflow(size_t extraUniqueCount) {
        if (extraUniqueCount > 0) {
            totalCount += extraUniqueCount;
            truncated = true;
        }
    }
};

void scanTreeForForbiddenArtifacts(
    const roottree::Node& node,
    const std::string& path,
    const std::string& side,
    HygieneCollector& violations) {
    if (node.kind != roottree::Node::Root) {
        const std::string lowerName = toLowerAscii(node.name);
        const std::string lowerPath = toLowerAscii(path);
        if (lowerName == "pcm" ||
            lowerPath == "pcm" ||
            endsWithAscii(lowerPath, "::pcm") ||
            lowerPath.compare(0, 5, "pcm::") == 0 ||
            lowerPath.find("::pcm::") != std::string::npos ||
            containsForbiddenSoundToken(lowerName) ||
            containsForbiddenSoundToken(lowerPath)) {
            violations.add({
                side,
                "FORBIDDEN_ARTIFACT",
                path,
                "forbidden sound/sample artifact path or node name under NATIVE_SOUND_WRITE_HOLD"
            });
        }

        if (node.kind == roottree::Node::Leaf) {
            if (node.payload.size() >= 4 &&
                (std::memcmp(node.payload.data(), "OC31", 4) == 0 ||
                 std::memcmp(node.payload.data(), "KORF", 4) == 0)) {
                violations.add({
                    side,
                    "FORBIDDEN_ARTIFACT",
                    path,
                    "forbidden sound container binary header (OC31/KORF) under NATIVE_SOUND_WRITE_HOLD"
                });
            }

            if (!isMidiLeafCandidate(lowerName, node.payload)) {
                const bool isXml = endsWithInsensitive(lowerName, ".xml");
                if (containsForbiddenSoundToken(toLowerAscii(node.payload))) {
                    violations.add({
                        side,
                        "FORBIDDEN_ARTIFACT",
                        path,
                        "forbidden sound/sample artifact token in leaf payload under NATIVE_SOUND_WRITE_HOLD"
                    });
                }

                std::string decodedRaw;
                if (!decodeXmlEntitiesSinglePass(node.payload, false, decodedRaw)) {
                    violations.add({
                        side,
                        "FORBIDDEN_ARTIFACT",
                        path,
                        "malformed character reference in leaf payload"
                    });
                } else if (containsForbiddenSoundToken(toLowerAscii(decodedRaw))) {
                    violations.add({
                        side,
                        "FORBIDDEN_ARTIFACT",
                        path,
                        "XML-entity-decoded forbidden sound/sample artifact token under NATIVE_SOUND_WRITE_HOLD"
                    });
                }

                const std::string stripped = stripXmlCommentsAndPis(node.payload);
                std::string decodedStripped;
                if (!decodeXmlEntitiesSinglePass(stripped, isXml, decodedStripped)) {
                    if (isXml) {
                        violations.add({
                            side,
                            "FORBIDDEN_ARTIFACT",
                            path,
                            "malformed XML character reference in XML leaf"
                        });
                    }
                } else if (containsForbiddenSoundToken(toLowerAscii(decodedStripped))) {
                    violations.add({
                        side,
                        "FORBIDDEN_ARTIFACT",
                        path,
                        "comment-stripped/entity-decoded forbidden sound/sample artifact token under NATIVE_SOUND_WRITE_HOLD"
                    });
                }

                if (isXml) {
                    stgxml::Element parsed;
                    if (stgxml::Parser(node.payload).parse(parsed) && xmlElementContainsForbiddenToken(parsed)) {
                        violations.add({
                            side,
                            "FORBIDDEN_ARTIFACT",
                            path,
                            "parsed XML element/attribute/text references forbidden sound/sample artifact"
                        });
                    }
                }
            }
        }
    }

    std::map<std::string, size_t> nameCounts;
    for (const auto& c : node.children) {
        ++nameCounts[c.name];
    }
    std::map<std::string, size_t> seen;
    for (const auto& child : node.children) {
        std::string seg = encodeRootTreePathSegment(child.name);
        if (nameCounts[child.name] > 1) {
            seg += "[" + std::to_string(seen[child.name]++) + "]";
        }
        const std::string childPath = path.empty() ? seg : (path + "::" + seg);
        scanTreeForForbiddenArtifacts(child, childPath, side, violations);
    }
}

// ── Single-side analysis container ──

struct SideAnalysis {
    roottree::Tree tree;
    std::map<std::string, IndexedNode> nodes;
    std::map<std::string, stgxml::Element> parsedXmls;
    std::map<std::string, std::string> unparseableXmlReasons;
    std::map<std::string, ParamEntry> params;
    std::string styleSessionPath;
    std::map<std::string, ElementSnapshot> elements; // keyed by kElementMappings[i].name
    std::map<std::string, std::pair<std::string, std::string>> extraScenes; // sceneName -> (path, sha256)
    std::vector<CvNodeObservation> cvObservations;
    std::map<std::string, ParsedMidiLeaf> midiLeaves;
    SingleStgValidationReport validation;
};

SideAnalysis analyzeOneSide(
    const std::string& bytes,
    const std::string& sideName,
    HygieneCollector& hygieneViolations) {
    SideAnalysis s;

    // Dimension 9: independent validateStgBytes() + RootTree parse -> re-serialize round-trip
    const StgValidationResult val = validateStgBytes(bytes);
    s.validation.validateStgOk = val.ok();
    s.validation.validationCode = val.code;
    s.validation.validationCodeName = stgValidationCodeName(val.code);
    s.validation.validationError = val.error;

    s.tree = roottree::parse(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
    s.validation.rootTreeParseOk = s.tree.ok;
    s.validation.rootTreeParseError = s.tree.error;

    if (!s.tree.ok) {
        return s;
    }

    std::string reserialized;
    std::string writeErr;
    s.validation.rootTreeReserializeOk = roottree::write(s.tree.root, reserialized, writeErr);
    s.validation.rootTreeReserializeError = writeErr;
    s.validation.roundTripByteExact = s.validation.rootTreeReserializeOk && (reserialized == bytes);

    // Dimension 1: full node index with unambiguous percent-escaped paths
    indexRootTreeRecursive(s.tree.root, "", -1, true, s.nodes);

    // Hygiene scan across all nodes/paths/payloads
    scanTreeForForbiddenArtifacts(s.tree.root, "", sideName, hygieneViolations);

    // Parse SMF (by .mid suffix OR MThd magic header) and XML leaves with per-side aggregate MIDI budgets.
    SideMidiBudget sideMidiBudget;
    for (const auto& [path, info] : s.nodes) {
        if (info.kind != roottree::Node::Leaf || info.node == nullptr) {
            continue;
        }
        const std::string& payload = info.node->payload;
        if (isMidiLeafCandidate(path, payload)) {
            ParsedMidiLeaf parsedMidi = parseMidiLeafBytes(payload, sideMidiBudget);
            // P1 #1: Record MIDI_PARSE_FAILED before bulk USER_BANK details so a flood of
            // User-bank events never crowds out a parse/cap failure record.
            if (!parsedMidi.parseOk) {
                hygieneViolations.add({
                    sideName,
                    "MIDI_PARSE_FAILED",
                    path,
                    "fail-closed hygiene block: malformed or truncated SMF payload (" + parsedMidi.parseError + ")"
                });
            }
            for (const auto& ubDetail : parsedMidi.userBankViolationDetails) {
                hygieneViolations.add({sideName, "USER_BANK", path, ubDetail});
            }
            if (parsedMidi.totalUserBankViolationCount > parsedMidi.userBankViolationDetails.size()) {
                hygieneViolations.addTruncatedOverflow(
                    parsedMidi.totalUserBankViolationCount - parsedMidi.userBankViolationDetails.size());
            }
            s.midiLeaves.emplace(path, std::move(parsedMidi));
        } else if (isXmlCandidateLeaf(path, payload)) {
            stgxml::Element elem;
            if (stgxml::Parser(payload).parse(elem)) {
                scanXmlForParams(path, encodeRootTreePathSegment(elem.name), elem, s.params);
                s.parsedXmls.emplace(path, std::move(elem));
            } else {
                s.unparseableXmlReasons.emplace(path, "malformed XML payload (reported as opaque binary)");
            }
        }
    }

    // Dimension 4: Element snapshots for all 15 observed elements + extra scenes
    const roottree::Node* styleSession = locateStyleSession(s.tree.root, s.styleSessionPath);
    std::map<std::string, std::pair<int, int>> sessionLinks;
    if (styleSession != nullptr) {
        const auto sessXmlIt = s.parsedXmls.find(s.styleSessionPath + "::SessionDescription.xml");
        if (sessXmlIt != s.parsedXmls.end()) {
            for (const auto& child : sessXmlIt->second.children) {
                if (child.name == "RESOURCE") {
                    const auto* nameAttr = stgxml::attr(child, "name");
                    if (nameAttr != nullptr) {
                        unsigned role = 0;
                        unsigned sceneNum = 0;
                        const int rVal = stgxml::number(child, "role", role) ? static_cast<int>(role) : -1;
                        const int sVal = stgxml::number(child, "scenenum", sceneNum) ? static_cast<int>(sceneNum) : -1;
                        sessionLinks[*nameAttr] = {rVal, sVal};
                    }
                }
            }
        }

        for (const auto& child : styleSession->children) {
            if (child.kind == roottree::Node::Branch && child.name.size() > 4 && endsWithInsensitive(child.name, ".scn")) {
                const std::string stem = child.name.substr(0, child.name.size() - 4);
                if (!isKnownStyleElementName(stem)) {
                    const std::string encodedName = encodeRootTreePathSegment(child.name);
                    const std::string extraPath = s.styleSessionPath + "::" + encodedName;
                    const auto it = s.nodes.find(extraPath);
                    const std::string hash = (it != s.nodes.end()) ? it->second.sha256 : std::string();
                    s.extraScenes[encodedName] = {extraPath, hash};
                }
            }
        }
    }

    for (const auto& m : kElementMappings) {
        ElementSnapshot snap;
        const std::string sceneFileName = std::string(m.name) + ".scn";
        const auto linkIt = sessionLinks.find(sceneFileName);
        if (linkIt != sessionLinks.end()) {
            snap.sessionLinked = true;
            snap.sessionRole = linkIt->second.first;
            snap.sessionSceneNum = linkIt->second.second;
        }

        const roottree::Node* sceneNode = (styleSession != nullptr) ? findChildByName(*styleSession, sceneFileName) : nullptr;
        if (sceneNode != nullptr && sceneNode->kind == roottree::Node::Branch) {
            snap.present = true;
            const std::string scenePath = s.styleSessionPath + "::" + sceneFileName;
            const auto descIt = s.parsedXmls.find(scenePath + "::SceneDescription.xml");
            if (descIt != s.parsedXmls.end()) {
                for (const auto& child : descIt->second.children) {
                    if (child.name == "RESOURCE") {
                        const auto* nameAttr = stgxml::attr(child, "name");
                        const auto* trackAttr = stgxml::attr(child, "track");
                        const auto* typeAttr = stgxml::attr(child, "type");
                        const std::string link =
                            (trackAttr ? *trackAttr : "?") + ":" +
                            (nameAttr ? *nameAttr : "?") + ":" +
                            (typeAttr ? *typeAttr : "?");
                        snap.clipLinks.push_back(link);
                    } else if (child.name == "PARAMS") {
                        for (const auto& p : child.children) {
                            if (p.name == "TimeSignature") {
                                unsigned num = 0;
                                unsigned denPow = 0;
                                unsigned sub = 0;
                                if (stgxml::number(p, "numerator", num) &&
                                    stgxml::number(p, "denominator", denPow) && denPow <= 7) {
                                    snap.meter = std::to_string(num) + "/" + std::to_string(1u << denPow);
                                }
                                if (stgxml::number(p, "beatsubdivisions", sub)) {
                                    snap.beatSubdivisions = static_cast<int>(sub);
                                }
                            }
                        }
                    }
                }
            }
            std::sort(snap.clipLinks.begin(), snap.clipLinks.end());

            size_t pdcBranches = 0;
            for (const auto& c : sceneNode->children) {
                if (c.kind == roottree::Node::Branch && endsWithInsensitive(c.name, ".pdc")) {
                    ++pdcBranches;
                }
            }
            snap.trackCount = !snap.clipLinks.empty() ? snap.clipLinks.size() : pdcBranches;
        }
        s.elements.emplace(m.name, std::move(snap));
    }

    // Dimension 5: CV discovery (includes SMF track k>=1 observations; excludes chord_table_ref
    // and empty placeholder tracks from recorded cvCount so referenced CVs stay distinct from recorded CVs).
    s.cvObservations = discoverCvTopology(s.nodes, s.parsedXmls, s.midiLeaves, s.elements);
    std::map<std::string, std::set<int>> cvIndicesByElem;
    for (const auto& cv : s.cvObservations) {
        if (!cv.isReferenceOnly && !cv.emptyPlaceholder) {
            cvIndicesByElem[cv.elementName].insert(cv.cvIndex);
        }
    }
    for (auto& [elemName, snap] : s.elements) {
        const auto it = cvIndicesByElem.find(elemName);
        snap.cvCount = (it != cvIndicesByElem.end()) ? it->second.size() : 0u;
    }

    return s;
}

// ── JSON & Markdown formatting helpers (strictly classic locale + bijective-percent-v1) ──

// Defensive UTF-8 sanitizer for already-encoded trusted structured paths/identifiers:
// passes valid UTF-8 and existing %XX escapes verbatim without double-escaping '%',
// encoding any stray invalid UTF-8 byte 0xBB as "%BB".
std::string sanitizeTrustedUtf8(const std::string& s) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80u) {
            out += static_cast<char>(c);
            ++i;
            continue;
        }
        const size_t seqLen = validUtf8SeqLen(s, i);
        if (seqLen > 0) {
            out.append(s, i, seqLen);
            i += seqLen;
        } else {
            out += '%';
            out += kHex[(c >> 4) & 0x0Fu];
            out += kHex[c & 0x0Fu];
            ++i;
        }
    }
    return out;
}

// Strict RFC 8259 JSON string serializer over already-valid UTF-8 input.
std::string jsonEscapeValidUtf8(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 2);
    out += '"';
    for (size_t i = 0; i < s.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        switch (c) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\b':
                out += "\\b";
                break;
            case '\f':
                out += "\\f";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (c < 0x20u) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
                break;
        }
    }
    out += '"';
    return out;
}

// Trusted structured paths/identifiers: already %XX-escaped per segment, NEVER host-path redacted.
std::string jsonEscapeTrusted(const std::string& raw) {
    return jsonEscapeValidUtf8(sanitizeTrustedUtf8(raw));
}

// Untrusted evidence values/diagnostics/labels: sensitive OS leak redaction followed by
// bijective-percent-v1 (% -> %25, / -> %2F, \ -> %5C, invalid UTF-8 byte 0xBB -> %BB).
std::string jsonEscapeUntrusted(const std::string& raw) {
    return jsonEscapeValidUtf8(encodeEvidenceValueBijective(redactLocalPaths(raw)));
}

std::string mdSafeTrusted(const std::string& raw) {
    return sanitizeTrustedUtf8(raw);
}

std::string mdSafeUntrusted(const std::string& raw) {
    return encodeEvidenceValueBijective(redactLocalPaths(raw));
}

std::string escapeMarkdownCellValidUtf8(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '|') {
            out += "\\|";
        } else if (c == '\n' || c == '\r') {
            out += ' ';
        } else {
            out += c;
        }
    }
    return out;
}

std::string mdEscapeTrustedCell(const std::string& raw) {
    return escapeMarkdownCellValidUtf8(sanitizeTrustedUtf8(raw));
}

std::string mdEscapeUntrustedCell(const std::string& raw) {
    return escapeMarkdownCellValidUtf8(encodeEvidenceValueBijective(redactLocalPaths(raw)));
}

std::string formatDoubleClassic(double v, int precision = 3) {
    std::ostringstream os;
    os.imbue(std::locale::classic());
    os << std::fixed << std::setprecision(precision) << v;
    return os.str();
}

void writeJsonTrustedStringArray(std::ostringstream& os, const std::vector<std::string>& items) {
    os << "[";
    for (size_t i = 0; i < items.size(); ++i) {
        if (i > 0) {
            os << ", ";
        }
        os << jsonEscapeTrusted(items[i]);
    }
    os << "]";
}

void writeJsonUntrustedStringArray(std::ostringstream& os, const std::vector<std::string>& items) {
    os << "[";
    for (size_t i = 0; i < items.size(); ++i) {
        if (i > 0) {
            os << ", ";
        }
        os << jsonEscapeUntrusted(items[i]);
    }
    os << "]";
}

void writeJsonIntArray(std::ostringstream& os, const std::vector<int>& items) {
    os << "[";
    for (size_t i = 0; i < items.size(); ++i) {
        if (i > 0) {
            os << ", ";
        }
        os << items[i];
    }
    os << "]";
}

void writeJsonU64Array(std::ostringstream& os, const std::vector<uint64_t>& items) {
    os << "[";
    for (size_t i = 0; i < items.size(); ++i) {
        if (i > 0) {
            os << ", ";
        }
        os << items[i];
    }
    os << "]";
}

void writeJsonSizeArray(std::ostringstream& os, const std::vector<size_t>& items) {
    os << "[";
    for (size_t i = 0; i < items.size(); ++i) {
        if (i > 0) {
            os << ", ";
        }
        os << items[i];
    }
    os << "]";
}

void writeJsonValidationSide(std::ostringstream& os, const SingleStgValidationReport& v, const char* ind) {
    os << "{\n"
       << ind << "  \"rootTreeParseOk\": " << (v.rootTreeParseOk ? "true" : "false") << ",\n"
       << ind << "  \"rootTreeParseError\": " << jsonEscapeUntrusted(v.rootTreeParseError) << ",\n"
       << ind << "  \"rootTreeReserializeOk\": " << (v.rootTreeReserializeOk ? "true" : "false") << ",\n"
       << ind << "  \"rootTreeReserializeError\": " << jsonEscapeUntrusted(v.rootTreeReserializeError) << ",\n"
       << ind << "  \"roundTripByteExact\": " << (v.roundTripByteExact ? "true" : "false") << ",\n"
       << ind << "  \"validateStgOk\": " << (v.validateStgOk ? "true" : "false") << ",\n"
       << ind << "  \"validationCode\": " << jsonEscapeTrusted(v.validationCodeName) << ",\n"
       << ind << "  \"validationError\": " << jsonEscapeUntrusted(v.validationError) << "\n"
       << ind << "}";
}

void writeJsonElementSnap(std::ostringstream& os, const ElementSnapshot& e, const char* ind) {
    os << "{\n"
       << ind << "  \"present\": " << (e.present ? "true" : "false") << ",\n"
       << ind << "  \"sessionLinked\": " << (e.sessionLinked ? "true" : "false") << ",\n"
       << ind << "  \"sessionRole\": " << e.sessionRole << ",\n"
       << ind << "  \"sessionSceneNum\": " << e.sessionSceneNum << ",\n"
       << ind << "  \"meter\": " << jsonEscapeUntrusted(e.meter) << ",\n"
       << ind << "  \"beatSubdivisions\": " << e.beatSubdivisions << ",\n"
       << ind << "  \"trackCount\": " << e.trackCount << ",\n"
       << ind << "  \"cvCount\": " << e.cvCount << ",\n"
       << ind << "  \"clipLinks\": ";
    writeJsonUntrustedStringArray(os, e.clipLinks);
    os << "\n" << ind << "}";
}

void writeJsonTimingSnap(std::ostringstream& os, const MidiTimingSnapshot& t, const char* ind) {
    os << "{\n"
       << ind << "  \"present\": " << (t.present ? "true" : "false") << ",\n"
       << ind << "  \"parseOk\": " << (t.parseOk ? "true" : "false") << ",\n"
       << ind << "  \"parseError\": " << jsonEscapeUntrusted(t.parseError) << ",\n"
       << ind << "  \"format\": " << t.format << ",\n"
       << ind << "  \"trackCount\": " << t.trackCount << ",\n"
       << ind << "  \"ppqn\": " << t.ppqn << ",\n"
       << ind << "  \"isSmpteDivision\": " << (t.isSmpteDivision ? "true" : "false") << ",\n"
       << ind << "  \"timeSignatures\": [";
    for (size_t i = 0; i < t.timeSignatures.size(); ++i) {
        const auto& ts = t.timeSignatures[i];
        if (i > 0) {
            os << ", ";
        }
        os << "{\"trackIdx\": " << ts.trackIdx
           << ", \"absTick\": " << ts.absTick
           << ", \"numerator\": " << ts.numerator
           << ", \"denominator\": " << ts.denominator
           << ", \"clocksPerClick\": " << ts.clocksPerClick
           << ", \"thirtySecondsPerQuarter\": " << ts.thirtySecondsPerQuarter << "}";
    }
    os << "],\n" << ind << "  \"tempos\": [";
    for (size_t i = 0; i < t.tempos.size(); ++i) {
        const auto& tp = t.tempos[i];
        if (i > 0) {
            os << ", ";
        }
        os << "{\"trackIdx\": " << tp.trackIdx
           << ", \"absTick\": " << tp.absTick
           << ", \"microsecondsPerQuarter\": " << tp.microsecondsPerQuarter
           << ", \"bpm\": " << formatDoubleClassic(tp.bpm, 3) << "}";
    }
    os << "],\n" << ind << "  \"trackSpans\": [";
    for (size_t i = 0; i < t.trackSpans.size(); ++i) {
        const auto& sp = t.trackSpans[i];
        if (i > 0) {
            os << ", ";
        }
        os << "{\"trackIdx\": " << sp.trackIdx
           << ", \"hasChannelEvents\": " << (sp.hasChannelEvents ? "true" : "false")
           << ", \"minChannelTick\": " << sp.minChannelTick
           << ", \"maxChannelTick\": " << sp.maxChannelTick
           << ", \"minAnyTick\": " << sp.minAnyTick
           << ", \"maxAnyTick\": " << sp.maxAnyTick
           << ", \"endOfTrackTick\": " << sp.endOfTrackTick
           << ", \"eventCount\": " << sp.eventCount << "}";
    }
    os << "]\n" << ind << "}";
}

} // namespace

// Fail-closed validator for caller-supplied engineering hypotheses.
// Rejects ANY path separator ('/' or '\\'), tilde home prefix ("~/"), "file:" URI,
// or standalone Windows drive prefix ([A-Za-z]:) without echoing the rejected text.
bool validateEngineeringHypothesis(const std::string& hypothesis, std::string& outError) {
    outError.clear();
    const size_t n = hypothesis.size();
    for (size_t i = 0; i < n; ++i) {
        const char c = hypothesis[i];
        if (c == '/' || c == '\\') {
            outError = "Hypothesis rejected (fail-closed): contains disallowed path separator ('/' or '\\'); "
                       "use '::' for structured container/XML paths";
            return false;
        }
        if (startsWithCaseInsensitive(hypothesis, i, "file:")) {
            outError = "Hypothesis rejected (fail-closed): contains disallowed file: URI";
            return false;
        }
        // Standalone Windows drive prefix [A-Za-z]:<non-ws-non-colon> (e.g. C:secret.stg;
        // C:\... and C:/... are already rejected above, while ordinary label colons like
        // "A: the chord table changed" or "Key A: minor" are followed by whitespace and allowed).
        if (i + 2 < n &&
            std::isalpha(static_cast<unsigned char>(c)) != 0 &&
            hypothesis[i + 1] == ':' &&
            (i == 0 || std::isalnum(static_cast<unsigned char>(hypothesis[i - 1])) == 0) &&
            hypothesis[i + 2] != ':' &&
            std::isspace(static_cast<unsigned char>(hypothesis[i + 2])) == 0) {
            outError = "Hypothesis rejected (fail-closed): contains disallowed Windows drive prefix";
            return false;
        }
    }
    return true;
}

// Bijective reversible UTF-8-safe evidence encoder ("bijective-percent-v1"):
// - Valid UTF-8 sequences pass through verbatim EXCEPT '%' -> "%25", '/' -> "%2F", '\\' -> "%5C".
// - Any invalid UTF-8 byte 0xBB encodes as "%BB" (2 uppercase hex digits).
// Reversible decode rule: replace every %HH (2 uppercase hex digits) with byte 0xHH.
std::string encodeEvidenceValueBijective(const std::string& input) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    out.reserve(input.size());
    for (size_t i = 0; i < input.size();) {
        const unsigned char c = static_cast<unsigned char>(input[i]);
        if (c == '%') {
            out += "%25";
            ++i;
            continue;
        }
        if (c == '/') {
            out += "%2F";
            ++i;
            continue;
        }
        if (c == '\\') {
            out += "%5C";
            ++i;
            continue;
        }
        if (c < 0x80u) {
            out += static_cast<char>(c);
            ++i;
            continue;
        }
        const size_t seqLen = validUtf8SeqLen(input, i);
        if (seqLen > 0) {
            out.append(input, i, seqLen);
            i += seqLen;
        } else {
            out += '%';
            out += kHex[(c >> 4) & 0x0Fu];
            out += kHex[c & 0x0Fu];
            ++i;
        }
    }
    return out;
}

// Non-heuristic sensitive OS leak redactor for UNTRUSTED evidence strings only.
// Replaces ONLY indisputable sensitive OS user/temp/URI/Windows-drive/UNC leaks with
// deterministic hash-tagged placeholders "[REDACTED_SENSITIVE_PATH:sha256=<first16hex>]"
// so private usernames/host directories are never exposed even in encoded form, while
// ordinary slash-separated evidence (C/G/B, 1/2/3ms, 4/4, /secret, /srv) is preserved
// intact here for lossless bijective-percent-v1 encoding during serialization.
std::string redactLocalPaths(const std::string& input) {
    static const char* kSensitiveSingleSegRoots[] = {
        "users", "tmp", "home"
    };
    struct SensitiveTwoSegRoot {
        const char* first;
        const char* second;
    };
    static const SensitiveTwoSegRoot kSensitiveTwoSegRoots[] = {
        {"private", "tmp"},
        {"private", "var"},
        {"var", "folders"},
        {"var", "tmp"}
    };

    auto matchSensitiveRoot = [&](size_t slashPos, size_t& outAfterTrailingSlash) -> bool {
        const size_t p1 = slashPos + 1;
        for (const auto& pair : kSensitiveTwoSegRoots) {
            const size_t l1 = std::strlen(pair.first);
            const size_t l2 = std::strlen(pair.second);
            if (p1 + l1 + 1 + l2 < input.size() &&
                startsWithCaseInsensitive(input, p1, pair.first) &&
                input[p1 + l1] == '/' &&
                startsWithCaseInsensitive(input, p1 + l1 + 1, pair.second) &&
                input[p1 + l1 + 1 + l2] == '/') {
                outAfterTrailingSlash = p1 + l1 + 1 + l2 + 1;
                return true;
            }
        }
        for (const char* seg : kSensitiveSingleSegRoots) {
            const size_t len = std::strlen(seg);
            if (p1 + len < input.size() &&
                startsWithCaseInsensitive(input, p1, seg) &&
                input[p1 + len] == '/') {
                outAfterTrailingSlash = p1 + len + 1;
                return true;
            }
        }
        return false;
    };

    std::string out;
    out.reserve(input.size());
    const size_t n = input.size();
    for (size_t i = 0; i < n;) {
        bool matchedSensitive = false;
        size_t end = i;

        // 1. file:// URI (unconditional, even bare "file://")
        if (startsWithCaseInsensitive(input, i, "file://")) {
            matchedSensitive = true;
            end = i + 7;
            while (end < n && !isPathStopDelimiter(input[end])) {
                ++end;
            }
        }
        // 2. Windows drive prefix ([A-Za-z]:\ or [A-Za-z]:/) regardless of preceding char
        else if (i + 2 < n &&
                 std::isalpha(static_cast<unsigned char>(input[i])) != 0 &&
                 input[i + 1] == ':' &&
                 (input[i + 2] == '\\' ||
                  (input[i + 2] == '/' &&
                   !(i + 3 < n && input[i + 3] == '/' &&
                     i > 0 && std::isalpha(static_cast<unsigned char>(input[i - 1])) != 0)))) {
            matchedSensitive = true;
            end = i + 3;
            while (end < n && !isPathStopDelimiter(input[end])) {
                ++end;
            }
        }
        // 3. Windows UNC path (\\<server>\<share>...)
        else if (i + 2 < n && input[i] == '\\' && input[i + 1] == '\\') {
            size_t p = i + 2;
            while (p < n && input[p] != '\\' && !isPathStopDelimiter(input[p])) {
                ++p;
            }
            if (p > i + 2 && p < n && input[p] == '\\') {
                size_t q = p + 1;
                while (q < n && input[q] != '\\' && !isPathStopDelimiter(input[q])) {
                    ++q;
                }
                if (q > p + 1) {
                    matchedSensitive = true;
                    end = q;
                    while (end < n && !isPathStopDelimiter(input[end])) {
                        ++end;
                    }
                }
            }
        }
        // 4. Home-relative tilde prefix (~/, even bare "~/")
        else if (i + 1 < n && input[i] == '~' && input[i + 1] == '/') {
            matchedSensitive = true;
            end = i + 2;
            while (end < n && !isPathStopDelimiter(input[end])) {
                ++end;
            }
        }
        // 5. Indisputable sensitive POSIX OS roots (unconditional, even bare with no 2nd segment)
        else if (input[i] == '/') {
            size_t afterSlash = i;
            if (matchSensitiveRoot(i, afterSlash)) {
                matchedSensitive = true;
                end = afterSlash;
                while (end < n && !isPathStopDelimiter(input[end])) {
                    ++end;
                }
            }
        }

        if (matchedSensitive) {
            const std::string digest = sha256Hex(input.data() + i, end - i).substr(0, 16);
            out += "[REDACTED_SENSITIVE_PATH:sha256=" + digest + "]";
            i = end;
        } else {
            out += input[i++];
        }
    }
    return out;
}

std::string sanitizeReportLabel(const std::string& raw, const std::string& fallback) {
    std::string cleaned;
    cleaned.reserve(raw.size());
    for (unsigned char c : raw) {
        if (c >= 0x20u && c != 0x7Fu) {
            cleaned += static_cast<char>(c);
        }
    }
    cleaned = trimAsciiWs(cleaned);
    while (!cleaned.empty() && (cleaned.back() == '/' || cleaned.back() == '\\')) {
        cleaned.pop_back();
    }
    if (cleaned.empty()) {
        return fallback;
    }
    const size_t sep = cleaned.find_last_of("/\\");
    if (sep != std::string::npos) {
        cleaned = cleaned.substr(sep + 1);
    }
    cleaned = trimAsciiWs(redactLocalPaths(cleaned));
    if (cleaned.empty() || cleaned == "." || cleaned == ".." ||
        cleaned.rfind("[REDACTED_SENSITIVE_PATH:", 0) == 0) {
        return fallback;
    }
    return cleaned;
}

const char* stgValidationCodeName(StgValidationCode code) noexcept {
    switch (code) {
        case StgValidationCode::Ok:
            return "Ok";
        case StgValidationCode::DisguisedMidiRejected:
            return "DisguisedMidiRejected";
        case StgValidationCode::MalformedRootTree:
            return "MalformedRootTree";
        case StgValidationCode::InvalidStructure:
            return "InvalidStructure";
        case StgValidationCode::InvalidMidi:
            return "InvalidMidi";
        case StgValidationCode::UserBankRejected:
            return "UserBankRejected";
        case StgValidationCode::OpaqueLeafChanged:
            return "OpaqueLeafChanged";
    }
    return "Unknown";
}

StgDiffReport diffStgBytes(
    const std::string& baselineBytes,
    const std::string& variantBytes,
    const StgDiffOptions& opts) {
    StgDiffReport report;
    report.schemaVersion = kStgDiffSchemaVersion;
    report.evidenceValueEncoding = kStgDiffEvidenceEncoding;
    report.epistemicLabel = kStgDiffEpistemicLabel;
    report.hardwareVerified = kStgDiffHardwareVerified;
    report.l3Status = kStgDiffL3Status;
    report.nativeSoundWriteHoldActive = kStgDiffNativeSoundWriteHoldActive;

    report.pairLabel = sanitizeReportLabel(opts.pairLabel, "unnamed-pair");
    report.changedProperty = redactLocalPaths(trimAsciiWs(opts.changedProperty));
    report.baselineLabel = sanitizeReportLabel(opts.baselineLabel, "baseline.stg");
    report.variantLabel = sanitizeReportLabel(opts.variantLabel, "variant.stg");

    // Preserve explicit caller-supplied hypotheses ONLY after fail-closed path validation; never auto-generate any.
    for (const auto& h : opts.engineeringHypotheses) {
        const std::string trimmed = trimAsciiWs(h);
        if (trimmed.empty()) {
            continue;
        }
        std::string hypErr;
        if (!validateEngineeringHypothesis(trimmed, hypErr)) {
            report.hypothesisValidationOk = false;
            report.hypothesisValidationError = hypErr;
            report.engineeringHypotheses.clear();
            break;
        }
        report.engineeringHypotheses.push_back(trimmed);
    }

    report.rootTreeDiff.baselineByteSize = baselineBytes.size();
    report.rootTreeDiff.variantByteSize = variantBytes.size();
    report.rootTreeDiff.baselineSha256 = sha256Hex(baselineBytes);
    report.rootTreeDiff.variantSha256 = sha256Hex(variantBytes);
    report.summary.identicalBytes = (baselineBytes == variantBytes);

    HygieneCollector hygieneCollector;
    const SideAnalysis base = analyzeOneSide(baselineBytes, "baseline", hygieneCollector);
    const SideAnalysis var = analyzeOneSide(variantBytes, "variant", hygieneCollector);

    // Dimension 9: Validation & Round-Trip
    report.validation.baseline = base.validation;
    report.validation.variant = var.validation;

    // Hygiene summary (O(N) deduplicated, capped storage + exact total count)
    report.hygiene.violations = std::move(hygieneCollector.stored);
    std::sort(report.hygiene.violations.begin(), report.hygiene.violations.end(),
              [](const HygieneViolation& a, const HygieneViolation& b) {
                  return std::tie(a.side, a.category, a.path, a.detail) <
                         std::tie(b.side, b.category, b.path, b.detail);
              });
    report.hygiene.totalViolationCount = hygieneCollector.totalCount;
    report.hygiene.violationsTruncated = hygieneCollector.truncated;
    report.hygiene.clean = (report.hygiene.totalViolationCount == 0 && report.hygiene.violations.empty());

    // Dimension 1: RootTree structural diff
    report.rootTreeDiff.baselineNodeCount = base.nodes.size();
    report.rootTreeDiff.variantNodeCount = var.nodes.size();
    {
        std::set<std::string> allPaths;
        for (const auto& [p, _] : base.nodes) {
            allPaths.insert(p);
        }
        for (const auto& [p, _] : var.nodes) {
            allPaths.insert(p);
        }
        for (const auto& p : allPaths) {
            const auto bi = base.nodes.find(p);
            const auto vi = var.nodes.find(p);
            if (bi == base.nodes.end()) {
                const auto& vn = vi->second;
                report.rootTreeDiff.deltas.push_back({
                    p, "added", "", nodeKindName(vn.kind), -1, vn.siblingIndex,
                    0, vn.byteSize, "", vn.sha256
                });
            } else if (vi == var.nodes.end()) {
                const auto& bn = bi->second;
                report.rootTreeDiff.deltas.push_back({
                    p, "removed", nodeKindName(bn.kind), "", bn.siblingIndex, -1,
                    bn.byteSize, 0, bn.sha256, ""
                });
            } else {
                const auto& bn = bi->second;
                const auto& vn = vi->second;
                if (bn.kind != vn.kind) {
                    report.rootTreeDiff.deltas.push_back({
                        p, "kind_changed", nodeKindName(bn.kind), nodeKindName(vn.kind),
                        bn.siblingIndex, vn.siblingIndex, bn.byteSize, vn.byteSize, bn.sha256, vn.sha256
                    });
                } else {
                    const bool bytesDiff = (bn.sha256 != vn.sha256) || (bn.byteSize != vn.byteSize);
                    const bool orderDiff = (bn.siblingIndex != vn.siblingIndex);
                    if (bytesDiff && orderDiff) {
                        report.rootTreeDiff.deltas.push_back({
                            p, "bytes_and_order_changed", nodeKindName(bn.kind), nodeKindName(vn.kind),
                            bn.siblingIndex, vn.siblingIndex, bn.byteSize, vn.byteSize, bn.sha256, vn.sha256
                        });
                    } else if (bytesDiff) {
                        report.rootTreeDiff.deltas.push_back({
                            p, "bytes_changed", nodeKindName(bn.kind), nodeKindName(vn.kind),
                            bn.siblingIndex, vn.siblingIndex, bn.byteSize, vn.byteSize, bn.sha256, vn.sha256
                        });
                    } else if (orderDiff) {
                        report.rootTreeDiff.deltas.push_back({
                            p, "reordered", nodeKindName(bn.kind), nodeKindName(vn.kind),
                            bn.siblingIndex, vn.siblingIndex, bn.byteSize, vn.byteSize, bn.sha256, vn.sha256
                        });
                    }
                }
            }
        }
    }

    // Dimension 2: Semantic XML diff + honest opaque binary reporting
    report.xmlDiff.parsedBaselineLeafCount = base.parsedXmls.size();
    report.xmlDiff.parsedVariantLeafCount = var.parsedXmls.size();
    for (const auto& [p, reason] : base.unparseableXmlReasons) {
        report.xmlDiff.unparseableXmlLeaves.push_back({"baseline", p, reason});
    }
    for (const auto& [p, reason] : var.unparseableXmlReasons) {
        report.xmlDiff.unparseableXmlLeaves.push_back({"variant", p, reason});
    }
    {
        std::set<std::string> allLeafPaths;
        for (const auto& [p, info] : base.nodes) {
            if (info.kind == roottree::Node::Leaf) {
                allLeafPaths.insert(p);
            }
        }
        for (const auto& [p, info] : var.nodes) {
            if (info.kind == roottree::Node::Leaf) {
                allLeafPaths.insert(p);
            }
        }
        for (const auto& p : allLeafPaths) {
            if (base.midiLeaves.count(p) > 0 || var.midiLeaves.count(p) > 0) {
                continue;
            }
            const auto bNodeIt = base.nodes.find(p);
            const auto vNodeIt = var.nodes.find(p);
            const auto bXmlIt = base.parsedXmls.find(p);
            const auto vXmlIt = var.parsedXmls.find(p);
            const bool hasBXml = (bXmlIt != base.parsedXmls.end());
            const bool hasVXml = (vXmlIt != var.parsedXmls.end());
            const bool hasBLeaf = (bNodeIt != base.nodes.end() && bNodeIt->second.kind == roottree::Node::Leaf);
            const bool hasVLeaf = (vNodeIt != var.nodes.end() && vNodeIt->second.kind == roottree::Node::Leaf);

            if (hasBXml && hasVXml) {
                if (bXmlIt->second.name != vXmlIt->second.name) {
                    emitWholeXmlSubtree(p, encodeRootTreePathSegment(bXmlIt->second.name), bXmlIt->second, false, report.xmlDiff.changes);
                    emitWholeXmlSubtree(p, encodeRootTreePathSegment(vXmlIt->second.name), vXmlIt->second, true, report.xmlDiff.changes);
                } else {
                    diffXmlElements(p, encodeRootTreePathSegment(bXmlIt->second.name), bXmlIt->second, vXmlIt->second, report.xmlDiff.changes);
                }
            } else if (hasBXml && !hasVLeaf) {
                emitWholeXmlSubtree(p, encodeRootTreePathSegment(bXmlIt->second.name), bXmlIt->second, false, report.xmlDiff.changes);
            } else if (hasVXml && !hasBLeaf) {
                emitWholeXmlSubtree(p, encodeRootTreePathSegment(vXmlIt->second.name), vXmlIt->second, true, report.xmlDiff.changes);
            } else {
                const bool unparseable =
                    base.unparseableXmlReasons.count(p) > 0 || var.unparseableXmlReasons.count(p) > 0;
                const std::string reason = unparseable
                    ? "unparseable XML leaf treated as opaque binary"
                    : "non-XML opaque binary leaf";
                if (!hasBLeaf && hasVLeaf) {
                    report.xmlDiff.opaqueBinaryDiffs.push_back({
                        p, "added", reason, 0, vNodeIt->second.byteSize, "", vNodeIt->second.sha256
                    });
                } else if (hasBLeaf && !hasVLeaf) {
                    report.xmlDiff.opaqueBinaryDiffs.push_back({
                        p, "removed", reason, bNodeIt->second.byteSize, 0, bNodeIt->second.sha256, ""
                    });
                } else if (hasBLeaf && hasVLeaf &&
                           (bNodeIt->second.sha256 != vNodeIt->second.sha256 ||
                            bNodeIt->second.byteSize != vNodeIt->second.byteSize)) {
                    report.xmlDiff.opaqueBinaryDiffs.push_back({
                        p, "bytes_changed", reason, bNodeIt->second.byteSize, vNodeIt->second.byteSize,
                        bNodeIt->second.sha256, vNodeIt->second.sha256
                    });
                }
            }
        }
    }

    // Dimension 3: Permitted native parameter diff (<PARAMS>)
    {
        auto bi = base.params.begin();
        auto vi = var.params.begin();
        while (bi != base.params.end() || vi != var.params.end()) {
            if (vi == var.params.end() || (bi != base.params.end() && bi->first < vi->first)) {
                const auto& e = bi->second;
                report.parameterDiff.deltas.push_back({
                    e.leafPath, e.elementPath, e.paramName, e.attributeName,
                    e.isTracked, "removed", e.value, ""
                });
                ++bi;
            } else if (bi == base.params.end() || vi->first < bi->first) {
                const auto& e = vi->second;
                report.parameterDiff.deltas.push_back({
                    e.leafPath, e.elementPath, e.paramName, e.attributeName,
                    e.isTracked, "added", "", e.value
                });
                ++vi;
            } else {
                if (bi->second.value != vi->second.value) {
                    const auto& e = vi->second;
                    report.parameterDiff.deltas.push_back({
                        e.leafPath, e.elementPath, e.paramName, e.attributeName,
                        e.isTracked, "changed", bi->second.value, vi->second.value
                    });
                }
                ++bi;
                ++vi;
            }
        }
    }

    // Dimension 4: Element diff (all 15 observed elements + extra scenes)
    report.elementDiff.baselineStyleSessionPath = base.styleSessionPath;
    report.elementDiff.variantStyleSessionPath = var.styleSessionPath;
    for (const auto& m : kElementMappings) {
        ElementSnapshotPair pair;
        pair.name = m.name;
        pair.expectedRole = m.role;
        pair.expectedSceneNum = m.scene;
        const auto bi = base.elements.find(m.name);
        const auto vi = var.elements.find(m.name);
        if (bi != base.elements.end()) {
            pair.baseline = bi->second;
        }
        if (vi != var.elements.end()) {
            pair.variant = vi->second;
        }
        if (pair.baseline.present != pair.variant.present) {
            pair.changedFields.push_back("present");
        }
        if (pair.baseline.sessionLinked != pair.variant.sessionLinked) {
            pair.changedFields.push_back("sessionLinked");
        }
        if (pair.baseline.sessionRole != pair.variant.sessionRole) {
            pair.changedFields.push_back("sessionRole");
        }
        if (pair.baseline.sessionSceneNum != pair.variant.sessionSceneNum) {
            pair.changedFields.push_back("sessionSceneNum");
        }
        if (pair.baseline.meter != pair.variant.meter) {
            pair.changedFields.push_back("meter");
        }
        if (pair.baseline.beatSubdivisions != pair.variant.beatSubdivisions) {
            pair.changedFields.push_back("beatSubdivisions");
        }
        if (pair.baseline.clipLinks != pair.variant.clipLinks) {
            pair.changedFields.push_back("clipLinks");
        }
        if (pair.baseline.trackCount != pair.variant.trackCount) {
            pair.changedFields.push_back("trackCount");
        }
        if (pair.baseline.cvCount != pair.variant.cvCount) {
            pair.changedFields.push_back("cvCount");
        }
        pair.changed = !pair.changedFields.empty();
        if (pair.changed) {
            ++report.elementDiff.changedElementCount;
        }
        report.elementDiff.elements.push_back(std::move(pair));
    }
    {
        std::set<std::string> allExtra;
        for (const auto& [name, _] : base.extraScenes) {
            allExtra.insert(name);
        }
        for (const auto& [name, _] : var.extraScenes) {
            allExtra.insert(name);
        }
        for (const auto& name : allExtra) {
            const auto bi = base.extraScenes.find(name);
            const auto vi = var.extraScenes.find(name);
            if (bi == base.extraScenes.end()) {
                report.elementDiff.extraScenes.push_back({name, "added", "", vi->second.first});
            } else if (vi == var.extraScenes.end()) {
                report.elementDiff.extraScenes.push_back({name, "removed", bi->second.first, ""});
            } else if (bi->second.second != vi->second.second) {
                report.elementDiff.extraScenes.push_back({name, "modified", bi->second.first, vi->second.first});
            }
        }
    }

    // Dimension 5: CV topology diff
    report.cvDiff.baselineObservations = base.cvObservations;
    report.cvDiff.variantObservations = var.cvObservations;
    {
        using CvKey = std::tuple<std::string, int, std::string>;
        std::map<CvKey, const CvNodeObservation*> bMap;
        std::map<CvKey, const CvNodeObservation*> vMap;
        std::map<std::string, std::set<int>> bElemSet;
        std::map<std::string, std::set<int>> vElemSet;
        std::set<std::string> allElems;

        for (const auto& o : base.cvObservations) {
            bMap[{o.elementName, o.cvIndex, o.nodePath}] = &o;
            if (!o.isReferenceOnly && !o.emptyPlaceholder) {
                bElemSet[o.elementName].insert(o.cvIndex);
            }
            allElems.insert(o.elementName);
        }
        for (const auto& o : var.cvObservations) {
            vMap[{o.elementName, o.cvIndex, o.nodePath}] = &o;
            if (!o.isReferenceOnly && !o.emptyPlaceholder) {
                vElemSet[o.elementName].insert(o.cvIndex);
            }
            allElems.insert(o.elementName);
        }

        for (const auto& elem : allElems) {
            ElementCvSummaryDelta es;
            es.elementName = elem;
            for (int idx : bElemSet[elem]) {
                es.baselineCvIndices.push_back(idx);
            }
            for (int idx : vElemSet[elem]) {
                es.variantCvIndices.push_back(idx);
            }
            es.changed = (es.baselineCvIndices != es.variantCvIndices);
            report.cvDiff.perElement.push_back(std::move(es));
        }

        std::set<CvKey> allKeys;
        for (const auto& [k, _] : bMap) {
            allKeys.insert(k);
        }
        for (const auto& [k, _] : vMap) {
            allKeys.insert(k);
        }
        for (const auto& k : allKeys) {
            const auto bi = bMap.find(k);
            const auto vi = vMap.find(k);
            if (bi == bMap.end()) {
                const auto* vo = vi->second;
                report.cvDiff.deltas.push_back({
                    vo->elementName, vo->cvIndex, vo->nodePath, "added",
                    0, vo->byteSize, "", vo->sha256,
                    vo->source, false, vo->emptyPlaceholder, vo->isReferenceOnly
                });
            } else if (vi == vMap.end()) {
                const auto* bo = bi->second;
                report.cvDiff.deltas.push_back({
                    bo->elementName, bo->cvIndex, bo->nodePath, "removed",
                    bo->byteSize, 0, bo->sha256, "",
                    bo->source, bo->emptyPlaceholder, false, bo->isReferenceOnly
                });
            } else if (bi->second->sha256 != vi->second->sha256 ||
                       bi->second->byteSize != vi->second->byteSize ||
                       bi->second->emptyPlaceholder != vi->second->emptyPlaceholder ||
                       bi->second->source != vi->second->source) {
                const auto* bo = bi->second;
                const auto* vo = vi->second;
                report.cvDiff.deltas.push_back({
                    bo->elementName, bo->cvIndex, bo->nodePath, "modified",
                    bo->byteSize, vo->byteSize, bo->sha256, vo->sha256,
                    !vo->source.empty() ? vo->source : bo->source,
                    bo->emptyPlaceholder, vo->emptyPlaceholder,
                    bo->isReferenceOnly || vo->isReferenceOnly
                });
            }
        }
    }

    // Dimensions 6, 7, 8: MIDI leaf Timing, Resource-Reference, and SysEx + Channel Event diffs
    {
        std::set<std::string> allMidiPaths;
        for (const auto& [p, _] : base.midiLeaves) {
            allMidiPaths.insert(p);
        }
        for (const auto& [p, _] : var.midiLeaves) {
            allMidiPaths.insert(p);
        }
        report.timingDiff.inspectedMidiLeafCount = allMidiPaths.size();

        static const ParsedMidiLeaf kEmptyMidi{};

        for (const auto& p : allMidiPaths) {
            const auto bi = base.midiLeaves.find(p);
            const auto vi = var.midiLeaves.find(p);
            const bool hasB = (bi != base.midiLeaves.end());
            const bool hasV = (vi != var.midiLeaves.end());
            const ParsedMidiLeaf& bm = hasB ? bi->second : kEmptyMidi;
            const ParsedMidiLeaf& vm = hasV ? vi->second : kEmptyMidi;

            // Dimension 6: Timing diff
            {
                std::vector<std::string> fields;
                if (!hasB) {
                    fields.push_back("leaf_added");
                } else if (!hasV) {
                    fields.push_back("leaf_removed");
                } else {
                    if (bm.timing.parseOk != vm.timing.parseOk) {
                        fields.push_back("parseOk");
                    }
                    if (bm.timing.format != vm.timing.format) {
                        fields.push_back("format");
                    }
                    if (bm.timing.trackCount != vm.timing.trackCount) {
                        fields.push_back("trackCount");
                    }
                    if (bm.timing.ppqn != vm.timing.ppqn ||
                        bm.timing.isSmpteDivision != vm.timing.isSmpteDivision) {
                        fields.push_back("ppqn");
                    }
                    if (bm.timing.timeSignatures != vm.timing.timeSignatures) {
                        fields.push_back("timeSignatures");
                    }
                    if (bm.timing.tempos != vm.timing.tempos) {
                        fields.push_back("tempos");
                    }
                    if (bm.timing.trackSpans != vm.timing.trackSpans) {
                        fields.push_back("trackSpans");
                    }
                }
                if (!fields.empty()) {
                    const std::string kind = !hasB ? "added" : (!hasV ? "removed" : "changed");
                    report.timingDiff.leafDiffs.push_back({p, kind, bm.timing, vm.timing, std::move(fields)});
                }
            }

            // Dimension 7: Resource-reference diff (capped at kMaxResourceRefDeltas with exact total count)
            {
                auto recordResourceDelta = [&](ResourceSelectDelta d) {
                    ++report.resourceRefDiff.totalDeltaCount;
                    if (report.resourceRefDiff.deltas.size() < kMaxResourceRefDeltas) {
                        report.resourceRefDiff.deltas.push_back(std::move(d));
                    } else {
                        report.resourceRefDiff.deltasTruncated = true;
                    }
                };
                using SelKey = std::tuple<uint8_t, uint32_t, uint64_t, uint8_t>;
                std::map<SelKey, std::vector<const ParsedSelectEvent*>> bSel;
                std::map<SelKey, std::vector<const ParsedSelectEvent*>> vSel;
                std::set<SelKey> keys;
                for (const auto& s : bm.selects) {
                    SelKey k{static_cast<uint8_t>(s.scope), s.trackIdx, s.absTick, s.channel};
                    bSel[k].push_back(&s);
                    keys.insert(k);
                }
                for (const auto& s : vm.selects) {
                    SelKey k{static_cast<uint8_t>(s.scope), s.trackIdx, s.absTick, s.channel};
                    vSel[k].push_back(&s);
                    keys.insert(k);
                }
                for (const auto& k : keys) {
                    const auto& bl = bSel[k];
                    const auto& vl = vSel[k];
                    const size_t maxN = std::max(bl.size(), vl.size());
                    for (size_t i = 0; i < maxN; ++i) {
                        if (i >= bl.size()) {
                            const auto* s = vl[i];
                            recordResourceDelta({
                                p, selectScopeName(s->scope), "added",
                                static_cast<size_t>(s->trackIdx), s->absTick, static_cast<int>(s->channel),
                                -1, -1, -1,
                                static_cast<int>(s->msb), static_cast<int>(s->lsb), static_cast<int>(s->program),
                                false, s->isUserBank
                            });
                        } else if (i >= vl.size()) {
                            const auto* s = bl[i];
                            recordResourceDelta({
                                p, selectScopeName(s->scope), "removed",
                                static_cast<size_t>(s->trackIdx), s->absTick, static_cast<int>(s->channel),
                                static_cast<int>(s->msb), static_cast<int>(s->lsb), static_cast<int>(s->program),
                                -1, -1, -1,
                                s->isUserBank, false
                            });
                        } else {
                            const auto* bs = bl[i];
                            const auto* vs = vl[i];
                            if (bs->msb != vs->msb || bs->lsb != vs->lsb || bs->program != vs->program) {
                                recordResourceDelta({
                                    p, selectScopeName(bs->scope), "changed",
                                    static_cast<size_t>(bs->trackIdx), bs->absTick, static_cast<int>(bs->channel),
                                    static_cast<int>(bs->msb), static_cast<int>(bs->lsb), static_cast<int>(bs->program),
                                    static_cast<int>(vs->msb), static_cast<int>(vs->lsb), static_cast<int>(vs->program),
                                    bs->isUserBank, vs->isUserBank
                                });
                            }
                        }
                    }
                }
            }

            // Dimension 8: MIDI & Korg SysEx diff (metadata + hashes + offsets only; zero raw dumps; P1 #2, #8, #9)
            {
                MidiLeafEventDiff leafDiff;
                leafDiff.leafPath = p;
                leafDiff.parseOkBaseline = hasB && bm.parseOk;
                leafDiff.parseOkVariant = hasV && vm.parseOk;
                if (hasB && !bm.parseOk) {
                    leafDiff.parseError = "baseline: " + bm.parseError;
                }
                if (hasV && !vm.parseOk) {
                    if (!leafDiff.parseError.empty()) {
                        leafDiff.parseError += "; ";
                    }
                    leafDiff.parseError += "variant: " + vm.parseError;
                }

                // SysEx comparison grouped by (trackIdx, absTick)
                using TickKey = std::pair<size_t, uint64_t>;
                std::map<TickKey, std::vector<const ParsedSysexEvent*>> bSys;
                std::map<TickKey, std::vector<const ParsedSysexEvent*>> vSys;
                std::set<TickKey> sysKeys;
                for (const auto& se : bm.sysexEvents) {
                    TickKey k{se.trackIdx, se.absTick};
                    bSys[k].push_back(&se);
                    sysKeys.insert(k);
                }
                for (const auto& se : vm.sysexEvents) {
                    TickKey k{se.trackIdx, se.absTick};
                    vSys[k].push_back(&se);
                    sysKeys.insert(k);
                }
                for (const auto& k : sysKeys) {
                    const auto& bl = bSys[k];
                    const auto& vl = vSys[k];
                    const size_t maxN = std::max(bl.size(), vl.size());
                    for (size_t i = 0; i < maxN; ++i) {
                        if (i >= bl.size()) {
                            const auto* ve = vl[i];
                            SysexEventDelta d;
                            d.leafPath = p;
                            d.changeKind = "added";
                            d.trackIdx = ve->trackIdx;
                            d.absTick = ve->absTick;
                            d.occurrenceAtTick = i;
                            d.korgClass = ve->korgClass;
                            d.manufacturerId = ve->manufacturerId;
                            d.modelOrFormatId = ve->modelOrFormatId;
                            d.subtypeId = ve->subtypeId;
                            d.korgHeader = ve->korgHeader;
                            d.variantKorgHeader = ve->korgHeader;
                            d.changedByteOffsetBase = "F0";
                            d.variantSha256 = sha256Hex(ve->logicalBytes);
                            d.variantByteSize = ve->logicalBytes.size();
                            d.variantPacketCount = ve->packetTicks.size();
                            d.variantPacketTicks = ve->packetTicks;
                            d.variantPacketLengths = ve->packetLengths;
                            leafDiff.sysexDeltas.push_back(std::move(d));
                        } else if (i >= vl.size()) {
                            const auto* be = bl[i];
                            SysexEventDelta d;
                            d.leafPath = p;
                            d.changeKind = "removed";
                            d.trackIdx = be->trackIdx;
                            d.absTick = be->absTick;
                            d.occurrenceAtTick = i;
                            d.korgClass = be->korgClass;
                            d.manufacturerId = be->manufacturerId;
                            d.modelOrFormatId = be->modelOrFormatId;
                            d.subtypeId = be->subtypeId;
                            d.korgHeader = be->korgHeader;
                            d.baselineKorgHeader = be->korgHeader;
                            d.changedByteOffsetBase = "F0";
                            d.baselineSha256 = sha256Hex(be->logicalBytes);
                            d.baselineByteSize = be->logicalBytes.size();
                            d.baselinePacketCount = be->packetTicks.size();
                            d.baselinePacketTicks = be->packetTicks;
                            d.baselinePacketLengths = be->packetLengths;
                            leafDiff.sysexDeltas.push_back(std::move(d));
                        } else if (bl[i]->logicalBytes != vl[i]->logicalBytes ||
                                   bl[i]->packetTicks != vl[i]->packetTicks ||
                                   bl[i]->packetLengths != vl[i]->packetLengths) {
                            const auto* be = bl[i];
                            const auto* ve = vl[i];
                            const bool bytesDiffer = (be->logicalBytes != ve->logicalBytes);
                            SysexEventDelta d;
                            d.leafPath = p;
                            d.changeKind = bytesDiffer ? "modified" : "packetization_changed";
                            d.trackIdx = be->trackIdx;
                            d.absTick = be->absTick;
                            d.occurrenceAtTick = i;
                            d.korgClass = (ve->korgClass != "OTHER_SYSEX") ? ve->korgClass : be->korgClass;
                            d.manufacturerId = (ve->manufacturerId != "unknown") ? ve->manufacturerId : be->manufacturerId;
                            d.modelOrFormatId = !ve->modelOrFormatId.empty() ? ve->modelOrFormatId : be->modelOrFormatId;
                            d.subtypeId = !ve->subtypeId.empty() ? ve->subtypeId : be->subtypeId;
                            d.baselineKorgHeader = be->korgHeader;
                            d.variantKorgHeader = ve->korgHeader;
                            d.korgHeader = !ve->korgHeader.empty() ? ve->korgHeader : be->korgHeader;
                            d.changedByteOffsetBase = "F0";
                            d.baselineSha256 = sha256Hex(be->logicalBytes);
                            d.variantSha256 = sha256Hex(ve->logicalBytes);
                            d.baselineByteSize = be->logicalBytes.size();
                            d.variantByteSize = ve->logicalBytes.size();
                            d.baselinePacketCount = be->packetTicks.size();
                            d.variantPacketCount = ve->packetTicks.size();
                            d.baselinePacketTicks = be->packetTicks;
                            d.variantPacketTicks = ve->packetTicks;
                            d.baselinePacketLengths = be->packetLengths;
                            d.variantPacketLengths = ve->packetLengths;
                            if (bytesDiffer) {
                                const size_t maxBytes = std::max(be->logicalBytes.size(), ve->logicalBytes.size());
                                for (size_t off = 0; off < maxBytes; ++off) {
                                    const int bb = (off < be->logicalBytes.size()) ? static_cast<int>(be->logicalBytes[off]) : -1;
                                    const int vb = (off < ve->logicalBytes.size()) ? static_cast<int>(ve->logicalBytes[off]) : -1;
                                    if (bb != vb) {
                                        ++d.changedByteCount;
                                        if (d.changedByteOffsets.size() < kMaxSysexChangedOffsets) {
                                            d.changedByteOffsets.push_back(off);
                                        } else {
                                            d.changedByteOffsetsTruncated = true;
                                        }
                                    }
                                }
                            }
                            leafDiff.sysexDeltas.push_back(std::move(d));
                        }
                    }
                }

                // Multiset diff of pre-sorted channel events (zero copy, R1) with independent
                // Note-Off / PolyAT / ChPress accounting (P1 #9, F8) and streaming CC/PC pairing (F4).
                const auto& bEv = bm.channelEvents;
                const auto& vEv = vm.channelEvents;

                struct PairGroupKey {
                    bool active = false;
                    uint32_t trackIdx = 0;
                    uint64_t absTick = 0;
                    ChannelEventKind kind = ChannelEventKind::Cc;
                    int channel = 0;
                    int controller = -1;
                    bool matches(uint32_t t, uint64_t tick, ChannelEventKind k, int ch, int ctrl) const noexcept {
                        return active && trackIdx == t && absTick == tick && kind == k && channel == ch && controller == ctrl;
                    }
                };
                PairGroupKey pairGroup;
                std::vector<int> pairRemovedVals;
                std::vector<int> pairAddedVals;

                auto flushPairGroup = [&]() {
                    if (!pairGroup.active) {
                        return;
                    }
                    const size_t nPairs = std::min(pairRemovedVals.size(), pairAddedVals.size());
                    const char* ck = (pairGroup.kind == ChannelEventKind::Cc) ? "cc_changed" : "pc_changed";
                    for (size_t k = 0; k < nPairs; ++k) {
                        if (leafDiff.pairedControllerDeltas.size() < kMaxPairedControllerDeltasPerLeaf) {
                            leafDiff.pairedControllerDeltas.push_back({
                                ck,
                                static_cast<size_t>(pairGroup.trackIdx),
                                pairGroup.absTick,
                                pairGroup.channel,
                                pairGroup.controller,
                                pairRemovedVals[k],
                                pairAddedVals[k]
                            });
                        } else {
                            leafDiff.pairedControllerDeltasTruncated = true;
                        }
                    }
                    pairGroup.active = false;
                    pairRemovedVals.clear();
                    pairAddedVals.clear();
                };

                auto feedPairEvent = [&](const ParsedChannelEvent& ev, bool isAdd) {
                    const ChannelEventKind k = ev.kind();
                    if (k != ChannelEventKind::Cc && k != ChannelEventKind::Pc) {
                        flushPairGroup();
                        return;
                    }
                    const int ctrl = (k == ChannelEventKind::Cc) ? static_cast<int>(ev.data1) : -1;
                    const int val = (k == ChannelEventKind::Cc) ? static_cast<int>(ev.data2) : static_cast<int>(ev.data1);
                    if (!pairGroup.matches(ev.trackIdx, ev.absTick, k, ev.channel(), ctrl)) {
                        flushPairGroup();
                        pairGroup = {true, ev.trackIdx, ev.absTick, k, ev.channel(), ctrl};
                    }
                    if (isAdd) {
                        pairAddedVals.push_back(val);
                    } else {
                        pairRemovedVals.push_back(val);
                    }
                };

                auto recordChDelta = [&](const ParsedChannelEvent& ev, const char* changeKind) {
                    const bool isAdd = (std::strcmp(changeKind, "added") == 0);
                    switch (ev.kind()) {
                        case ChannelEventKind::NoteOn:
                            if (isAdd) { ++leafDiff.notesAdded; } else { ++leafDiff.notesRemoved; }
                            break;
                        case ChannelEventKind::NoteOff:
                            if (isAdd) { ++leafDiff.noteOffsAdded; } else { ++leafDiff.noteOffsRemoved; }
                            break;
                        case ChannelEventKind::PolyAftertouch:
                            if (isAdd) { ++leafDiff.polyAftertouchAdded; } else { ++leafDiff.polyAftertouchRemoved; }
                            break;
                        case ChannelEventKind::Cc:
                            if (isAdd) { ++leafDiff.ccAdded; } else { ++leafDiff.ccRemoved; }
                            break;
                        case ChannelEventKind::Pc:
                            if (isAdd) { ++leafDiff.pcAdded; } else { ++leafDiff.pcRemoved; }
                            break;
                        case ChannelEventKind::ChannelPressure:
                            if (isAdd) { ++leafDiff.channelPressureAdded; } else { ++leafDiff.channelPressureRemoved; }
                            break;
                        case ChannelEventKind::PitchBend:
                            if (isAdd) { ++leafDiff.pitchBendAdded; } else { ++leafDiff.pitchBendRemoved; }
                            break;
                    }
                    feedPairEvent(ev, isAdd);
                    if (leafDiff.channelEventDeltas.size() < kMaxChannelEventDeltasPerLeaf) {
                        leafDiff.channelEventDeltas.push_back({
                            channelEventKindName(ev.kind()),
                            changeKind,
                            static_cast<size_t>(ev.trackIdx),
                            ev.absTick,
                            ev.channel(),
                            static_cast<int>(ev.data1),
                            static_cast<int>(ev.data2)
                        });
                    } else {
                        leafDiff.channelEventDeltasTruncated = true;
                    }
                };

                size_t biIdx = 0;
                size_t viIdx = 0;
                while (biIdx < bEv.size() || viIdx < vEv.size()) {
                    if (viIdx == vEv.size() || (biIdx < bEv.size() && bEv[biIdx].keyTuple() < vEv[viIdx].keyTuple())) {
                        recordChDelta(bEv[biIdx++], "removed");
                    } else if (biIdx == bEv.size() || vEv[viIdx].keyTuple() < bEv[biIdx].keyTuple()) {
                        recordChDelta(vEv[viIdx++], "added");
                    } else {
                        ++biIdx;
                        ++viIdx;
                    }
                }
                flushPairGroup();

                // F8: Structural multiset diff of non-tempo/non-timesig/non-EOT SMF meta events
                // (ZERO raw meta text leakage).
                const auto& bMeta = bm.metaEvents;
                const auto& vMeta = vm.metaEvents;
                auto recordMetaDelta = [&](const ParsedMetaEvent& ev, const char* changeKind) {
                    const bool isAdd = (std::strcmp(changeKind, "added") == 0);
                    if (isAdd) {
                        ++leafDiff.metaEventsAdded;
                    } else {
                        ++leafDiff.metaEventsRemoved;
                    }
                    if (leafDiff.metaEventDeltas.size() < kMaxMetaEventDeltasPerLeaf) {
                        leafDiff.metaEventDeltas.push_back({
                            changeKind,
                            static_cast<size_t>(ev.trackIdx),
                            ev.absTick,
                            ev.metaType,
                            formatHexByte(ev.metaType),
                            static_cast<size_t>(ev.payloadLength),
                            std::string(ev.sha256Prefix.data(), ev.sha256Prefix.size())
                        });
                    } else {
                        leafDiff.metaEventDeltasTruncated = true;
                    }
                };
                size_t bmIdx = 0;
                size_t vmIdx = 0;
                while (bmIdx < bMeta.size() || vmIdx < vMeta.size()) {
                    if (vmIdx == vMeta.size() || (bmIdx < bMeta.size() && bMeta[bmIdx].keyTuple() < vMeta[vmIdx].keyTuple())) {
                        recordMetaDelta(bMeta[bmIdx++], "removed");
                    } else if (bmIdx == bMeta.size() || vMeta[vmIdx].keyTuple() < bMeta[bmIdx].keyTuple()) {
                        recordMetaDelta(vMeta[vmIdx++], "added");
                    } else {
                        ++bmIdx;
                        ++vmIdx;
                    }
                }

                const size_t chTotal =
                    leafDiff.notesAdded + leafDiff.notesRemoved +
                    leafDiff.noteOffsAdded + leafDiff.noteOffsRemoved +
                    leafDiff.polyAftertouchAdded + leafDiff.polyAftertouchRemoved +
                    leafDiff.ccAdded + leafDiff.ccRemoved +
                    leafDiff.pcAdded + leafDiff.pcRemoved +
                    leafDiff.channelPressureAdded + leafDiff.channelPressureRemoved +
                    leafDiff.pitchBendAdded + leafDiff.pitchBendRemoved;
                const size_t metaTotal = leafDiff.metaEventsAdded + leafDiff.metaEventsRemoved;

                if (!leafDiff.sysexDeltas.empty() || chTotal > 0 || metaTotal > 0 || !leafDiff.parseError.empty()) {
                    report.midiSysexDiff.totalSysexDeltas += leafDiff.sysexDeltas.size();
                    report.midiSysexDiff.totalChannelEventDeltas += chTotal;
                    report.midiSysexDiff.totalMetaEventDeltas += metaTotal;
                    report.midiSysexDiff.leafDiffs.push_back(std::move(leafDiff));
                }
            }
        }
    }

    // Aggregate summary counts
    report.summary.rootTreeDiffCount = report.rootTreeDiff.deltas.size();
    report.summary.xmlDiffCount = report.xmlDiff.changes.size();
    report.summary.opaqueBinaryDiffCount = report.xmlDiff.opaqueBinaryDiffs.size();
    report.summary.parameterDiffCount = report.parameterDiff.deltas.size();
    report.summary.elementDiffCount =
        report.elementDiff.changedElementCount + report.elementDiff.extraScenes.size();
    report.summary.cvDiffCount = report.cvDiff.deltas.size();
    report.summary.timingDiffCount = report.timingDiff.leafDiffs.size();
    report.summary.resourceRefDiffCount = report.resourceRefDiff.totalDeltaCount;
    report.summary.sysexDiffCount = report.midiSysexDiff.totalSysexDeltas;
    report.summary.midiEventDiffCount = report.midiSysexDiff.totalChannelEventDeltas;
    report.summary.metaEventDiffCount = report.midiSysexDiff.totalMetaEventDeltas;
    report.summary.totalDiffCount =
        report.summary.rootTreeDiffCount +
        report.summary.xmlDiffCount +
        report.summary.opaqueBinaryDiffCount +
        report.summary.parameterDiffCount +
        report.summary.elementDiffCount +
        report.summary.cvDiffCount +
        report.summary.timingDiffCount +
        report.summary.resourceRefDiffCount +
        report.summary.sysexDiffCount +
        report.summary.midiEventDiffCount +
        report.summary.metaEventDiffCount;

    return report;
}

std::string formatStgDiffJson(const StgDiffReport& report) {
    std::ostringstream os;
    os.imbue(std::locale::classic());

    os << "{\n";
    os << "  \"schemaVersion\": " << jsonEscapeTrusted(report.schemaVersion) << ",\n";
    os << "  \"evidence_value_encoding\": " << jsonEscapeTrusted(report.evidenceValueEncoding) << ",\n";
    os << "  \"epistemicStatus\": {\n";
    os << "    \"label\": " << jsonEscapeTrusted(report.epistemicLabel) << ",\n";
    os << "    \"hardwareVerified\": " << (report.hardwareVerified ? "true" : "false") << ",\n";
    os << "    \"l3Status\": " << jsonEscapeTrusted(report.l3Status) << ",\n";
    os << "    \"nativeSoundWriteHoldActive\": " << (report.nativeSoundWriteHoldActive ? "true" : "false") << "\n";
    os << "  },\n";
    os << "  \"metadata\": {\n";
    os << "    \"pairLabel\": " << jsonEscapeUntrusted(report.pairLabel) << ",\n";
    os << "    \"changedProperty\": " << jsonEscapeUntrusted(report.changedProperty) << ",\n";
    os << "    \"baselineLabel\": " << jsonEscapeUntrusted(report.baselineLabel) << ",\n";
    os << "    \"variantLabel\": " << jsonEscapeUntrusted(report.variantLabel) << ",\n";
    os << "    \"hypothesisValidationOk\": " << (report.hypothesisValidationOk ? "true" : "false") << ",\n";
    os << "    \"hypothesisValidationError\": " << jsonEscapeUntrusted(report.hypothesisValidationError) << "\n";
    os << "  },\n";

    // Strictly separate CONFIRMED_OBSERVATION payload
    os << "  \"confirmedObservations\": {\n";
    os << "    \"classification\": \"CONFIRMED_OBSERVATION\",\n";
    os << "    \"summary\": {\n";
    os << "      \"identicalBytes\": " << (report.summary.identicalBytes ? "true" : "false") << ",\n";
    os << "      \"totalDiffCount\": " << report.summary.totalDiffCount << ",\n";
    os << "      \"rootTreeDiffCount\": " << report.summary.rootTreeDiffCount << ",\n";
    os << "      \"xmlDiffCount\": " << report.summary.xmlDiffCount << ",\n";
    os << "      \"opaqueBinaryDiffCount\": " << report.summary.opaqueBinaryDiffCount << ",\n";
    os << "      \"parameterDiffCount\": " << report.summary.parameterDiffCount << ",\n";
    os << "      \"elementDiffCount\": " << report.summary.elementDiffCount << ",\n";
    os << "      \"cvDiffCount\": " << report.summary.cvDiffCount << ",\n";
    os << "      \"timingDiffCount\": " << report.summary.timingDiffCount << ",\n";
    os << "      \"resourceRefDiffCount\": " << report.summary.resourceRefDiffCount << ",\n";
    os << "      \"sysexDiffCount\": " << report.summary.sysexDiffCount << ",\n";
    os << "      \"midiEventDiffCount\": " << report.summary.midiEventDiffCount << ",\n";
    os << "      \"metaEventDiffCount\": " << report.summary.metaEventDiffCount << ",\n";
    os << "      \"hygieneClean\": " << (report.hygiene.clean ? "true" : "false") << ",\n";
    os << "      \"hygieneViolationCount\": " << report.hygiene.totalViolationCount << "\n";
    os << "    },\n";

    // Dimension 9: Validation & Round-Trip
    os << "    \"validationAndRoundTrip\": {\n";
    os << "      \"baseline\": ";
    writeJsonValidationSide(os, report.validation.baseline, "      ");
    os << ",\n      \"variant\": ";
    writeJsonValidationSide(os, report.validation.variant, "      ");
    os << "\n    },\n";

    // Hygiene
    os << "    \"hygiene\": {\n";
    os << "      \"nativeSoundWriteHoldActive\": " << (report.hygiene.nativeSoundWriteHoldActive ? "true" : "false") << ",\n";
    os << "      \"clean\": " << (report.hygiene.clean ? "true" : "false") << ",\n";
    os << "      \"totalViolationCount\": " << report.hygiene.totalViolationCount << ",\n";
    os << "      \"violationsTruncated\": " << (report.hygiene.violationsTruncated ? "true" : "false") << ",\n";
    os << "      \"violations\": [";
    for (size_t i = 0; i < report.hygiene.violations.size(); ++i) {
        const auto& v = report.hygiene.violations[i];
        if (i > 0) {
            os << ",";
        }
        os << "\n        {\"side\": " << jsonEscapeTrusted(v.side)
           << ", \"category\": " << jsonEscapeTrusted(v.category)
           << ", \"path\": " << jsonEscapeTrusted(v.path)
           << ", \"detail\": " << jsonEscapeUntrusted(v.detail) << "}";
    }
    if (!report.hygiene.violations.empty()) {
        os << "\n      ";
    }
    os << "]\n    },\n";

    // Dimension 1: RootTree Diff
    os << "    \"rootTreeDiff\": {\n";
    os << "      \"baselineNodeCount\": " << report.rootTreeDiff.baselineNodeCount << ",\n";
    os << "      \"variantNodeCount\": " << report.rootTreeDiff.variantNodeCount << ",\n";
    os << "      \"baselineByteSize\": " << report.rootTreeDiff.baselineByteSize << ",\n";
    os << "      \"variantByteSize\": " << report.rootTreeDiff.variantByteSize << ",\n";
    os << "      \"baselineSha256\": " << jsonEscapeTrusted(report.rootTreeDiff.baselineSha256) << ",\n";
    os << "      \"variantSha256\": " << jsonEscapeTrusted(report.rootTreeDiff.variantSha256) << ",\n";
    os << "      \"deltas\": [";
    for (size_t i = 0; i < report.rootTreeDiff.deltas.size(); ++i) {
        const auto& d = report.rootTreeDiff.deltas[i];
        if (i > 0) {
            os << ",";
        }
        os << "\n        {\"path\": " << jsonEscapeTrusted(d.path)
           << ", \"changeKind\": " << jsonEscapeTrusted(d.changeKind)
           << ", \"baselineKind\": " << jsonEscapeTrusted(d.baselineKind)
           << ", \"variantKind\": " << jsonEscapeTrusted(d.variantKind)
           << ", \"baselineSiblingIndex\": " << d.baselineSiblingIndex
           << ", \"variantSiblingIndex\": " << d.variantSiblingIndex
           << ", \"baselineByteSize\": " << d.baselineByteSize
           << ", \"variantByteSize\": " << d.variantByteSize
           << ", \"baselineSha256\": " << jsonEscapeTrusted(d.baselineSha256)
           << ", \"variantSha256\": " << jsonEscapeTrusted(d.variantSha256) << "}";
    }
    if (!report.rootTreeDiff.deltas.empty()) {
        os << "\n      ";
    }
    os << "]\n    },\n";

    // Dimension 2: Semantic XML Diff
    os << "    \"xmlDiff\": {\n";
    os << "      \"parsedBaselineLeafCount\": " << report.xmlDiff.parsedBaselineLeafCount << ",\n";
    os << "      \"parsedVariantLeafCount\": " << report.xmlDiff.parsedVariantLeafCount << ",\n";
    os << "      \"changes\": [";
    for (size_t i = 0; i < report.xmlDiff.changes.size(); ++i) {
        const auto& c = report.xmlDiff.changes[i];
        if (i > 0) {
            os << ",";
        }
        os << "\n        {\"leafPath\": " << jsonEscapeTrusted(c.leafPath)
           << ", \"elementPath\": " << jsonEscapeTrusted(c.elementPath)
           << ", \"changeKind\": " << jsonEscapeTrusted(c.changeKind)
           << ", \"baselineValue\": " << jsonEscapeUntrusted(c.baselineValue)
           << ", \"variantValue\": " << jsonEscapeUntrusted(c.variantValue) << "}";
    }
    if (!report.xmlDiff.changes.empty()) {
        os << "\n      ";
    }
    os << "],\n      \"unparseableXmlLeaves\": [";
    for (size_t i = 0; i < report.xmlDiff.unparseableXmlLeaves.size(); ++i) {
        const auto& u = report.xmlDiff.unparseableXmlLeaves[i];
        if (i > 0) {
            os << ",";
        }
        os << "\n        {\"side\": " << jsonEscapeTrusted(u.side)
           << ", \"leafPath\": " << jsonEscapeTrusted(u.leafPath)
           << ", \"reason\": " << jsonEscapeUntrusted(u.reason) << "}";
    }
    if (!report.xmlDiff.unparseableXmlLeaves.empty()) {
        os << "\n      ";
    }
    os << "],\n      \"opaqueBinaryDiffs\": [";
    for (size_t i = 0; i < report.xmlDiff.opaqueBinaryDiffs.size(); ++i) {
        const auto& o = report.xmlDiff.opaqueBinaryDiffs[i];
        if (i > 0) {
            os << ",";
        }
        os << "\n        {\"leafPath\": " << jsonEscapeTrusted(o.leafPath)
           << ", \"changeKind\": " << jsonEscapeTrusted(o.changeKind)
           << ", \"reason\": " << jsonEscapeUntrusted(o.reason)
           << ", \"baselineByteSize\": " << o.baselineByteSize
           << ", \"variantByteSize\": " << o.variantByteSize
           << ", \"baselineSha256\": " << jsonEscapeTrusted(o.baselineSha256)
           << ", \"variantSha256\": " << jsonEscapeTrusted(o.variantSha256) << "}";
    }
    if (!report.xmlDiff.opaqueBinaryDiffs.empty()) {
        os << "\n      ";
    }
    os << "]\n    },\n";

    // Dimension 3: Permitted Native Parameter Diff
    os << "    \"parameterDiff\": {\n";
    os << "      \"deltas\": [";
    for (size_t i = 0; i < report.parameterDiff.deltas.size(); ++i) {
        const auto& d = report.parameterDiff.deltas[i];
        if (i > 0) {
            os << ",";
        }
        os << "\n        {\"leafPath\": " << jsonEscapeTrusted(d.leafPath)
           << ", \"elementPath\": " << jsonEscapeTrusted(d.elementPath)
           << ", \"paramName\": " << jsonEscapeTrusted(d.paramName)
           << ", \"attributeName\": " << jsonEscapeTrusted(d.attributeName)
           << ", \"isTrackedNativeParam\": " << (d.isTrackedNativeParam ? "true" : "false")
           << ", \"changeKind\": " << jsonEscapeTrusted(d.changeKind)
           << ", \"baselineValue\": " << jsonEscapeUntrusted(d.baselineValue)
           << ", \"variantValue\": " << jsonEscapeUntrusted(d.variantValue) << "}";
    }
    if (!report.parameterDiff.deltas.empty()) {
        os << "\n      ";
    }
    os << "]\n    },\n";

    // Dimension 4: Element Diff
    os << "    \"elementDiff\": {\n";
    os << "      \"baselineStyleSessionPath\": " << jsonEscapeTrusted(report.elementDiff.baselineStyleSessionPath) << ",\n";
    os << "      \"variantStyleSessionPath\": " << jsonEscapeTrusted(report.elementDiff.variantStyleSessionPath) << ",\n";
    os << "      \"changedElementCount\": " << report.elementDiff.changedElementCount << ",\n";
    os << "      \"elements\": [";
    for (size_t i = 0; i < report.elementDiff.elements.size(); ++i) {
        const auto& el = report.elementDiff.elements[i];
        if (i > 0) {
            os << ",";
        }
        os << "\n        {\n"
           << "          \"name\": " << jsonEscapeTrusted(el.name) << ",\n"
           << "          \"expectedRole\": " << el.expectedRole << ",\n"
           << "          \"expectedSceneNum\": " << el.expectedSceneNum << ",\n"
           << "          \"changed\": " << (el.changed ? "true" : "false") << ",\n"
           << "          \"changedFields\": ";
        writeJsonTrustedStringArray(os, el.changedFields);
        os << ",\n          \"baseline\": ";
        writeJsonElementSnap(os, el.baseline, "          ");
        os << ",\n          \"variant\": ";
        writeJsonElementSnap(os, el.variant, "          ");
        os << "\n        }";
    }
    if (!report.elementDiff.elements.empty()) {
        os << "\n      ";
    }
    os << "],\n      \"extraScenes\": [";
    for (size_t i = 0; i < report.elementDiff.extraScenes.size(); ++i) {
        const auto& ex = report.elementDiff.extraScenes[i];
        if (i > 0) {
            os << ",";
        }
        os << "\n        {\"sceneName\": " << jsonEscapeTrusted(ex.sceneName)
           << ", \"changeKind\": " << jsonEscapeTrusted(ex.changeKind)
           << ", \"baselinePath\": " << jsonEscapeTrusted(ex.baselinePath)
           << ", \"variantPath\": " << jsonEscapeTrusted(ex.variantPath) << "}";
    }
    if (!report.elementDiff.extraScenes.empty()) {
        os << "\n      ";
    }
    os << "]\n    },\n";

    // Dimension 5: CV Diff
    os << "    \"cvDiff\": {\n";
    os << "      \"perElement\": [";
    for (size_t i = 0; i < report.cvDiff.perElement.size(); ++i) {
        const auto& pe = report.cvDiff.perElement[i];
        if (i > 0) {
            os << ",";
        }
        os << "\n        {\"elementName\": " << jsonEscapeTrusted(pe.elementName)
           << ", \"baselineCvIndices\": ";
        writeJsonIntArray(os, pe.baselineCvIndices);
        os << ", \"variantCvIndices\": ";
        writeJsonIntArray(os, pe.variantCvIndices);
        os << ", \"changed\": " << (pe.changed ? "true" : "false") << "}";
    }
    if (!report.cvDiff.perElement.empty()) {
        os << "\n      ";
    }
    os << "],\n      \"deltas\": [";
    for (size_t i = 0; i < report.cvDiff.deltas.size(); ++i) {
        const auto& d = report.cvDiff.deltas[i];
        if (i > 0) {
            os << ",";
        }
        os << "\n        {\"elementName\": " << jsonEscapeTrusted(d.elementName)
           << ", \"cvIndex\": " << d.cvIndex
           << ", \"nodePath\": " << jsonEscapeTrusted(d.nodePath)
           << ", \"changeKind\": " << jsonEscapeTrusted(d.changeKind)
           << ", \"source\": " << jsonEscapeTrusted(d.source)
           << ", \"isReferenceOnly\": " << (d.isReferenceOnly ? "true" : "false")
           << ", \"baselineEmptyPlaceholder\": " << (d.baselineEmptyPlaceholder ? "true" : "false")
           << ", \"variantEmptyPlaceholder\": " << (d.variantEmptyPlaceholder ? "true" : "false")
           << ", \"baselineByteSize\": " << d.baselineByteSize
           << ", \"variantByteSize\": " << d.variantByteSize
           << ", \"baselineSha256\": " << jsonEscapeTrusted(d.baselineSha256)
           << ", \"variantSha256\": " << jsonEscapeTrusted(d.variantSha256) << "}";
    }
    if (!report.cvDiff.deltas.empty()) {
        os << "\n      ";
    }
    os << "]\n    },\n";

    // Dimension 6: Timing Diff
    os << "    \"timingDiff\": {\n";
    os << "      \"inspectedMidiLeafCount\": " << report.timingDiff.inspectedMidiLeafCount << ",\n";
    os << "      \"leafDiffs\": [";
    for (size_t i = 0; i < report.timingDiff.leafDiffs.size(); ++i) {
        const auto& ld = report.timingDiff.leafDiffs[i];
        if (i > 0) {
            os << ",";
        }
        os << "\n        {\n"
           << "          \"leafPath\": " << jsonEscapeTrusted(ld.leafPath) << ",\n"
           << "          \"changeKind\": " << jsonEscapeTrusted(ld.changeKind) << ",\n"
           << "          \"changedFields\": ";
        writeJsonTrustedStringArray(os, ld.changedFields);
        os << ",\n          \"baseline\": ";
        writeJsonTimingSnap(os, ld.baseline, "          ");
        os << ",\n          \"variant\": ";
        writeJsonTimingSnap(os, ld.variant, "          ");
        os << "\n        }";
    }
    if (!report.timingDiff.leafDiffs.empty()) {
        os << "\n      ";
    }
    os << "]\n    },\n";

    // Dimension 7: Resource-Reference Diff
    os << "    \"resourceRefDiff\": {\n";
    os << "      \"totalDeltaCount\": " << report.resourceRefDiff.totalDeltaCount << ",\n";
    os << "      \"deltasTruncated\": " << (report.resourceRefDiff.deltasTruncated ? "true" : "false") << ",\n";
    os << "      \"deltas\": [";
    for (size_t i = 0; i < report.resourceRefDiff.deltas.size(); ++i) {
        const auto& d = report.resourceRefDiff.deltas[i];
        if (i > 0) {
            os << ",";
        }
        os << "\n        {\"leafPath\": " << jsonEscapeTrusted(d.leafPath)
           << ", \"scope\": " << jsonEscapeTrusted(d.scope)
           << ", \"changeKind\": " << jsonEscapeTrusted(d.changeKind)
           << ", \"trackIdx\": " << d.trackIdx
           << ", \"absTick\": " << d.absTick
           << ", \"channel\": " << d.channel
           << ", \"baselineMsb\": " << d.baselineMsb
           << ", \"baselineLsb\": " << d.baselineLsb
           << ", \"baselineProgram\": " << d.baselineProgram
           << ", \"variantMsb\": " << d.variantMsb
           << ", \"variantLsb\": " << d.variantLsb
           << ", \"variantProgram\": " << d.variantProgram
           << ", \"baselineIsUserBank\": " << (d.baselineIsUserBank ? "true" : "false")
           << ", \"variantIsUserBank\": " << (d.variantIsUserBank ? "true" : "false") << "}";
    }
    if (!report.resourceRefDiff.deltas.empty()) {
        os << "\n      ";
    }
    os << "]\n    },\n";

    // Dimension 8: MIDI & Korg SysEx Diff (zero raw SysEx byte dumps!)
    os << "    \"midiSysexDiff\": {\n";
    os << "      \"totalSysexDeltas\": " << report.midiSysexDiff.totalSysexDeltas << ",\n";
    os << "      \"totalChannelEventDeltas\": " << report.midiSysexDiff.totalChannelEventDeltas << ",\n";
    os << "      \"totalMetaEventDeltas\": " << report.midiSysexDiff.totalMetaEventDeltas << ",\n";
    os << "      \"leafDiffs\": [";
    for (size_t i = 0; i < report.midiSysexDiff.leafDiffs.size(); ++i) {
        const auto& ld = report.midiSysexDiff.leafDiffs[i];
        if (i > 0) {
            os << ",";
        }
        os << "\n        {\n"
           << "          \"leafPath\": " << jsonEscapeTrusted(ld.leafPath) << ",\n"
           << "          \"parseOkBaseline\": " << (ld.parseOkBaseline ? "true" : "false") << ",\n"
           << "          \"parseOkVariant\": " << (ld.parseOkVariant ? "true" : "false") << ",\n"
           << "          \"parseError\": " << jsonEscapeUntrusted(ld.parseError) << ",\n"
           << "          \"notesAdded\": " << ld.notesAdded << ",\n"
           << "          \"notesRemoved\": " << ld.notesRemoved << ",\n"
           << "          \"noteOffsAdded\": " << ld.noteOffsAdded << ",\n"
           << "          \"noteOffsRemoved\": " << ld.noteOffsRemoved << ",\n"
           << "          \"polyAftertouchAdded\": " << ld.polyAftertouchAdded << ",\n"
           << "          \"polyAftertouchRemoved\": " << ld.polyAftertouchRemoved << ",\n"
           << "          \"ccAdded\": " << ld.ccAdded << ",\n"
           << "          \"ccRemoved\": " << ld.ccRemoved << ",\n"
           << "          \"pcAdded\": " << ld.pcAdded << ",\n"
           << "          \"pcRemoved\": " << ld.pcRemoved << ",\n"
           << "          \"channelPressureAdded\": " << ld.channelPressureAdded << ",\n"
           << "          \"channelPressureRemoved\": " << ld.channelPressureRemoved << ",\n"
           << "          \"pitchBendAdded\": " << ld.pitchBendAdded << ",\n"
           << "          \"pitchBendRemoved\": " << ld.pitchBendRemoved << ",\n"
           << "          \"channelEventDeltasTruncated\": " << (ld.channelEventDeltasTruncated ? "true" : "false") << ",\n"
           << "          \"pairedControllerDeltasTruncated\": " << (ld.pairedControllerDeltasTruncated ? "true" : "false") << ",\n"
           << "          \"metaEventsAdded\": " << ld.metaEventsAdded << ",\n"
           << "          \"metaEventsRemoved\": " << ld.metaEventsRemoved << ",\n"
           << "          \"metaEventDeltasTruncated\": " << (ld.metaEventDeltasTruncated ? "true" : "false") << ",\n"
           << "          \"sysexDeltas\": [";
        for (size_t j = 0; j < ld.sysexDeltas.size(); ++j) {
            const auto& sd = ld.sysexDeltas[j];
            if (j > 0) {
                os << ",";
            }
            os << "\n            {\"changeKind\": " << jsonEscapeTrusted(sd.changeKind)
               << ", \"trackIdx\": " << sd.trackIdx
               << ", \"absTick\": " << sd.absTick
               << ", \"occurrenceAtTick\": " << sd.occurrenceAtTick
               << ", \"korgClass\": " << jsonEscapeTrusted(sd.korgClass)
               << ", \"manufacturerId\": " << jsonEscapeTrusted(sd.manufacturerId)
               << ", \"modelOrFormatId\": " << jsonEscapeTrusted(sd.modelOrFormatId)
               << ", \"subtypeId\": " << jsonEscapeTrusted(sd.subtypeId)
               << ", \"korgHeader\": " << jsonEscapeTrusted(sd.korgHeader)
               << ", \"baselineKorgHeader\": " << jsonEscapeTrusted(sd.baselineKorgHeader)
               << ", \"variantKorgHeader\": " << jsonEscapeTrusted(sd.variantKorgHeader)
               << ", \"baselineSha256\": " << jsonEscapeTrusted(sd.baselineSha256)
               << ", \"variantSha256\": " << jsonEscapeTrusted(sd.variantSha256)
               << ", \"baselineByteSize\": " << sd.baselineByteSize
               << ", \"variantByteSize\": " << sd.variantByteSize
               << ", \"baselinePacketCount\": " << sd.baselinePacketCount
               << ", \"variantPacketCount\": " << sd.variantPacketCount
               << ", \"baselinePacketTicks\": ";
            writeJsonU64Array(os, sd.baselinePacketTicks);
            os << ", \"variantPacketTicks\": ";
            writeJsonU64Array(os, sd.variantPacketTicks);
            os << ", \"baselinePacketLengths\": ";
            writeJsonSizeArray(os, sd.baselinePacketLengths);
            os << ", \"variantPacketLengths\": ";
            writeJsonSizeArray(os, sd.variantPacketLengths);
            os << ", \"changedByteCount\": " << sd.changedByteCount
               << ", \"changedByteOffsetBase\": " << jsonEscapeTrusted(sd.changedByteOffsetBase)
               << ", \"changedByteOffsetsTruncated\": " << (sd.changedByteOffsetsTruncated ? "true" : "false")
               << ", \"changedByteOffsets\": ";
            writeJsonSizeArray(os, sd.changedByteOffsets);
            os << "}";
        }
        if (!ld.sysexDeltas.empty()) {
            os << "\n          ";
        }
        os << "],\n          \"channelEventDeltas\": [";
        for (size_t j = 0; j < ld.channelEventDeltas.size(); ++j) {
            const auto& cd = ld.channelEventDeltas[j];
            if (j > 0) {
                os << ",";
            }
            os << "\n            {\"kind\": " << jsonEscapeTrusted(cd.kind)
               << ", \"changeKind\": " << jsonEscapeTrusted(cd.changeKind)
               << ", \"trackIdx\": " << cd.trackIdx
               << ", \"absTick\": " << cd.absTick
               << ", \"channel\": " << cd.channel
               << ", \"data1\": " << cd.data1
               << ", \"data2\": " << cd.data2 << "}";
        }
        if (!ld.channelEventDeltas.empty()) {
            os << "\n          ";
        }
        os << "],\n          \"pairedControllerDeltas\": [";
        for (size_t j = 0; j < ld.pairedControllerDeltas.size(); ++j) {
            const auto& pd = ld.pairedControllerDeltas[j];
            if (j > 0) {
                os << ",";
            }
            os << "\n            {\"changeKind\": " << jsonEscapeTrusted(pd.changeKind)
               << ", \"trackIdx\": " << pd.trackIdx
               << ", \"absTick\": " << pd.absTick
               << ", \"channel\": " << pd.channel
               << ", \"controller\": " << pd.controller
               << ", \"baselineValue\": " << pd.baselineValue
               << ", \"variantValue\": " << pd.variantValue << "}";
        }
        if (!ld.pairedControllerDeltas.empty()) {
            os << "\n          ";
        }
        os << "],\n          \"metaEventDeltas\": [";
        for (size_t j = 0; j < ld.metaEventDeltas.size(); ++j) {
            const auto& md = ld.metaEventDeltas[j];
            if (j > 0) {
                os << ",";
            }
            os << "\n            {\"changeKind\": " << jsonEscapeTrusted(md.changeKind)
               << ", \"trackIdx\": " << md.trackIdx
               << ", \"absTick\": " << md.absTick
               << ", \"metaType\": " << static_cast<unsigned>(md.metaType)
               << ", \"metaTypeHex\": " << jsonEscapeTrusted(md.metaTypeHex)
               << ", \"payloadLength\": " << md.payloadLength
               << ", \"payloadSha256Prefix\": " << jsonEscapeTrusted(md.payloadSha256Prefix) << "}";
        }
        if (!ld.metaEventDeltas.empty()) {
            os << "\n          ";
        }
        os << "]\n        }";
    }
    if (!report.midiSysexDiff.leafDiffs.empty()) {
        os << "\n      ";
    }
    os << "]\n    }\n";
    os << "  },\n";

    // Strictly separate ENGINEERING_HYPOTHESIS payload (empty unless explicitly supplied & validated)
    os << "  \"engineeringHypotheses\": [";
    if (report.hypothesisValidationOk) {
        for (size_t i = 0; i < report.engineeringHypotheses.size(); ++i) {
            if (i > 0) {
                os << ",";
            }
            std::string hypErr;
            const std::string safeStmt =
                validateEngineeringHypothesis(report.engineeringHypotheses[i], hypErr)
                    ? jsonEscapeUntrusted(report.engineeringHypotheses[i])
                    : jsonEscapeTrusted("[REJECTED_INVALID_HYPOTHESIS]");
            os << "\n    {\"classification\": \"ENGINEERING_HYPOTHESIS\", \"statement\": " << safeStmt << "}";
        }
        if (!report.engineeringHypotheses.empty()) {
            os << "\n  ";
        }
    }
    os << "]\n";
    os << "}\n";

    return os.str();
}

std::string formatStgDiffMarkdown(const StgDiffReport& report) {
    std::ostringstream os;
    os.imbue(std::locale::classic());

    os << "# NF-12A `.stg` Differential Evidence Report: `" << mdSafeUntrusted(report.pairLabel) << "`\n\n";
    os << "- **Epistemic Status:** `" << mdSafeTrusted(report.epistemicLabel) << "`\n";
    os << "- **Evidence Value Encoding:** `" << mdSafeTrusted(report.evidenceValueEncoding)
       << "` (reversible decode: `%25`=`%`, `%2F`=`/`, `%5C`=`\\`, `%HH`=raw invalid UTF-8 byte `0xHH`; "
          "indisputable OS user/temp/URI/drive leaks redacted as `[REDACTED_SENSITIVE_PATH:sha256=<16hex>]`)\n";
    os << "- **Hardware Verified:** `" << (report.hardwareVerified ? "true" : "false")
       << "` | **L3 Status:** `" << mdSafeTrusted(report.l3Status)
       << "` | **NATIVE_SOUND_WRITE_HOLD:** `"
       << (report.nativeSoundWriteHoldActive ? "ACTIVE" : "INACTIVE") << "`\n";
    if (!report.changedProperty.empty()) {
        os << "- **Target Changed Property:** `" << mdSafeUntrusted(report.changedProperty) << "`\n";
    }
    os << "- **Baseline:** `" << mdSafeUntrusted(report.baselineLabel) << "` (" << report.rootTreeDiff.baselineByteSize
       << " bytes, SHA-256 `" << report.rootTreeDiff.baselineSha256 << "`)\n";
    os << "- **Variant:** `" << mdSafeUntrusted(report.variantLabel) << "` (" << report.rootTreeDiff.variantByteSize
       << " bytes, SHA-256 `" << report.rootTreeDiff.variantSha256 << "`)\n\n";

    os << "## Confirmed Observations (`CONFIRMED_OBSERVATION`)\n\n";

    os << "### Summary\n\n";
    os << "| Metric | Value |\n|---|---|\n";
    os << "| Identical Bytes | `" << (report.summary.identicalBytes ? "true" : "false") << "` |\n";
    os << "| Total Diff Count | `" << report.summary.totalDiffCount << "` |\n";
    os << "| 1. RootTree Node Deltas | `" << report.summary.rootTreeDiffCount << "` |\n";
    os << "| 2. Semantic XML Changes / Opaque Binary Diffs | `" << report.summary.xmlDiffCount
       << "` / `" << report.summary.opaqueBinaryDiffCount << "` |\n";
    os << "| 3. Native `<PARAMS>` Deltas | `" << report.summary.parameterDiffCount << "` |\n";
    os << "| 4. Style Element Diffs | `" << report.summary.elementDiffCount << "` |\n";
    os << "| 5. CV Topology Deltas | `" << report.summary.cvDiffCount << "` |\n";
    os << "| 6. MIDI Timing Leaf Diffs | `" << report.summary.timingDiffCount << "` |\n";
    os << "| 7. Resource-Reference Deltas / Hygiene Clean | `" << report.summary.resourceRefDiffCount
       << "` / `" << (report.hygiene.clean ? "true" : "false") << "` |\n";
    os << "| 8. SysEx / MIDI Channel / Meta Event Deltas | `" << report.summary.sysexDiffCount
       << "` / `" << report.summary.midiEventDiffCount
       << "` / `" << report.summary.metaEventDiffCount << "` |\n";
    os << "| 9. Validation & Round-Trip (Baseline / Variant) | `"
       << (report.validation.baseline.validateStgOk ? "VALID" : report.validation.baseline.validationCodeName)
       << "` (RT=" << (report.validation.baseline.roundTripByteExact ? "EXACT" : "FAIL") << ") / `"
       << (report.validation.variant.validateStgOk ? "VALID" : report.validation.variant.validationCodeName)
       << "` (RT=" << (report.validation.variant.roundTripByteExact ? "EXACT" : "FAIL") << ") |\n\n";

    // 1. RootTree
    os << "### 1. RootTree Structural Diff\n\n";
    if (report.rootTreeDiff.deltas.empty()) {
        os << "_No RootTree structural differences observed._\n\n";
    } else {
        os << "| Path | Change | Kind (Base -> Var) | Sibling Idx | Bytes (Base -> Var) | SHA-256 (Base -> Var) |\n";
        os << "|---|---|---|---|---|---|\n";
        for (const auto& d : report.rootTreeDiff.deltas) {
            os << "| `" << mdEscapeTrustedCell(d.path) << "` | `" << d.changeKind << "` | `"
               << d.baselineKind << " -> " << d.variantKind << "` | `"
               << d.baselineSiblingIndex << " -> " << d.variantSiblingIndex << "` | `"
               << d.baselineByteSize << " -> " << d.variantByteSize << "` | `"
               << d.baselineSha256.substr(0, 12) << " -> " << d.variantSha256.substr(0, 12) << "` |\n";
        }
        os << "\n";
    }

    // 2. Semantic XML & Opaque Binary
    os << "### 2. Semantic XML & Opaque Binary Diff\n\n";
    if (report.xmlDiff.changes.empty() && report.xmlDiff.opaqueBinaryDiffs.empty()) {
        os << "_No semantic XML or opaque binary leaf differences observed._\n\n";
    } else {
        if (!report.xmlDiff.changes.empty()) {
            os << "| Leaf | Element Path | Change | Baseline | Variant |\n|---|---|---|---|---|\n";
            for (const auto& c : report.xmlDiff.changes) {
                os << "| `" << mdEscapeTrustedCell(c.leafPath) << "` | `" << mdEscapeTrustedCell(c.elementPath)
                   << "` | `" << c.changeKind << "` | `" << mdEscapeUntrustedCell(c.baselineValue)
                   << "` | `" << mdEscapeUntrustedCell(c.variantValue) << "` |\n";
            }
            os << "\n";
        }
        if (!report.xmlDiff.opaqueBinaryDiffs.empty()) {
            os << "| Opaque Leaf | Change | Reason | Bytes (Base -> Var) |\n|---|---|---|---|\n";
            for (const auto& o : report.xmlDiff.opaqueBinaryDiffs) {
                os << "| `" << mdEscapeTrustedCell(o.leafPath) << "` | `" << o.changeKind << "` | "
                   << mdEscapeUntrustedCell(o.reason) << " | `" << o.baselineByteSize << " -> " << o.variantByteSize << "` |\n";
            }
            os << "\n";
        }
    }

    // 3. Permitted Native Parameters
    os << "### 3. Permitted Native Parameter Diff (`<PARAMS>`)\n\n";
    if (report.parameterDiff.deltas.empty()) {
        os << "_No `<PARAMS>` differences observed._\n\n";
    } else {
        os << "| Leaf | Parameter | Path | Change | Baseline | Variant |\n|---|---|---|---|---|---|\n";
        for (const auto& d : report.parameterDiff.deltas) {
            os << "| `" << mdEscapeTrustedCell(d.leafPath) << "` | `" << mdEscapeTrustedCell(d.paramName)
               << "` | `" << mdEscapeTrustedCell(d.elementPath) << "` | `" << d.changeKind
               << "` | `" << mdEscapeUntrustedCell(d.baselineValue) << "` | `" << mdEscapeUntrustedCell(d.variantValue) << "` |\n";
        }
        os << "\n";
    }

    // 4. Style Elements
    os << "### 4. Style Elements Diff (15 Observed Elements)\n\n";
    if (report.elementDiff.changedElementCount == 0 && report.elementDiff.extraScenes.empty()) {
        os << "_All 15 observed Style Elements match across baseline and variant._\n\n";
    } else {
        os << "| Element | Changed Fields | Meter (Base -> Var) | Tracks (Base -> Var) | CVs (Base -> Var) |\n";
        os << "|---|---|---|---|---|\n";
        for (const auto& el : report.elementDiff.elements) {
            if (!el.changed) {
                continue;
            }
            os << "| `" << mdEscapeTrustedCell(el.name) << "` | " << mdEscapeTrustedCell(joinStrings(el.changedFields, ", "))
               << " | `" << mdEscapeUntrustedCell(el.baseline.meter) << " -> " << mdEscapeUntrustedCell(el.variant.meter)
               << "` | `" << el.baseline.trackCount << " -> " << el.variant.trackCount
               << "` | `" << el.baseline.cvCount << " -> " << el.variant.cvCount << "` |\n";
        }
        for (const auto& ex : report.elementDiff.extraScenes) {
            os << "| `" << mdEscapeTrustedCell(ex.sceneName) << "` (extra) | `" << ex.changeKind
               << "` | - | - | - |\n";
        }
        os << "\n";
    }

    // 5. CV Diff
    os << "### 5. CV Topology Diff (`CV1..CV6`)\n\n";
    if (report.cvDiff.deltas.empty()) {
        os << "_No CV topology differences observed._\n\n";
    } else {
        os << "| Element | CV | Source | Node Path | Change | Bytes (Base -> Var) |\n|---|---|---|---|---|---|\n";
        for (const auto& d : report.cvDiff.deltas) {
            std::string srcTag = d.source;
            if (d.isReferenceOnly) {
                srcTag += " (ref)";
            } else if (d.baselineEmptyPlaceholder || d.variantEmptyPlaceholder) {
                srcTag += " (empty:" + std::string(d.baselineEmptyPlaceholder ? "true" : "false") +
                          "->" + std::string(d.variantEmptyPlaceholder ? "true" : "false") + ")";
            }
            os << "| `" << mdEscapeTrustedCell(d.elementName) << "` | `CV" << d.cvIndex << "` | `"
               << mdEscapeTrustedCell(srcTag) << "` | `"
               << mdEscapeTrustedCell(d.nodePath) << "` | `" << d.changeKind << "` | `"
               << d.baselineByteSize << " -> " << d.variantByteSize << "` |\n";
        }
        os << "\n";
    }

    // 6. Timing Diff
    os << "### 6. MIDI Timing Diff\n\n";
    if (report.timingDiff.leafDiffs.empty()) {
        os << "_No MIDI timing differences observed across " << report.timingDiff.inspectedMidiLeafCount
           << " inspected MIDI leaves._\n\n";
    } else {
        os << "| MIDI Leaf | Change | Changed Fields | PPQN (Base -> Var) | Tracks (Base -> Var) |\n";
        os << "|---|---|---|---|---|\n";
        for (const auto& ld : report.timingDiff.leafDiffs) {
            os << "| `" << mdEscapeTrustedCell(ld.leafPath) << "` | `" << ld.changeKind << "` | "
               << mdEscapeTrustedCell(joinStrings(ld.changedFields, ", "))
               << " | `" << ld.baseline.ppqn << " -> " << ld.variant.ppqn
               << "` | `" << ld.baseline.trackCount << " -> " << ld.variant.trackCount << "` |\n";
        }
        os << "\n";
    }

    // 7. Resource-Reference & Hygiene
    os << "### 7. Resource-Reference Diff & `NATIVE_SOUND_WRITE_HOLD` Hygiene\n\n";
    if (report.resourceRefDiff.deltas.empty()) {
        os << "_No sound/drumkit CC0/CC32/PC resource-reference differences observed._\n\n";
    } else {
        os << "| MIDI Leaf | Scope | Track/Tick/Ch | Change | Baseline (MSB:LSB:PC) | Variant (MSB:LSB:PC) |\n";
        os << "|---|---|---|---|---|---|\n";
        const size_t nResRows = std::min(report.resourceRefDiff.deltas.size(), kMaxMarkdownResourceRefRows);
        for (size_t i = 0; i < nResRows; ++i) {
            const auto& d = report.resourceRefDiff.deltas[i];
            os << "| `" << mdEscapeTrustedCell(d.leafPath) << "` | `" << d.scope << "` | `t" << d.trackIdx
               << "@" << d.absTick << " ch" << d.channel << "` | `" << d.changeKind << "` | `"
               << d.baselineMsb << ":" << d.baselineLsb << ":" << d.baselineProgram << "` | `"
               << d.variantMsb << ":" << d.variantLsb << ":" << d.variantProgram << "` |\n";
        }
        if (report.resourceRefDiff.deltasTruncated || report.resourceRefDiff.deltas.size() > kMaxMarkdownResourceRefRows) {
            os << "\n_(Additional resource-reference deltas truncated; total=" << report.resourceRefDiff.totalDeltaCount
               << ", showing first " << nResRows << ".)_\n";
        }
        os << "\n";
    }
    if (report.hygiene.clean) {
        os << "- **Fixture Hygiene (`NATIVE_SOUND_WRITE_HOLD`):** `CLEAN` (0 User-bank / forbidden-artifact / SMF-parse violations)\n\n";
    } else {
        os << "- **Fixture Hygiene (`NATIVE_SOUND_WRITE_HOLD`):** `BLOCKED` (" << report.hygiene.totalViolationCount
           << " finding(s)";
        if (report.hygiene.violationsTruncated) {
            os << ", showing first " << report.hygiene.violations.size();
        }
        os << ")\n\n";
        os << "| Side | Category | Path | Detail |\n|---|---|---|---|\n";
        for (const auto& v : report.hygiene.violations) {
            os << "| `" << mdEscapeTrustedCell(v.side) << "` | `" << mdEscapeTrustedCell(v.category)
               << "` | `" << mdEscapeTrustedCell(v.path) << "` | " << mdEscapeUntrustedCell(v.detail) << " |\n";
        }
        if (report.hygiene.violationsTruncated &&
            report.hygiene.totalViolationCount > report.hygiene.violations.size()) {
            os << "\n_(" << (report.hygiene.totalViolationCount - report.hygiene.violations.size())
               << " additional hygiene violation(s) omitted)_\n";
        }
        os << "\n";
    }

    // 8. MIDI & Korg SysEx (zero raw byte dumps!)
    os << "### 8. MIDI & Korg SysEx (`F0 42 7F` / `F0 42 3F`) Diff\n\n";
    if (report.midiSysexDiff.leafDiffs.empty()) {
        os << "_No MIDI SysEx or channel event differences observed._\n\n";
    } else {
        for (const auto& ld : report.midiSysexDiff.leafDiffs) {
            os << "#### `" << mdEscapeTrustedCell(ld.leafPath) << "`\n\n";
            os << "- Channel event deltas: noteOn `+" << ld.notesAdded << "/-" << ld.notesRemoved
               << "`, noteOff `+" << ld.noteOffsAdded << "/-" << ld.noteOffsRemoved
               << "`, PolyAT `+" << ld.polyAftertouchAdded << "/-" << ld.polyAftertouchRemoved
               << "`, CC `+" << ld.ccAdded << "/-" << ld.ccRemoved
               << "`, PC `+" << ld.pcAdded << "/-" << ld.pcRemoved
               << "`, ChPress `+" << ld.channelPressureAdded << "/-" << ld.channelPressureRemoved
               << "`, PitchBend `+" << ld.pitchBendAdded << "/-" << ld.pitchBendRemoved
               << "`, Meta `+" << ld.metaEventsAdded << "/-" << ld.metaEventsRemoved << "`\n";

            // F4: List capped CC/PC paired & unpaired deltas directly in Markdown.
            if (!ld.pairedControllerDeltas.empty() ||
                ld.ccAdded > 0 || ld.ccRemoved > 0 || ld.pcAdded > 0 || ld.pcRemoved > 0) {
                using ConsumedKey = std::tuple<bool, size_t, uint64_t, int, int, int, bool>;
                std::map<ConsumedKey, size_t> consumedByPairs;
                size_t rowsWritten = 0;
                bool ccPcTruncatedInMd = false;

                os << "\n| Track | Tick | Ch | Event | Change | Value (Base -> Var) |\n";
                os << "|---|---|---|---|---|---|\n";
                for (const auto& pd : ld.pairedControllerDeltas) {
                    const bool isPc = (pd.changeKind == "pc_changed");
                    ++consumedByPairs[{isPc, pd.trackIdx, pd.absTick, pd.channel, pd.controller, pd.baselineValue, false}];
                    ++consumedByPairs[{isPc, pd.trackIdx, pd.absTick, pd.channel, pd.controller, pd.variantValue, true}];
                    if (rowsWritten < kMaxMarkdownCcPcRows) {
                        const std::string evLbl = isPc ? std::string("PC") : ("CC" + std::to_string(pd.controller));
                        os << "| `" << pd.trackIdx << "` | `" << pd.absTick << "` | `" << pd.channel
                           << "` | `" << evLbl << "` | `" << pd.changeKind
                           << "` | `" << pd.baselineValue << " -> " << pd.variantValue << "` |\n";
                        ++rowsWritten;
                    } else {
                        ccPcTruncatedInMd = true;
                    }
                }
                for (const auto& cd : ld.channelEventDeltas) {
                    if (cd.kind != "cc" && cd.kind != "pc") {
                        continue;
                    }
                    const bool isPc = (cd.kind == "pc");
                    const bool isAdd = (cd.changeKind == "added");
                    const int ctrl = isPc ? -1 : cd.data1;
                    const int val = isPc ? cd.data1 : cd.data2;
                    const ConsumedKey ck{isPc, cd.trackIdx, cd.absTick, cd.channel, ctrl, val, isAdd};
                    const auto it = consumedByPairs.find(ck);
                    if (it != consumedByPairs.end() && it->second > 0) {
                        --it->second;
                        continue;
                    }
                    if (rowsWritten < kMaxMarkdownCcPcRows) {
                        const std::string evLbl = isPc ? std::string("PC") : ("CC" + std::to_string(ctrl));
                        const std::string changeLbl = isPc ? (isAdd ? "pc_added" : "pc_removed")
                                                           : (isAdd ? "cc_added" : "cc_removed");
                        os << "| `" << cd.trackIdx << "` | `" << cd.absTick << "` | `" << cd.channel
                           << "` | `" << evLbl << "` | `" << changeLbl << "` | `"
                           << (isAdd ? ("- -> " + std::to_string(val)) : (std::to_string(val) + " -> -"))
                           << "` |\n";
                        ++rowsWritten;
                    } else {
                        ccPcTruncatedInMd = true;
                    }
                }
                if (ccPcTruncatedInMd || ld.pairedControllerDeltasTruncated || ld.channelEventDeltasTruncated) {
                    os << "\n_(Additional CC/PC deltas truncated; see JSON report for full captured list.)_\n";
                }
            }

            if (!ld.sysexDeltas.empty()) {
                os << "\n| Track | Tick | Change | Class (Mfr/Model/Sub) | Korg Header | Packets (Base -> Var) | Bytes (Base -> Var) | SHA-256 (Base -> Var) | Changed Offsets (base=F0) |\n";
                os << "|---|---|---|---|---|---|---|---|---|\n";
                for (const auto& sd : ld.sysexDeltas) {
                    std::ostringstream offStr;
                    offStr.imbue(std::locale::classic());
                    offStr << sd.changedByteCount;
                    if (!sd.changedByteOffsets.empty()) {
                        offStr << " [";
                        for (size_t k = 0; k < sd.changedByteOffsets.size(); ++k) {
                            if (k > 0) {
                                offStr << ",";
                            }
                            offStr << "@" << sd.changedByteOffsets[k];
                        }
                        if (sd.changedByteOffsetsTruncated) {
                            offStr << ",...";
                        }
                        offStr << "]";
                    }
                    std::ostringstream pktStr;
                    pktStr.imbue(std::locale::classic());
                    auto writeLens = [&](const std::vector<size_t>& lens) {
                        pktStr << "[";
                        for (size_t k = 0; k < lens.size(); ++k) {
                            if (k > 0) {
                                pktStr << "+";
                            }
                            pktStr << lens[k];
                        }
                        pktStr << "]";
                    };
                    pktStr << sd.baselinePacketCount;
                    if (!sd.baselinePacketLengths.empty()) {
                        writeLens(sd.baselinePacketLengths);
                    }
                    pktStr << " -> " << sd.variantPacketCount;
                    if (!sd.variantPacketLengths.empty()) {
                        writeLens(sd.variantPacketLengths);
                    }
                    std::string korgHdrDisplay = sd.korgHeader.empty() ? std::string("-") : sd.korgHeader;
                    if (!sd.baselineKorgHeader.empty() && !sd.variantKorgHeader.empty() &&
                        sd.baselineKorgHeader != sd.variantKorgHeader) {
                        korgHdrDisplay = sd.baselineKorgHeader + " -> " + sd.variantKorgHeader;
                    }
                    os << "| `" << sd.trackIdx << "` | `" << sd.absTick << "` | `" << sd.changeKind
                       << "` | `" << sd.korgClass << " (" << sd.manufacturerId
                       << (sd.modelOrFormatId.empty() ? "" : ("/" + sd.modelOrFormatId))
                       << (sd.subtypeId.empty() ? "" : ("/" + sd.subtypeId))
                       << ")` | `" << mdEscapeTrustedCell(korgHdrDisplay)
                       << "` | `" << pktStr.str()
                       << "` | `" << sd.baselineByteSize << " -> " << sd.variantByteSize
                       << "` | `" << sd.baselineSha256.substr(0, 12) << " -> " << sd.variantSha256.substr(0, 12)
                       << "` | `" << offStr.str() << "` |\n";
                }
            }

            // F8: Structural SMF meta event deltas (ZERO raw meta text).
            if (!ld.metaEventDeltas.empty()) {
                os << "\n| Track | Tick | Meta Type | Change | Payload Bytes | SHA-256 Prefix |\n";
                os << "|---|---|---|---|---|---|\n";
                const size_t nMetaRows = std::min(ld.metaEventDeltas.size(), kMaxMarkdownMetaRows);
                for (size_t k = 0; k < nMetaRows; ++k) {
                    const auto& md = ld.metaEventDeltas[k];
                    os << "| `" << md.trackIdx << "` | `" << md.absTick << "` | `" << md.metaTypeHex
                       << "` | `" << md.changeKind << "` | `" << md.payloadLength
                       << "` | `" << md.payloadSha256Prefix << "` |\n";
                }
                if (ld.metaEventDeltas.size() > kMaxMarkdownMetaRows || ld.metaEventDeltasTruncated) {
                    os << "\n_(Additional SMF meta event deltas truncated; see JSON report.)_\n";
                }
            }
            os << "\n";
        }
    }

    // 9. Independent Validation & Round-Trip
    os << "### 9. Independent Validation & RootTree Round-Trip\n\n";
    os << "| Side | RootTree Parse | Round-Trip Byte-Exact | `validateStgBytes` | Code | Detail |\n";
    os << "|---|---|---|---|---|---|\n";
    auto writeValRow = [&](const char* side, const SingleStgValidationReport& v) {
        os << "| `" << side << "` | `" << (v.rootTreeParseOk ? "PASS" : "FAIL")
           << "` | `" << (v.roundTripByteExact ? "EXACT" : "FAIL")
           << "` | `" << (v.validateStgOk ? "PASS" : "FAIL")
           << "` | `" << mdEscapeTrustedCell(v.validationCodeName) << "` | "
           << mdEscapeUntrustedCell(v.validationError.empty() ? v.rootTreeParseError : v.validationError) << " |\n";
    };
    writeValRow("baseline", report.validation.baseline);
    writeValRow("variant", report.validation.variant);
    os << "\n";

    // Strictly separate ENGINEERING_HYPOTHESIS section
    os << "## Engineering Hypotheses (`ENGINEERING_HYPOTHESIS`)\n\n";
    if (!report.hypothesisValidationOk) {
        os << "_Rejected (fail-closed): " << mdSafeUntrusted(report.hypothesisValidationError) << "_\n";
    } else if (report.engineeringHypotheses.empty()) {
        os << "_None supplied. Engineering hypotheses are never inferred automatically from differential observations._\n";
    } else {
        for (const auto& h : report.engineeringHypotheses) {
            std::string hypErr;
            const std::string safeStmt =
                validateEngineeringHypothesis(h, hypErr) ? mdSafeUntrusted(h) : std::string("[REJECTED_INVALID_HYPOTHESIS]");
            os << "- **[ENGINEERING_HYPOTHESIS]** " << safeStmt << "\n";
        }
    }

    return os.str();
}

} // namespace ai_arranger::media::panative
