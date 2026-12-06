#pragma once
#include <cctype>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace ai_arranger::media::panative::stgxml {

struct ContentNode {
    bool isElement = false;
    size_t childIndex = 0; // Index into Element::children when isElement == true
    std::string text;      // Decoded text segment when isElement == false
};

struct Element {
    std::string name;
    std::map<std::string, std::string> attrs;
    std::vector<Element> children;
    bool hasNonWhitespaceText = false;
    std::string text;
    std::vector<ContentNode> content; // Ordered mixed sequence interleaving text runs and child elements
};

class Parser {
    const std::string& s;
    size_t pos = 0, nodes = 0, attrs = 0;

    bool starts(const char* p) const {
        return s.compare(pos, std::char_traits<char>::length(p), p) == 0;
    }
    static bool space(char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    }
    void ws() {
        while (pos < s.size() && space(s[pos])) {
            ++pos;
        }
    }
    static bool first(unsigned char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == ':';
    }
    static bool rest(unsigned char c) {
        return first(c) || (c >= '0' && c <= '9') || c == '-' || c == '.';
    }
    bool name(std::string& out) {
        if (pos >= s.size() || !first(s[pos])) {
            return false;
        }
        size_t begin = pos++;
        while (pos < s.size() && rest(s[pos])) {
            ++pos;
        }
        out = s.substr(begin, pos - begin);
        return true;
    }
    bool reference(std::string& out) {
        if (s[pos++] != '&') {
            return false;
        }
        const auto end = s.find(';', pos);
        if (end == std::string::npos || end - pos > 12) {
            return false;
        }
        const auto entity = s.substr(pos, end - pos);
        pos = end + 1;
        if (entity == "amp") {
            out += '&';
        } else if (entity == "lt") {
            out += '<';
        } else if (entity == "gt") {
            out += '>';
        } else if (entity == "quot") {
            out += '\"';
        } else if (entity == "apos") {
            out += '\'';
        } else if (!entity.empty() && entity[0] == '#') {
            size_t i = 1;
            unsigned base = 10;
            if (i < entity.size() && entity[i] == 'x') {
                base = 16;
                ++i;
            }
            if (i == entity.size()) {
                return false;
            }
            uint32_t value = 0;
            for (; i < entity.size(); ++i) {
                char c = entity[i];
                unsigned digit = c >= '0' && c <= '9' ? unsigned(c - '0')
                               : c >= 'a' && c <= 'f' ? unsigned(c - 'a' + 10)
                               : c >= 'A' && c <= 'F' ? unsigned(c - 'A' + 10)
                                                      : 99;
                if (digit >= base || value > (0x10ffff - digit) / base) {
                    return false;
                }
                value = value * base + digit;
            }
            if (!value || (value < 32 && value != 9 && value != 10 && value != 13) ||
                value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff) ||
                value == 0xfffe || value == 0xffff) {
                return false;
            }
            if (value < 128) {
                out += char(value);
            } else if (value < 2048) {
                out += char(0xc0 | (value >> 6));
                out += char(0x80 | (value & 63));
            } else if (value < 65536) {
                out += char(0xe0 | (value >> 12));
                out += char(0x80 | ((value >> 6) & 63));
                out += char(0x80 | (value & 63));
            } else {
                out += char(0xf0 | (value >> 18));
                out += char(0x80 | ((value >> 12) & 63));
                out += char(0x80 | ((value >> 6) & 63));
                out += char(0x80 | (value & 63));
            }
        } else {
            return false;
        }
        return true;
    }
    bool misc() {
        if (starts("<!--")) {
            const auto end = s.find("-->", pos + 4);
            if (end == std::string::npos || s.find("--", pos + 4) != end) {
                return false;
            }
            pos = end + 3;
            return true;
        }
        if (starts("<?")) {
            const auto start = pos;
            pos += 2;
            std::string target;
            if (!name(target)) {
                return false;
            }
            const auto end = s.find("?>", pos);
            if (end == std::string::npos || (pos != end && !space(s[pos]))) {
                return false;
            }
            if (target == "xml") {
                if (start != 0) {
                    return false;
                }
                unsigned order = 0;
                bool version = false;
                while (pos < end) {
                    const size_t before = pos;
                    ws();
                    if (pos == end) {
                        break;
                    }
                    if (pos == before || pos > end) {
                        return false;
                    }
                    std::string key;
                    if (!name(key)) {
                        return false;
                    }
                    ws();
                    if (pos >= end || s[pos++] != '=') {
                        return false;
                    }
                    ws();
                    if (pos >= end || (s[pos] != '\'' && s[pos] != '\"')) {
                        return false;
                    }
                    char quote = s[pos++];
                    size_t begin = pos;
                    while (pos < end && s[pos] != quote) {
                        ++pos;
                    }
                    if (pos >= end) {
                        return false;
                    }
                    auto value = s.substr(begin, pos - begin);
                    ++pos;
                    if (key == "version" && order == 0 && value == "1.0") {
                        version = true;
                        order = 1;
                    } else if (key == "encoding" && order == 1 && (value == "utf-8" || value == "UTF-8")) {
                        order = 2;
                    } else if (key == "standalone" && (order == 1 || order == 2) && (value == "yes" || value == "no")) {
                        order = 3;
                    } else {
                        return false;
                    }
                }
                if (!version) {
                    return false;
                }
            } else if (target.size() == 3 && (target[0] == 'x' || target[0] == 'X') &&
                       (target[1] == 'm' || target[1] == 'M') &&
                       (target[2] == 'l' || target[2] == 'L')) {
                return false;
            }
            pos = end + 2;
            return true;
        }
        return false;
    }
    bool element(Element& e, int depth) {
        if (depth > 64 || ++nodes > 65536 || pos >= s.size() || s[pos++] != '<' || !name(e.name)) {
            return false;
        }
        while (true) {
            const size_t before = pos;
            ws();
            if (pos >= s.size()) {
                return false;
            }
            if (starts("/>")) {
                pos += 2;
                return true;
            }
            if (s[pos] == '>') {
                ++pos;
                break;
            }
            if (pos == before || ++attrs > 262144 || e.attrs.size() >= 256) {
                return false;
            }
            std::string key, value;
            if (!name(key)) {
                return false;
            }
            ws();
            if (pos >= s.size() || s[pos++] != '=') {
                return false;
            }
            ws();
            if (pos >= s.size() || (s[pos] != '\'' && s[pos] != '\"')) {
                return false;
            }
            char quote = s[pos++];
            while (pos < s.size() && s[pos] != quote) {
                unsigned char c = s[pos];
                if (c == '<' || (c < 32 && !space(char(c)))) {
                    return false;
                }
                if (c == '&') {
                    if (!reference(value)) {
                        return false;
                    }
                } else {
                    value += s[pos++];
                }
            }
            if (pos >= s.size()) {
                return false;
            }
            ++pos;
            if (!e.attrs.emplace(key, value).second) {
                return false;
            }
        }
        while (pos < s.size()) {
            if (starts("</")) {
                pos += 2;
                std::string closing;
                if (!name(closing) || closing != e.name) {
                    return false;
                }
                ws();
                if (pos >= s.size() || s[pos++] != '>') {
                    return false;
                }
                return true;
            }
            if (starts("<!--") || starts("<?")) {
                if (!misc()) {
                    return false;
                }
                continue;
            }
            if (s[pos] == '<') {
                Element child;
                if (!element(child, depth + 1)) {
                    return false;
                }
                const size_t childIdx = e.children.size();
                e.children.push_back(std::move(child));
                e.content.push_back({true, childIdx, {}});
                continue;
            }
            if (s[pos] == '&') {
                std::string decoded;
                if (!reference(decoded)) {
                    return false;
                }
                for (char ch : decoded) {
                    if (!space(ch)) {
                        e.hasNonWhitespaceText = true;
                        break;
                    }
                }
                e.text += decoded;
                if (e.content.empty() || e.content.back().isElement) {
                    e.content.push_back({false, 0, decoded});
                } else {
                    e.content.back().text += decoded;
                }
            } else {
                if (starts("]]>")) {
                    return false;
                }
                unsigned char c = s[pos++];
                if (c < 32 && !space(char(c))) {
                    return false;
                }
                const char ch = static_cast<char>(c);
                if (!space(ch)) {
                    e.hasNonWhitespaceText = true;
                }
                e.text += ch;
                if (e.content.empty() || e.content.back().isElement) {
                    e.content.push_back({false, 0, std::string(1, ch)});
                } else {
                    e.content.back().text += ch;
                }
            }
        }
        return false;
    }

public:
    explicit Parser(const std::string& input) : s(input) {}
    bool parse(Element& e) {
        if (s.size() > 16 * 1024 * 1024 || s.find('\0') != std::string::npos) {
            return false;
        }
        for (size_t i = 0; i < s.size();) {
            const unsigned char c = s[i++];
            uint32_t cp = c;
            unsigned extra = 0;
            if (c >= 0xc2 && c <= 0xdf) {
                cp = c & 31;
                extra = 1;
            } else if (c >= 0xe0 && c <= 0xef) {
                cp = c & 15;
                extra = 2;
            } else if (c >= 0xf0 && c <= 0xf4) {
                cp = c & 7;
                extra = 3;
            } else if (c >= 0x80) {
                return false;
            }
            if (i + extra > s.size()) {
                return false;
            }
            for (unsigned j = 0; j < extra; ++j) {
                unsigned char d = s[i++];
                if ((d & 0xc0) != 0x80) {
                    return false;
                }
                cp = (cp << 6) | (d & 63);
            }
            if ((extra == 1 && cp < 0x80) || (extra == 2 && cp < 0x800) || (extra == 3 && cp < 0x10000) ||
                cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff) ||
                (cp < 32 && cp != 9 && cp != 10 && cp != 13) ||
                (cp & 0xffff) == 0xfffe || (cp & 0xffff) == 0xffff) {
                return false;
            }
        }
        ws();
        while (starts("<?") || starts("<!--")) {
            if (!misc()) {
                return false;
            }
            ws();
        }
        if (!element(e, 1)) {
            return false;
        }
        ws();
        while (starts("<?") || starts("<!--")) {
            if (!misc()) {
                return false;
            }
            ws();
        }
        return pos == s.size();
    }
};

inline const std::string* attr(const Element& e, const std::string& key) {
    auto i = e.attrs.find(key);
    return i == e.attrs.end() ? nullptr : &i->second;
}

inline bool number(const Element& e, const std::string& key, unsigned& value) {
    const auto* s = attr(e, key);
    if (!s || s->empty()) {
        return false;
    }
    value = 0;
    for (char c : *s) {
        if (c < '0' || c > '9' || value > (0xffffffffu - unsigned(c - '0')) / 10) {
            return false;
        }
        value = value * 10 + unsigned(c - '0');
    }
    return true;
}

inline bool equals(const Element& e, const std::string& key, const std::string& value) {
    const auto* v = attr(e, key);
    return v && *v == value;
}

} // namespace ai_arranger::media::panative::stgxml
