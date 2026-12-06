#include "media/panative/ccr_canonical_stg_bridge.h"
#include "media/panative/kst_closure.h"
#include "media/panative/root_tree.h"
#include "media/panative/stg_xml.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace ai_arranger::media::panative {
namespace {

constexpr int kCanonicalPpqn = 384;
constexpr int64_t kMaxStgTicks = 0x0FFFFFFF;

bool isMidiByte(int v) noexcept {
    return v >= 0 && v <= 127;
}

bool isPowerOfTwoMeterDen(int d) noexcept {
    return d > 0 && d <= 128 && (d & (d - 1)) == 0;
}

bool isUserBankAddress(int msb, int lsb) noexcept {
    return (msb == 120 || msb == 121) && lsb >= 64 && lsb <= 75;
}

bool isDrumOrPercRole(int role) noexcept {
    return role == 2 || role == 3; // Role 2 = Drum (ch10), Role 3 = Perc (ch11)
}

bool isBankRoleCrossContaminated(int role, int msb) noexcept {
    if (isDrumOrPercRole(role)) return msb == 121;
    if (role == 1 || (role >= 4 && role <= 8)) return msb == 120;
    return false;
}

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

bool scaleTickExact(uint64_t tick, uint16_t srcPpqn, int64_t& scaledOut) noexcept {
    if (srcPpqn == 0) return false;
    if (srcPpqn == static_cast<uint16_t>(kCanonicalPpqn)) {
        if (tick > static_cast<uint64_t>(kMaxStgTicks)) return false;
        scaledOut = static_cast<int64_t>(tick);
        return true;
    }
    if (tick > (std::numeric_limits<uint64_t>::max() / static_cast<uint64_t>(kCanonicalPpqn))) {
        return false;
    }
    const uint64_t prod = tick * static_cast<uint64_t>(kCanonicalPpqn);
    if ((prod % srcPpqn) != 0) {
        return false;
    }
    const uint64_t scaled = prod / srcPpqn;
    if (scaled > static_cast<uint64_t>(kMaxStgTicks)) {
        return false;
    }
    scaledOut = static_cast<int64_t>(scaled);
    return true;
}

bool parseKorgMarker(const std::string& marker, int& elementIndex, int& cvIndex) noexcept {
    if (!exporters::korg::isValidMarker(marker)) return false;
    if (marker == "br") {
        elementIndex = 11; // kElementMappings[11] = Break
        cvIndex = 1;
        return true;
    }
    if (marker.size() != 5) return false;
    const int number = marker[1] - '1';
    cvIndex = marker[4] - '0';
    switch (marker[0]) {
        case 'i': elementIndex = number; break;       // i1..i3 -> 0..2 (Intro1, Intro2, CountIn)
        case 'v': elementIndex = 3 + number; break;   // v1..v4 -> 3..6 (Var1..Var4)
        case 'f': elementIndex = 7 + number; break;   // f1..f4 -> 7..10 (Fill1..Fill4)
        case 'e': elementIndex = 12 + number; break;  // e1..e3 -> 12..14 (End1..End3)
        default: return false;
    }
    return elementIndex >= 0 && elementIndex < 15 && cvIndex >= 1 && cvIndex <= 6;
}

EventKind classifyControlChange(int controller) noexcept {
    if (controller == 64) return EventKind::Sustain;
    if (controller == 11) return EventKind::Expression;
    if (controller == 7 || controller == 10 || controller == 91 || controller == 93) return EventKind::Mix;
    return EventKind::ControlChange;
}

std::vector<std::string> defaultUnresolvedBlockers() {
    return {
        "CHORD_TABLE",
        "CV2..CV6",
        "NTT/Wrap/BassInv/GuitarMode",
        "Korg SysEx F0 42 7F/3F",
        "NF-12 hardware verification"
    };
}

std::vector<UnresolvedParam> defaultUnresolvedParams() {
    return {
        {"CHORD_TABLE", "style", "Native Pa5X CHORD_TABLE binary encoding is unresolved; left Unknown"},
        {"CV2..CV6", "style", "Native Pa5X multi-CV (CV2..CV6) placement and encoding are unresolved; only CV1 supported"},
        {"NTT", "style", "Native Pa5X NTT encoding in .stg is unresolved; left Unknown"},
        {"Wrap", "style", "Native Pa5X Wrap/HighKey encoding in .stg is unresolved; left Unknown"},
        {"BassInv", "style", "Native Pa5X Bass Inversion encoding in .stg is unresolved; left Unknown"},
        {"GuitarMode", "style", "Native Pa5X Guitar Mode encoding in .stg is unresolved; left Unknown"},
        {"KorgSysExSubtypes", "style", "Korg SysEx F0 42 7F/3F subtype semantics are unresolved; preserved opaque in template mode only"}
    };
}

void appendUniqueString(std::vector<std::string>& dst, const std::string& item) {
    if (item.empty()) return;
    if (std::find(dst.begin(), dst.end(), item) == dst.end()) {
        dst.push_back(item);
    }
}

void appendUniqueUnresolvedParam(std::vector<UnresolvedParam>& dst, const UnresolvedParam& item) {
    for (const auto& existing : dst) {
        if (existing.name == item.name && existing.scope == item.scope && existing.reason == item.reason) {
            return;
        }
    }
    dst.push_back(item);
}

bool isAsciiWordChar(char c) noexcept {
    const auto u = static_cast<unsigned char>(c);
    return std::isalnum(u) != 0 || c == '_';
}

bool hasTokenWithBoundary(
    const std::string& text,
    const char* token,
    bool requireLeftWordBoundary,
    bool requireRightWordBoundary,
    bool allowRightDigits = false,
    bool allowRightUnderscore = false) {
    const size_t tokLen = std::strlen(token);
    if (tokLen == 0 || text.size() < tokLen) return false;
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
        if (leftOk && rightOk) return true;
        pos += 1;
    }
    return false;
}

bool containsForbiddenSoundToken(const std::string& lowerText) {
    // Directory path components: PCM/ or PCM\ must begin on a non-word boundary (never mid-word like ADPCM/).
    if (hasTokenWithBoundary(lowerText, "pcm/", true, false) ||
        hasTokenWithBoundary(lowerText, "pcm\\", true, false)) {
        return true;
    }
    // Artifact file extensions must terminate on a non-word boundary (never mid-word like .pcmx).
    if (hasTokenWithBoundary(lowerText, ".pcg", false, true) ||
        hasTokenWithBoundary(lowerText, ".kmp", false, true) ||
        hasTokenWithBoundary(lowerText, ".ksf", false, true) ||
        hasTokenWithBoundary(lowerText, ".pcm", false, true)) {
        return true;
    }
    // Standalone Pa5X User DrumKit / OC31 identifiers (allow bank suffix digits/underscore, reject mid-word collisions).
    if (hasTokenWithBoundary(lowerText, "userdk", true, true, /*allowRightDigits=*/true, /*allowRightUnderscore=*/true) ||
        hasTokenWithBoundary(lowerText, "oc31", true, true, /*allowRightDigits=*/false, /*allowRightUnderscore=*/true)) {
        return true;
    }
    return false;
}

// Strictly O(N) single-pass XML 1.0 character/entity reference decoder: never backtracks
// or scans unboundedly across remaining bytes (handles 400+ KB of '&' or '&#0...' in linear time).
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
            if (strictXml) return false;
            out += input[i++];
            continue;
        }
        if (input[i + 1] == '#') {
            size_t k = i + 2;
            uint32_t base = 10;
            bool badUpperHex = false;
            if (k < n && (input[k] == 'x' || input[k] == 'X')) {
                if (strictXml && input[k] == 'X') badUpperHex = true; // XML 1.0 requires lowercase 'x'
                base = 16;
                ++k;
            }
            bool sawDigit = false;
            bool overflow = false;
            uint32_t cp = 0;
            while (k < n) {
                const char c = input[k];
                uint32_t digit = 99;
                if (c >= '0' && c <= '9') digit = static_cast<uint32_t>(c - '0');
                else if (base == 16 && c >= 'a' && c <= 'f') digit = static_cast<uint32_t>(c - 'a' + 10);
                else if (base == 16 && c >= 'A' && c <= 'F') digit = static_cast<uint32_t>(c - 'A' + 10);
                if (digit >= base) break;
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
                if (strictXml) return false;
                // Advance linearly to k without re-scanning [i..k-1]; input[k] (e.g. '&') is examined next.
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
                if (len == 3 && input.compare(i + 1, 3, "amp") == 0) decodedChar = '&';
                else if (len == 2 && input.compare(i + 1, 2, "lt") == 0) decodedChar = '<';
                else if (len == 2 && input.compare(i + 1, 2, "gt") == 0) decodedChar = '>';
                else if (len == 4 && input.compare(i + 1, 4, "quot") == 0) decodedChar = '"';
                else if (len == 4 && input.compare(i + 1, 4, "apos") == 0) decodedChar = '\'';
            }
            if (decodedChar != 0) {
                out += decodedChar;
                i = k + 1;
            } else {
                if (strictXml) return false;
                // Advance linearly to k (at least 1 byte if input[i+1] wasn't alpha, e.g. another '&').
                const size_t step = (k > i) ? (k - i) : 1;
                out.append(input, i, step);
                i += step;
            }
        }
    }
    return true;
}

// Strictly O(N) XML comment and PI stripper: remembers when no further closing delimiter exists
// so unclosed '<!--' or '<?' runs never degrade to quadratic re-scanning.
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
    if (containsForbiddenSoundToken(toLowerAscii(el.name))) return true;
    for (const auto& [k, v] : el.attrs) {
        if (containsForbiddenSoundToken(toLowerAscii(k)) ||
            containsForbiddenSoundToken(toLowerAscii(v))) {
            return true;
        }
    }
    for (const auto& child : el.children) {
        if (xmlElementContainsForbiddenToken(child)) return true;
    }
    return false;
}

bool containsForbiddenSoundArtifactNode(const roottree::Node& node, const std::string& path, std::string& offender) {
    if (node.kind != roottree::Node::Root) {
        const std::string lowerName = toLowerAscii(node.name);
        const std::string lowerPath = toLowerAscii(path);
        if (lowerName == "pcm" ||
            endsWithAscii(lowerPath, "/pcm") ||
            containsForbiddenSoundToken(lowerName) ||
            containsForbiddenSoundToken(lowerPath)) {
            offender = path;
            return true;
        }
        if (node.kind == roottree::Node::Leaf) {
            if (node.payload.size() >= 4 &&
                (std::memcmp(node.payload.data(), "OC31", 4) == 0 ||
                 std::memcmp(node.payload.data(), "KORF", 4) == 0)) {
                offender = path + " (forbidden sound container payload)";
                return true;
            }
            if (!endsWithAscii(lowerName, ".mid")) {
                const bool isXml = endsWithAscii(lowerName, ".xml");
                if (containsForbiddenSoundToken(toLowerAscii(node.payload))) {
                    offender = path + " (forbidden sound/sample artifact reference in opaque leaf)";
                    return true;
                }
                // Single-pass XML entity decoding on raw payload (catches entity-obfuscated tokens anywhere, incl. comments).
                std::string decodedRaw;
                if (!decodeXmlEntitiesSinglePass(node.payload, false, decodedRaw)) {
                    offender = path + " (malformed character reference in opaque leaf)";
                    return true;
                }
                if (containsForbiddenSoundToken(toLowerAscii(decodedRaw))) {
                    offender = path + " (entity-encoded forbidden sound/sample artifact reference in opaque leaf)";
                    return true;
                }
                // Strip XML comments/PIs then decode entities (catches comment-split tokens like PCM<!--x-->/SAMPLE.KSF).
                const std::string stripped = stripXmlCommentsAndPis(node.payload);
                std::string decodedStripped;
                if (!decodeXmlEntitiesSinglePass(stripped, isXml, decodedStripped)) {
                    offender = path + " (malformed XML character reference in opaque XML leaf)";
                    return true;
                }
                if (containsForbiddenSoundToken(toLowerAscii(decodedStripped))) {
                    offender = path + " (obfuscated forbidden sound/sample artifact reference in opaque leaf)";
                    return true;
                }
                if (isXml) {
                    stgxml::Element parsedXml;
                    if (!stgxml::Parser(node.payload).parse(parsedXml)) {
                        offender = path + " (malformed XML leaf)";
                        return true;
                    }
                    if (xmlElementContainsForbiddenToken(parsedXml)) {
                        offender = path + " (decoded XML attribute/element references forbidden sound/sample artifact)";
                        return true;
                    }
                }
            }
        }
    }
    for (const auto& child : node.children) {
        const std::string childPath = path + "/" + child.name;
        if (containsForbiddenSoundArtifactNode(child, childPath, offender)) {
            return true;
        }
    }
    return false;
}

const roottree::Node* findChildNode(const roottree::Node& node, const std::string& name) {
    for (const auto& c : node.children) {
        if (c.name == name) return &c;
    }
    return nullptr;
}

const roottree::Node* findStyleSessionNode(const roottree::Node& root) {
    const roottree::Node* mainSsn = findChildNode(root, "Main.ssn");
    if (!mainSsn) return nullptr;
    const roottree::Node* songScn = findChildNode(*mainSsn, "SongStyle1.scn");
    if (!songScn) return nullptr;
    const roottree::Node* stc = nullptr;
    for (const auto& c : songScn->children) {
        if (c.kind == roottree::Node::Branch && c.name.size() > 4 &&
            c.name.compare(c.name.size() - 4, 4, ".stc") == 0) {
            if (stc) return nullptr;
            stc = &c;
        }
    }
    return stc ? findChildNode(*stc, "Main.ssn") : nullptr;
}

// Inspects a MIDI leaf and returns false on malformed SMF; sets hasMusical=true if ANY SysEx (0xF0/0xF7),
// any timed channel event (tick > 0), or any non-bank/non-program channel event (Note, CC != 0/32,
// PitchBend, Aftertouch) exists (i.e. anything beyond silent tick-0 bank/PC + meta scaffolding).
bool inspectMidiLeafMusicalContent(const std::string& bytes, bool& hasMusical) {
    hasMusical = false;
    const auto* p = reinterpret_cast<const uint8_t*>(bytes.data());
    const size_t n = bytes.size();
    std::vector<closure::Select> selects;
    std::string err;
    if (!closure::selects(p, n, selects, err)) {
        return false;
    }
    auto be32 = [&](size_t i) -> uint32_t {
        return (uint32_t(p[i]) << 24) | (uint32_t(p[i + 1]) << 16) | (uint32_t(p[i + 2]) << 8) | uint32_t(p[i + 3]);
    };
    auto vlq = [&](size_t& o, size_t end, uint32_t& v) -> bool {
        v = 0;
        for (int i = 0; i < 4 && o < end; ++i) {
            const uint8_t c = p[o++];
            v = (v << 7) | (c & 0x7Fu);
            if (!(c & 0x80u)) return true;
        }
        return false;
    };
    size_t o = 8 + be32(4);
    while (o < n) {
        const size_t end = o + 8 + be32(o + 4);
        o += 8;
        uint8_t status = 0;
        uint64_t tick = 0;
        while (o < end) {
            uint32_t delta = 0;
            if (!vlq(o, end, delta) || o >= end) return false;
            tick += delta;
            const uint8_t b0 = p[o];
            if (b0 == 0xFF) {
                o += 2;
                uint32_t mlen = 0;
                if (!vlq(o, end, mlen) || mlen > end - o) return false;
                o += mlen;
                status = 0;
            } else if (b0 == 0xF0 || b0 == 0xF7) {
                ++o;
                uint32_t slen = 0;
                if (!vlq(o, end, slen) || slen > end - o) return false;
                o += slen;
                hasMusical = true; // Any SysEx command on an unmatched template track is active content.
                status = 0;
            } else {
                if (b0 & 0x80u) {
                    status = b0;
                    ++o;
                }
                const uint8_t hi = status & 0xF0u;
                const size_t count = (hi == 0xC0u || hi == 0xD0u) ? 1u : 2u;
                if (count > end - o) return false;
                const bool isTickZeroBankOrPc =
                    (tick == 0) &&
                    ((hi == 0xB0u && (p[o] == 0 || p[o] == 32)) || hi == 0xC0u);
                if (!isTickZeroBankOrPc) {
                    hasMusical = true;
                }
                o += count;
            }
        }
    }
    return true;
}

// Strict preflight for template patching (closes P1-1, P1-2, P1-3, P1-4):
//   - Input template MUST pass unconditional validateStgBytes() (HOLD + artifact check).
//   - Every present source element & track role MUST exist in template (no silent omission).
//   - Every present source element's meter MUST match template SceneDescription.xml TimeSignature.
//   - Zero unpatched non-empty template scenes/tracks absent from source may remain.
bool verifyTemplateStrictCompatibility(
    const std::string& templateBytes,
    const CanonicalStyle& style,
    BridgeError& errOut,
    StgValidationCode& valCodeOut,
    std::string& msgOut) {
    const StgValidationResult preVal = validateStgBytes(templateBytes);
    if (!preVal.ok()) {
        valCodeOut = preVal.code;
        if (preVal.code == StgValidationCode::UserBankRejected) {
            errOut = (preVal.error.find("forbidden native sound artifact") != std::string::npos)
                         ? BridgeError::ForbiddenSoundArtifactDetected
                         : BridgeError::UserBankRejected;
        } else {
            errOut = BridgeError::StgBuildFailed;
        }
        msgOut = "template failed HOLD/structural validation: " + preVal.error;
        return false;
    }

    auto tree = roottree::parse(reinterpret_cast<const uint8_t*>(templateBytes.data()), templateBytes.size());
    if (!tree.ok) {
        errOut = BridgeError::StgBuildFailed;
        msgOut = "template RootTree parse failed: " + tree.error;
        return false;
    }
    const roottree::Node* session = findStyleSessionNode(tree.root);
    if (!session) {
        errOut = BridgeError::StgBuildFailed;
        msgOut = "template missing StyleClip Main.ssn session";
        return false;
    }

    for (size_t i = 0; i < style.elements.size(); ++i) {
        const auto& el = style.elements[i];
        const std::string elName = kElementMappings[i].name;
        const std::string sceneName = elName + ".scn";
        const roottree::Node* scene = findChildNode(*session, sceneName);
        if (!scene) {
            errOut = BridgeError::TemplateCoverageMismatch;
            msgOut = "template missing required scene '" + sceneName + "'";
            return false;
        }
        const roottree::Node* desc = findChildNode(*scene, "SceneDescription.xml");
        if (!desc || desc->kind != roottree::Node::Leaf) {
            errOut = BridgeError::StgBuildFailed;
            msgOut = "template scene '" + sceneName + "' missing SceneDescription.xml";
            return false;
        }
        stgxml::Element sceneXml;
        if (!stgxml::Parser(desc->payload).parse(sceneXml)) {
            errOut = BridgeError::StgBuildFailed;
            msgOut = "template scene '" + sceneName + "' has malformed SceneDescription.xml";
            return false;
        }

        // Map template track role -> (pdcName, Main.mid node)
        std::map<int, std::pair<std::string, const roottree::Node*>> tmplTracks;
        for (const auto& res : sceneXml.children) {
            if (res.name != "RESOURCE") continue;
            unsigned role = 0;
            const auto* target = stgxml::attr(res, "name");
            if (!stgxml::number(res, "track", role) || !target || role < 1 || role > 8) {
                errOut = BridgeError::StgBuildFailed;
                msgOut = "template scene '" + sceneName + "' has invalid RESOURCE entry";
                return false;
            }
            const roottree::Node* pdc = findChildNode(*scene, *target);
            const roottree::Node* mid = pdc ? findChildNode(*pdc, "Main.mid") : nullptr;
            if (!mid || mid->kind != roottree::Node::Leaf) {
                errOut = BridgeError::StgBuildFailed;
                msgOut = "template scene '" + sceneName + "' resource '" + *target + "' missing Main.mid leaf";
                return false;
            }
            if (!tmplTracks.emplace(static_cast<int>(role), std::make_pair(*target, mid)).second) {
                errOut = BridgeError::StgBuildFailed;
                msgOut = "template scene '" + sceneName + "' has duplicate track role " + std::to_string(role);
                return false;
            }
        }

        std::set<int> sourceRoles;
        if (el.present) {
            // P1-3: Verify SceneDescription.xml TimeSignature matches source element meter exactly.
            const stgxml::Element* params = nullptr;
            for (const auto& c : sceneXml.children) {
                if (c.name == "PARAMS") {
                    if (params) {
                        errOut = BridgeError::TemplateMeterMismatch;
                        msgOut = "template scene '" + sceneName + "' has duplicate PARAMS block";
                        return false;
                    }
                    params = &c;
                }
            }
            const stgxml::Element* ts = nullptr;
            if (params) {
                for (const auto& c : params->children) {
                    if (c.name == "TimeSignature") {
                        if (ts) {
                            errOut = BridgeError::TemplateMeterMismatch;
                            msgOut = "template scene '" + sceneName + "' has duplicate TimeSignature";
                            return false;
                        }
                        ts = &c;
                    }
                }
            }
            unsigned tmplNum = 0;
            unsigned tmplDenPow = 0;
            if (!ts || !stgxml::number(*ts, "numerator", tmplNum) ||
                !stgxml::number(*ts, "denominator", tmplDenPow) || tmplDenPow > 7) {
                errOut = BridgeError::TemplateMeterMismatch;
                msgOut = "template scene '" + sceneName + "' missing valid SceneDescription.xml TimeSignature";
                return false;
            }
            const unsigned tmplDen = 1u << tmplDenPow;
            if (tmplNum != static_cast<unsigned>(el.meter.numerator) ||
                tmplDen != static_cast<unsigned>(el.meter.denominator)) {
                errOut = BridgeError::TemplateMeterMismatch;
                msgOut = "template scene '" + sceneName + "' meter " +
                         std::to_string(tmplNum) + "/" + std::to_string(tmplDen) +
                         " does not match source meter " +
                         std::to_string(el.meter.numerator) + "/" + std::to_string(el.meter.denominator);
                return false;
            }

            // P1-2: Every authored source track MUST have a target in the template (no silent omission).
            for (const auto& track : el.cvs[0].tracks) {
                sourceRoles.insert(track.role);
                if (tmplTracks.find(track.role) == tmplTracks.end()) {
                    errOut = BridgeError::TemplateCoverageMismatch;
                    msgOut = "template scene '" + sceneName + "' missing required track role " +
                             std::to_string(track.role) + " from source style";
                    return false;
                }
            }
        }

        // P1-1: Fail closed if template contains ANY non-empty track or section absent from source.
        for (const auto& [role, entry] : tmplTracks) {
            if (sourceRoles.count(role) > 0) continue;
            bool hasMusical = false;
            if (!inspectMidiLeafMusicalContent(entry.second->payload, hasMusical) || hasMusical) {
                errOut = BridgeError::TemplateCoverageMismatch;
                msgOut = "template scene '" + sceneName + "' track '" + entry.first + "' (role " +
                         std::to_string(role) + ") contains unpatched musical events absent from source style";
                return false;
            }
        }
    }

    return true;
}

void populateSummaryStats(const CanonicalStyle& style, BridgeSummary& summary) {
    summary.ppqn = style.ppqn;
    summary.tempoBpm = style.tempoBpm;
    summary.activeElementCount = 0;
    summary.activeTrackCount = 0;
    summary.totalNoteCount = 0;
    summary.totalControlEventCount = 0;
    summary.activeElementNames.clear();

    for (size_t i = 0; i < style.elements.size(); ++i) {
        const auto& el = style.elements[i];
        if (!el.present) continue;
        ++summary.activeElementCount;
        summary.activeElementNames.emplace_back(kElementMappings[i].name);
        for (const auto& cv : el.cvs) {
            summary.activeTrackCount += cv.tracks.size();
            for (const auto& track : cv.tracks) {
                for (const auto& ev : track.events) {
                    if (ev.kind == EventKind::Note) {
                        ++summary.totalNoteCount;
                    } else if (ev.kind == EventKind::ControlChange ||
                               ev.kind == EventKind::Sustain ||
                               ev.kind == EventKind::Expression ||
                               ev.kind == EventKind::Mix ||
                               ev.kind == EventKind::PitchBend) {
                        ++summary.totalControlEventCount;
                    }
                }
            }
        }
    }
}

void stampHonestEpistemicSummary(BridgeSummary& summary) {
    summary.epistemicLabel = kBridgeEpistemicLabel;
    summary.hardwareVerified = false;
    summary.l3Status = kBridgeL3Status;
    summary.nativeSoundWriteHoldActive = kBridgeNativeSoundWriteHoldActive;
    for (const auto& blocker : defaultUnresolvedBlockers()) {
        appendUniqueString(summary.unresolvedBlockers, blocker);
    }
    for (const auto& param : defaultUnresolvedParams()) {
        appendUniqueUnresolvedParam(summary.unresolvedParams, param);
    }
}

BridgeError mapStgBuildError(StgBuildError err) noexcept {
    switch (err) {
        case StgBuildError::None: return BridgeError::None;
        case StgBuildError::InvalidCanonicalStyle: return BridgeError::CanonicalValidationFailed;
        case StgBuildError::UnresolvedMultiCvNativeEncoding: return BridgeError::MultiCvUnresolved;
        case StgBuildError::UserBankRejected: return BridgeError::UserBankRejected;
        case StgBuildError::UnresolvedSoundSelection: return BridgeError::UnresolvedSoundSelection;
        case StgBuildError::UnsupportedEvent: return BridgeError::UnsupportedEvent;
        case StgBuildError::MissingTarget: return BridgeError::TemplateCoverageMismatch;
        case StgBuildError::InvalidTemplate: return BridgeError::StgBuildFailed;
        case StgBuildError::ValidationFailed: return BridgeError::StgValidationFailed;
    }
    return BridgeError::StgBuildFailed;
}

} // namespace

const char* bridgeErrorName(BridgeError error) noexcept {
    switch (error) {
        case BridgeError::None: return "None";
        case BridgeError::InvalidKorgStyle: return "InvalidKorgStyle";
        case BridgeError::InvalidMarker: return "InvalidMarker";
        case BridgeError::UnsupportedChannel: return "UnsupportedChannel";
        case BridgeError::NonIntegralBarLength: return "NonIntegralBarLength";
        case BridgeError::NonIntegralPpqnScaling: return "NonIntegralPpqnScaling";
        case BridgeError::MultiCvUnresolved: return "MultiCvUnresolved";
        case BridgeError::UserBankRejected: return "UserBankRejected";
        case BridgeError::UnresolvedSoundSelection: return "UnresolvedSoundSelection";
        case BridgeError::BankRoleCrossContamination: return "BankRoleCrossContamination";
        case BridgeError::MidClipBankSwitchRejected: return "MidClipBankSwitchRejected";
        case BridgeError::UnsupportedEvent: return "UnsupportedEvent";
        case BridgeError::CanonicalValidationFailed: return "CanonicalValidationFailed";
        case BridgeError::TemplateCoverageMismatch: return "TemplateCoverageMismatch";
        case BridgeError::TemplateMeterMismatch: return "TemplateMeterMismatch";
        case BridgeError::StgBuildFailed: return "StgBuildFailed";
        case BridgeError::StgValidationFailed: return "StgValidationFailed";
        case BridgeError::ForbiddenSoundArtifactDetected: return "ForbiddenSoundArtifactDetected";
    }
    return "Unknown";
}

StgValidationResult validateStgBytes(const std::string& bytes) {
    // NATIVE_SOUND_WRITE_HOLD is unconditionally enforced (non-disableable).
    StgValidationResult base = validateNativeStg(bytes, /*enforceNativeSoundWriteHold=*/true);
    if (!base.ok()) {
        return base;
    }
    auto tree = roottree::parse(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
    if (!tree.ok) {
        return {StgValidationCode::MalformedRootTree, tree.error};
    }
    std::string offender;
    if (containsForbiddenSoundArtifactNode(tree.root, "", offender)) {
        return {StgValidationCode::UserBankRejected,
                "forbidden native sound artifact under NATIVE_SOUND_WRITE_HOLD: " + offender};
    }
    return base;
}

CanonicalBridgeResult buildCanonicalStyleFromKorgStyle(
    const KorgStyle& korgStyle,
    const MapReport& report,
    const CanonicalBridgeOptions& options) {
    CanonicalBridgeResult out;
    out.unresolvedParams = defaultUnresolvedParams();

    auto fail = [&](BridgeError err, std::string msg) {
        out.error = err;
        out.message = std::move(msg);
        out.canonicalStyle = CanonicalStyle{};
        return out;
    };

    if (korgStyle.ppqn == 0 || korgStyle.ppqn > 0x7FFF) {
        return fail(BridgeError::InvalidKorgStyle,
                    "invalid KorgStyle PPQN: " + std::to_string(korgStyle.ppqn));
    }
    if (options.require384Ppqn && korgStyle.ppqn != kCanonicalPpqn) {
        return fail(BridgeError::InvalidKorgStyle,
                    "expected 384 PPQN for CCR-06 canonical bridge, got " + std::to_string(korgStyle.ppqn));
    }
    if (korgStyle.mpqn == 0 || korgStyle.mpqn > 0xFFFFFF) {
        return fail(BridgeError::InvalidKorgStyle, "missing or out-of-range KorgStyle tempo (mpqn)");
    }
    const double tempoBpm = 60000000.0 / static_cast<double>(korgStyle.mpqn);
    if (!std::isfinite(tempoBpm) || tempoBpm < 4.0 || tempoBpm > 1000.0) {
        return fail(BridgeError::InvalidKorgStyle, "tempo BPM outside canonical range [4, 1000]");
    }
    if (korgStyle.elements.empty()) {
        return fail(BridgeError::InvalidKorgStyle, "KorgStyle contains no elements");
    }

    CanonicalStyle canonical;
    canonical.schemaVersion = 1;
    canonical.identity = options.identity.empty() ? "CCR-06 Translated Style" : options.identity;
    canonical.provenance = options.provenance.empty() ? "REFERENCE_TRANSLATOR_V1" : options.provenance;
    canonical.source = options.source;
    canonical.tempoBpm = tempoBpm;
    canonical.ppqn = kCanonicalPpqn;
    canonical.hardwareVerified = false;
    canonical.l3Status = kBridgeL3Status;
    canonical.epistemicLabel = "STRUCTURALLY_VALID_UNVERIFIED_ON_PA5X";

    // Build quick lookup tables from MapReport for non-authoritative metadata enrichment.
    std::map<uint8_t, const exporters::korg::TrackRow*> reportTrackByKorgCh;
    for (const auto& row : report.tracks) {
        if (row.korg_ch >= exporters::korg::kBassCh && row.korg_ch <= 15) {
            reportTrackByKorgCh.emplace(row.korg_ch, &row);
        }
    }
    std::map<std::string, const exporters::korg::ElementCvEntry*> reportCvByMarker;
    for (const auto& entry : report.element_cv_entries) {
        if (!entry.marker.empty()) {
            reportCvByMarker.emplace(entry.marker, &entry);
        }
    }

    std::set<std::string> seenMarkers;
    bool hasDefaultMeter = false;
    bool defaultMeterFromVar1 = false;
    size_t totalActiveTracks = 0;

    for (const auto& src : korgStyle.elements) {
        int elementIndex = -1;
        int cvIndex = 1;
        if (!parseKorgMarker(src.marker, elementIndex, cvIndex)) {
            return fail(BridgeError::InvalidMarker, "invalid Korg element marker: '" + src.marker + "'");
        }
        if (!seenMarkers.insert(src.marker).second) {
            return fail(BridgeError::InvalidMarker, "duplicate Korg element marker: '" + src.marker + "'");
        }
        if (cvIndex != 1) {
            appendUniqueUnresolvedParam(
                out.unresolvedParams,
                {"CV2..CV6", src.marker,
                 "multi-CV element '" + src.marker + "' cannot be flattened or silently dropped; native encoding unresolved"});
            if (options.rejectMultiCv) {
                return fail(BridgeError::MultiCvUnresolved,
                            "multi-CV marker '" + src.marker + "' rejected fail-closed (native CV2..CV6 encoding unresolved)");
            }
        }

        if (src.num == 0 || !isPowerOfTwoMeterDen(src.den)) {
            return fail(BridgeError::InvalidKorgStyle,
                        "element '" + src.marker + "' has invalid time signature");
        }

        // P2-1: Enforce exact lossless integer scaling to 384 PPQN (never floor fractional lengths).
        int64_t scaledLengthSigned = 0;
        if (!scaleTickExact(src.length, korgStyle.ppqn, scaledLengthSigned)) {
            return fail(BridgeError::NonIntegralPpqnScaling,
                        "element '" + src.marker + "' length " + std::to_string(src.length) +
                            " at " + std::to_string(korgStyle.ppqn) +
                            " PPQN is not losslessly representable at 384 PPQN");
        }
        const uint64_t scaledLength = static_cast<uint64_t>(scaledLengthSigned);
        const uint64_t barNumerator = static_cast<uint64_t>(src.num) * 4ull * static_cast<uint64_t>(kCanonicalPpqn);
        if (scaledLength == 0 || scaledLength > static_cast<uint64_t>(kMaxStgTicks) ||
            (barNumerator % src.den) != 0) {
            return fail(BridgeError::NonIntegralBarLength,
                        "element '" + src.marker + "' has invalid or out-of-range length");
        }
        const uint64_t barTicks = barNumerator / src.den;
        if (barTicks == 0 || (scaledLength % barTicks) != 0) {
            return fail(BridgeError::NonIntegralBarLength,
                        "element '" + src.marker + "' length is not an integral number of bars at 384 PPQN");
        }

        auto& el = canonical.elements[static_cast<size_t>(elementIndex)];
        if (el.present) {
            if (el.loopEnd != scaledLengthSigned ||
                el.meter.numerator != src.num ||
                el.meter.denominator != src.den) {
                return fail(BridgeError::InvalidKorgStyle,
                            "element '" + src.marker + "' conflicts with existing element meter/length");
            }
        } else {
            el.present = true;
            el.meter = {src.num, src.den};
            el.bars = static_cast<int>(scaledLength / barTicks);
            el.loopStart = 0;
            el.loopEnd = scaledLengthSigned;
            el.loop = (elementIndex >= 3 && elementIndex <= 6); // Var1..Var4 loop; others one-shot
            el.oneShot = !el.loop;
        }

        if (!hasDefaultMeter || (elementIndex == 3 && !defaultMeterFromVar1)) {
            canonical.defaultMeter = el.meter;
            hasDefaultMeter = true;
            if (elementIndex == 3) defaultMeterFromVar1 = true;
        }

        CanonicalCv cv;
        cv.cvIndex = cvIndex;
        cv.referenceRoot = 0;
        cv.referenceChord = "Major7";
        cv.applicabilityState = Knowledge::Unknown;
        cv.applicabilityMask = 0;
        cv.chordTableState = Knowledge::Unknown;
        if (const auto cvIt = reportCvByMarker.find(src.marker);
            cvIt != reportCvByMarker.end() && !cvIt->second->target_key_chord.empty() &&
            cvIt->second->target_key_chord.size() <= 4096) {
            cv.referenceChord = cvIt->second->target_key_chord;
        }

        struct ChannelState {
            CanonicalTrack track;
            unsigned selectMask = 0; // bit0=CC0, bit1=CC32, bit2=PC
            int runningMsb = -1;
            int runningLsb = -1;
            bool hasMusicalEvents = false;
        };
        std::map<int, ChannelState> channels; // key: 1-based MIDI channel 9..16
        std::map<std::pair<int, int>, std::pair<int64_t, int>> activeNotes;

        uint32_t prevTick = 0;
        bool hasPrevTick = false;

        for (const auto& ev : src.events) {
            const uint8_t kind = ev.status & 0xF0u;
            const uint8_t ch0 = ev.status & 0x0Fu;
            const int ch1 = static_cast<int>(ch0) + 1;

            if (kind < 0x80u || kind == 0xF0u) {
                return fail(BridgeError::UnsupportedEvent,
                            "element '" + src.marker + "' contains non-channel-voice status");
            }
            if (ch1 < 9 || ch1 > 16) {
                return fail(BridgeError::UnsupportedChannel,
                            "element '" + src.marker + "' uses MIDI channel " + std::to_string(ch1) +
                                " outside Pa5X style channels 9..16");
            }
            if (hasPrevTick && ev.tick < prevTick) {
                return fail(BridgeError::InvalidKorgStyle,
                            "element '" + src.marker + "' events are not sorted by tick");
            }
            hasPrevTick = true;
            prevTick = ev.tick;

            if (ev.tick >= src.length) {
                return fail(BridgeError::InvalidKorgStyle,
                            "element '" + src.marker + "' has event at or after element end");
            }

            // P2-1: Every event tick MUST scale losslessly to an exact integer tick at 384 PPQN.
            int64_t scaledTick = 0;
            if (!scaleTickExact(ev.tick, korgStyle.ppqn, scaledTick)) {
                return fail(BridgeError::NonIntegralPpqnScaling,
                            "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                " event tick " + std::to_string(ev.tick) + " at " +
                                std::to_string(korgStyle.ppqn) +
                                " PPQN is not losslessly representable at 384 PPQN");
            }

            auto& chState = channels[ch1];
            chState.track.role = ch1 - 8; // ch9..16 -> role 1..8 (Bass, Drum, Perc, Acc1..Acc5)

            if (kind == 0xB0u) {
                if (ev.d1 == 0u || ev.d1 == 32u) {
                    if (ev.d2 > 127u) {
                        return fail(BridgeError::UnresolvedSoundSelection,
                                    "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                        " has out-of-range bank select byte");
                    }
                    if (ev.d1 == 0u) chState.runningMsb = static_cast<int>(ev.d2);
                    else chState.runningLsb = static_cast<int>(ev.d2);

                    if (ev.tick != 0u) {
                        const bool userBankMidClip = isUserBankAddress(chState.runningMsb, chState.runningLsb);
                        return fail(BridgeError::MidClipBankSwitchRejected,
                                    "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                        (userBankMidClip
                                             ? " rejected: mid-clip User-bank CC0/CC32 switch violates NATIVE_SOUND_WRITE_HOLD"
                                             : " rejected: mid-clip CC0/CC32 bank switch is unsupported"));
                    }
                    if ((chState.selectMask & 4u) != 0u) {
                        return fail(BridgeError::MidClipBankSwitchRejected,
                                    "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                        " rejected: CC0/CC32 bank select after Program Change");
                    }
                    if (ev.d1 == 0u) {
                        if ((chState.selectMask & 1u) != 0u && chState.track.sound.bankMsb != static_cast<int>(ev.d2)) {
                            return fail(BridgeError::MidClipBankSwitchRejected,
                                        "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                            " rejected: conflicting tick-0 CC0 bank MSB");
                        }
                        chState.track.sound.bankMsb = static_cast<int>(ev.d2);
                        chState.selectMask |= 1u;
                    } else {
                        if ((chState.selectMask & 2u) != 0u && chState.track.sound.bankLsb != static_cast<int>(ev.d2)) {
                            return fail(BridgeError::MidClipBankSwitchRejected,
                                        "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                            " rejected: conflicting tick-0 CC32 bank LSB");
                        }
                        chState.track.sound.bankLsb = static_cast<int>(ev.d2);
                        chState.selectMask |= 2u;
                    }
                } else {
                    if (ev.d1 > 127u || ev.d2 > 127u) {
                        return fail(BridgeError::UnsupportedEvent,
                                    "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                        " has CC byte > 127");
                    }
                    CanonicalEvent ccEv;
                    ccEv.kind = classifyControlChange(static_cast<int>(ev.d1));
                    ccEv.tick = scaledTick;
                    ccEv.channel = ch1;
                    ccEv.controller = static_cast<int>(ev.d1);
                    ccEv.value = static_cast<int>(ev.d2);
                    chState.track.events.push_back(std::move(ccEv));
                    chState.hasMusicalEvents = true;
                }
            } else if (kind == 0xC0u) {
                if (ev.d1 > 127u) {
                    return fail(BridgeError::UnresolvedSoundSelection,
                                "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                    " has out-of-range Program Change > 127");
                }
                if (ev.tick != 0u) {
                    return fail(BridgeError::MidClipBankSwitchRejected,
                                "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                    " rejected: mid-clip Program Change is unsupported");
                }
                if ((chState.selectMask & 4u) != 0u) {
                    return fail(BridgeError::MidClipBankSwitchRejected,
                                "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                    " rejected: duplicate tick-0 Program Change");
                }
                if ((chState.selectMask & 3u) != 3u) {
                    return fail(BridgeError::UnresolvedSoundSelection,
                                "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                    " rejected: Program Change without complete tick-0 CC0/CC32 bank select");
                }
                chState.track.sound.program = static_cast<int>(ev.d1);
                chState.selectMask |= 4u;
            } else if (kind == 0x90u && ev.d2 > 0u) {
                if (ev.d1 > 127u || ev.d2 > 127u) {
                    return fail(BridgeError::UnsupportedEvent,
                                "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                    " has NoteOn byte > 127");
                }
                if (exporters::korg::isChordDriven(ch0) && ev.d1 <= exporters::korg::kChordEventNoteMax) {
                    return fail(BridgeError::InvalidKorgStyle,
                                "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                    " contains chord-event note pitch 0..11 on chord-driven track");
                }
                const auto key = std::make_pair(ch1, static_cast<int>(ev.d1));
                if (!activeNotes.emplace(key, std::make_pair(scaledTick, static_cast<int>(ev.d2))).second) {
                    return fail(BridgeError::UnsupportedEvent,
                                "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                    " contains overlapping same-pitch note");
                }
            } else if (kind == 0x80u || (kind == 0x90u && ev.d2 == 0u)) {
                if (ev.d1 > 127u) {
                    return fail(BridgeError::UnsupportedEvent,
                                "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                    " has NoteOff pitch > 127");
                }
                const auto key = std::make_pair(ch1, static_cast<int>(ev.d1));
                const auto it = activeNotes.find(key);
                if (it == activeNotes.end()) {
                    return fail(BridgeError::UnsupportedEvent,
                                "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                    " contains unmatched NoteOff");
                }
                const int64_t duration = scaledTick - it->second.first;
                if (duration <= 0) {
                    return fail(BridgeError::UnsupportedEvent,
                                "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                    " contains non-positive note duration");
                }
                CanonicalEvent noteEv;
                noteEv.kind = EventKind::Note;
                noteEv.tick = it->second.first;
                noteEv.duration = duration;
                noteEv.channel = ch1;
                noteEv.pitch = static_cast<int>(ev.d1);
                noteEv.velocity = it->second.second;
                chState.track.events.push_back(std::move(noteEv));
                chState.hasMusicalEvents = true;
                activeNotes.erase(it);
            } else if (kind == 0xE0u) {
                if (ev.d1 > 127u || ev.d2 > 127u) {
                    return fail(BridgeError::UnsupportedEvent,
                                "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                    " has PitchBend byte > 127");
                }
                CanonicalEvent bendEv;
                bendEv.kind = EventKind::PitchBend;
                bendEv.tick = scaledTick;
                bendEv.channel = ch1;
                bendEv.value = static_cast<int>(ev.d1) | (static_cast<int>(ev.d2) << 7);
                chState.track.events.push_back(std::move(bendEv));
                chState.hasMusicalEvents = true;
            } else {
                return fail(BridgeError::UnsupportedEvent,
                            "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                " contains unsupported MIDI status " + std::to_string(kind));
            }
        }

        if (!activeNotes.empty()) {
            return fail(BridgeError::UnsupportedEvent,
                        "element '" + src.marker + "' contains unclosed note(s)");
        }

        bool anyMusicalTrack = false;
        for (const auto& [ch1, st] : channels) {
            (void)ch1;
            if (st.hasMusicalEvents) {
                anyMusicalTrack = true;
                break;
            }
        }

        for (auto& [ch1, st] : channels) {
            auto& snd = st.track.sound;

            // Unconditionally enforce NATIVE_SOUND_WRITE_HOLD (even if Program Change was omitted).
            if (isUserBankAddress(st.runningMsb, st.runningLsb)) {
                return fail(BridgeError::UserBankRejected,
                            "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                " rejected under NATIVE_SOUND_WRITE_HOLD (User bank MSB=" +
                                std::to_string(st.runningMsb) + " LSB=" + std::to_string(st.runningLsb) + ")");
            }

            if (st.selectMask != 7u || !isMidiByte(snd.bankMsb) || !isMidiByte(snd.bankLsb) || !isMidiByte(snd.program)) {
                return fail(BridgeError::UnresolvedSoundSelection,
                            "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                " rejected: incomplete or out-of-range tick-0 bank/program selection");
            }

            const bool userBank = isUserBankAddress(snd.bankMsb, snd.bankLsb);
            if (userBank) {
                return fail(BridgeError::UserBankRejected,
                            "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                " rejected under NATIVE_SOUND_WRITE_HOLD (User bank MSB=" +
                                std::to_string(snd.bankMsb) + " LSB=" + std::to_string(snd.bankLsb) + ")");
            }

            if (options.rejectBankRoleMismatch && isBankRoleCrossContaminated(st.track.role, snd.bankMsb)) {
                return fail(BridgeError::BankRoleCrossContamination,
                            "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                " (role " + std::to_string(st.track.role) +
                                ") rejected: Drum/Melodic bank cross-contamination (MSB=" +
                                std::to_string(snd.bankMsb) + ")");
            }

            snd.selectionKnown = true;
            snd.isUserBank = false;

            const uint8_t ch0 = static_cast<uint8_t>(ch1 - 1);
            if (const auto rit = reportTrackByKorgCh.find(ch0); rit != reportTrackByKorgCh.end()) {
                const auto* row = rit->second;
                if (row->target_msb == snd.bankMsb && row->target_lsb == snd.bankLsb && row->target_pc == snd.program) {
                    if (!row->target_sound_name.empty() && row->target_sound_name.size() <= 4096) {
                        snd.soundLabel = row->target_sound_name;
                    }
                    if (!row->target_epistemic_tag.empty() && row->target_epistemic_tag.size() <= 4096) {
                        snd.mappingConfidence = row->target_epistemic_tag;
                    } else if (!row->match_status.empty() && row->match_status.size() <= 4096) {
                        snd.mappingConfidence = row->match_status;
                    }
                }
            }
            if (snd.soundLabel.empty()) {
                snd.soundLabel = "MSB=" + std::to_string(snd.bankMsb) +
                                 ",LSB=" + std::to_string(snd.bankLsb) +
                                 ",PC=" + std::to_string(snd.program);
            }
            if (snd.mappingConfidence.empty()) {
                snd.mappingConfidence = "tick0_korg_smf_select";
            }

            std::stable_sort(st.track.events.begin(), st.track.events.end(),
                             [](const CanonicalEvent& a, const CanonicalEvent& b) {
                                 return a.tick < b.tick;
                             });

            if (options.includeSilentTracks || st.hasMusicalEvents || !anyMusicalTrack) {
                cv.tracks.push_back(std::move(st.track));
                ++totalActiveTracks;
            }
        }

        el.cvs.push_back(std::move(cv));
    }

    // Independent structural validation of KorgStyle.
    const auto korgIssues = exporters::korg::validate(korgStyle);
    if (!korgIssues.empty()) {
        return fail(BridgeError::InvalidKorgStyle, korgIssues.front());
    }

    if (totalActiveTracks == 0) {
        return fail(BridgeError::InvalidKorgStyle, "KorgStyle contains no active style tracks");
    }

    canonical.diagnostics = {
        "CCR-06 bridge: REFERENCE_TRANSLATOR_V1 KorgStyle -> CanonicalStyle at 384 PPQN",
        "Unresolved native fields retained as Unknown: CHORD_TABLE, CV2..CV6, NTT, Wrap, BassInv, GuitarMode, KorgSysExSubtypes",
        "Epistemic status: STRUCTURALLY VALID - NOT VERIFIED ON A PA5X (hardwareVerified=false, l3Status=NOT_TESTED)",
        "NATIVE_SOUND_WRITE_HOLD=ACTIVE (User-bank MSB 120/121 LSB 64..75 rejected fail-closed)"
    };
    if (report.sound_match_stats.unresolved > 0) {
        canonical.diagnostics.push_back(
            "MapReport reported " + std::to_string(report.sound_match_stats.unresolved) + " unresolved track match(es)");
    }

    const auto canonErrors = validateCanonicalStyle(canonical);
    if (!canonErrors.empty()) {
        return fail(BridgeError::CanonicalValidationFailed, canonErrors.front());
    }

    out.diagnostics = canonical.diagnostics;
    out.canonicalStyle = std::move(canonical);
    out.error = BridgeError::None;
    out.message.clear();
    return out;
}

NativeStgBridgeResult exportCanonicalStyleToNativeStg(
    const CanonicalStyle& canonicalStyle,
    const NativeStgBridgeOptions& options) {
    NativeStgBridgeResult out;
    out.summary.emitMode = options.templateBytes.empty()
                               ? NativeStgEmitMode::StructuralBuilder
                               : NativeStgEmitMode::TemplatePatcher;
    stampHonestEpistemicSummary(out.summary);
    out.canonicalStyle = canonicalStyle;
    out.resourceManifest = resolveResourceDependencies(canonicalStyle, options.readOnlyInventory);
    out.resourceManifestJson = formatManifestJson(out.resourceManifest);
    out.resourceManifestText = formatManifestText(out.resourceManifest);

    auto fail = [&](BridgeError err, std::string msg, StgValidationCode valCode = StgValidationCode::Ok) {
        out.error = err;
        out.message = std::move(msg);
        out.validationCode = valCode;
        out.stgBytes.clear();
        out.diagnosticSmfBytes.clear();
        return out;
    };

    // Fail-closed preflight checks on CanonicalStyle before emitting any .stg bytes.
    size_t activeElements = 0;
    size_t activeTracks = 0;
    for (size_t i = 0; i < canonicalStyle.elements.size(); ++i) {
        const auto& el = canonicalStyle.elements[i];
        if (!el.present) continue;
        ++activeElements;

        const std::string elName = kElementMappings[i].name;
        if (el.cvs.size() > 1 || (!el.cvs.empty() && el.cvs[0].cvIndex != 1)) {
            appendUniqueUnresolvedParam(
                out.summary.unresolvedParams,
                {"CV2..CV6", elName,
                 "multi-CV element '" + elName + "' rejected fail-closed; native CV2..CV6 encoding unresolved"});
            return fail(BridgeError::MultiCvUnresolved,
                        "element '" + elName + "' contains unsupported CV2..CV6 (native multi-CV encoding unresolved)");
        }
        if (el.cvs.empty()) {
            return fail(BridgeError::CanonicalValidationFailed,
                        "present element '" + elName + "' has no CVs");
        }

        for (const auto& track : el.cvs[0].tracks) {
            ++activeTracks;
            const auto& snd = track.sound;
            const bool userBank = snd.isUserBank || isUserBankAddress(snd.bankMsb, snd.bankLsb);
            // NATIVE_SOUND_WRITE_HOLD is strictly mandatory and non-disableable.
            if (userBank) {
                return fail(BridgeError::UserBankRejected,
                            "element '" + elName + "' role " + std::to_string(track.role) +
                                " rejected under NATIVE_SOUND_WRITE_HOLD (User bank or isUserBank=true)");
            }
            if (!snd.selectionKnown || !isMidiByte(snd.bankMsb) || !isMidiByte(snd.bankLsb) || !isMidiByte(snd.program)) {
                return fail(BridgeError::UnresolvedSoundSelection,
                            "element '" + elName + "' role " + std::to_string(track.role) +
                                " rejected: unknown or out-of-range bank/program selection");
            }
            if (options.canonical.rejectBankRoleMismatch && isBankRoleCrossContaminated(track.role, snd.bankMsb)) {
                return fail(BridgeError::BankRoleCrossContamination,
                            "element '" + elName + "' role " + std::to_string(track.role) +
                                " rejected: Drum/Melodic bank cross-contamination (MSB=" +
                                std::to_string(snd.bankMsb) + ")");
            }
            for (const auto& ev : track.events) {
                const bool isCcKind =
                    ev.kind == EventKind::ControlChange ||
                    ev.kind == EventKind::Sustain ||
                    ev.kind == EventKind::Expression ||
                    ev.kind == EventKind::Mix;
                if (isCcKind && (ev.controller == 0 || ev.controller == 32)) {
                    return fail(BridgeError::MidClipBankSwitchRejected,
                                "element '" + elName + "' role " + std::to_string(track.role) +
                                    " rejected: in-clip CC0/CC32 bank switch event");
                }
            }
        }
    }

    if (activeElements == 0 || activeTracks == 0) {
        return fail(BridgeError::CanonicalValidationFailed,
                    "CanonicalStyle has no active elements or tracks to emit");
    }

    const auto canonErrors = validateCanonicalStyle(canonicalStyle);
    if (!canonErrors.empty()) {
        return fail(BridgeError::CanonicalValidationFailed, canonErrors.front());
    }

    // NF-09 unified preflight: enforce NF-06 resource dependency resolution and normalize
    // valid factory/GM2 sounds BEFORE template compatibility checks and native .stg emission.
    if (!out.resourceManifest.canEmitNativeStg) {
        if (out.resourceManifest.blockedUserBankCount > 0) {
            return fail(BridgeError::UserBankRejected,
                        "NF-06 resource resolution rejected under NATIVE_SOUND_WRITE_HOLD (" +
                            std::to_string(out.resourceManifest.blockedUserBankCount) + " User-bank track(s))");
        }
        return fail(BridgeError::UnresolvedSoundSelection,
                    "NF-06 resource resolution rejected invalid or unsupported sound selection (" +
                        std::to_string(out.resourceManifest.invalidCount) + " invalid track(s))");
    }

    CanonicalStyle resolvedStyle = canonicalStyle;
    if (!applyResolvedFactorySounds(resolvedStyle, out.resourceManifest)) {
        if (out.resourceManifest.blockedUserBankCount > 0) {
            return fail(BridgeError::UserBankRejected,
                        "NF-06 applyResolvedFactorySounds rejected User-bank track under NATIVE_SOUND_WRITE_HOLD");
        }
        return fail(BridgeError::UnresolvedSoundSelection,
                    "NF-06 applyResolvedFactorySounds failed to normalize factory/GM2 sound selections");
    }

    const auto resolvedCanonErrors = validateCanonicalStyle(resolvedStyle);
    if (!resolvedCanonErrors.empty()) {
        return fail(BridgeError::CanonicalValidationFailed, resolvedCanonErrors.front());
    }
    out.canonicalStyle = resolvedStyle;

    if (!options.templateBytes.empty()) {
        BridgeError tmplErr = BridgeError::None;
        StgValidationCode tmplValCode = StgValidationCode::Ok;
        std::string tmplMsg;
        if (!verifyTemplateStrictCompatibility(options.templateBytes, resolvedStyle, tmplErr, tmplValCode, tmplMsg)) {
            return fail(tmplErr, std::move(tmplMsg), tmplValCode);
        }
    }

    // Always invoke patchStgTemplate with strict=true (never silently omit authored tracks/elements).
    StgBuildResult buildRes = options.templateBytes.empty()
                                  ? buildStructuralStg(resolvedStyle)
                                  : patchStgTemplate(options.templateBytes, resolvedStyle, /*strict=*/true);

    if (!buildRes.ok()) {
        return fail(mapStgBuildError(buildRes.error),
                    buildRes.message.empty() ? "native .stg emission failed" : buildRes.message);
    }

    // Mandatory independent post-emission NF-07 + unconditional HOLD validation before returning ok=true.
    const StgValidationResult validation = validateStgBytes(buildRes.bytes);
    if (!validation.ok()) {
        BridgeError err = BridgeError::StgValidationFailed;
        if (validation.code == StgValidationCode::UserBankRejected) {
            err = (validation.error.find("forbidden native sound artifact") != std::string::npos)
                      ? BridgeError::ForbiddenSoundArtifactDetected
                      : BridgeError::UserBankRejected;
        }
        return fail(err, validation.error, validation.code);
    }

    out.error = BridgeError::None;
    out.message.clear();
    out.validationCode = validation.code;
    out.stgBytes = std::move(buildRes.bytes);
    populateSummaryStats(resolvedStyle, out.summary);
    for (const auto& blocker : buildRes.unresolvedBlockers) {
        appendUniqueString(out.summary.unresolvedBlockers, blocker);
    }
    out.diagnostics = resolvedStyle.diagnostics;
    appendUniqueString(
        out.diagnostics,
        "NF-06 resource resolution: totalActiveTracks=" + std::to_string(out.resourceManifest.totalActiveTracks) +
            " factoryCatalog=" + std::to_string(out.resourceManifest.factoryCatalogCount) +
            " gm2Fallback=" + std::to_string(out.resourceManifest.gm2FallbackCount) +
            " blockedUserBank=" + std::to_string(out.resourceManifest.blockedUserBankCount) +
            " invalid=" + std::to_string(out.resourceManifest.invalidCount));
    return out;
}

NativeStgBridgeResult exportKorgStyleToNativeStg(
    const KorgStyle& korgStyle,
    const MapReport& report,
    const NativeStgBridgeOptions& options) {
    CanonicalBridgeResult canonRes = buildCanonicalStyleFromKorgStyle(korgStyle, report, options.canonical);
    if (!canonRes.ok()) {
        NativeStgBridgeResult failed;
        failed.error = canonRes.error;
        failed.message = canonRes.message;
        failed.summary.emitMode = options.templateBytes.empty()
                                      ? NativeStgEmitMode::StructuralBuilder
                                      : NativeStgEmitMode::TemplatePatcher;
        stampHonestEpistemicSummary(failed.summary);
        for (const auto& up : canonRes.unresolvedParams) {
            appendUniqueUnresolvedParam(failed.summary.unresolvedParams, up);
        }
        failed.diagnostics = canonRes.diagnostics;
        failed.resourceManifestJson = formatManifestJson(failed.resourceManifest);
        failed.resourceManifestText = formatManifestText(failed.resourceManifest);
        failed.stgBytes.clear();
        return failed;
    }

    NativeStgBridgeResult out = exportCanonicalStyleToNativeStg(canonRes.canonicalStyle, options);
    for (const auto& up : canonRes.unresolvedParams) {
        appendUniqueUnresolvedParam(out.summary.unresolvedParams, up);
    }
    for (const auto& diag : canonRes.diagnostics) {
        appendUniqueString(out.diagnostics, diag);
    }

    if (out.ok() && options.emitDiagnosticSmf) {
        auto smfRes = exporters::korg::write(korgStyle);
        if (smfRes.ok) {
            out.diagnosticSmfBytes = std::move(smfRes.bytes);
        } else {
            appendUniqueString(out.diagnostics, "Diagnostic SMF serialization skipped: " + smfRes.error);
        }
    }

    return out;
}

} // namespace ai_arranger::media::panative
