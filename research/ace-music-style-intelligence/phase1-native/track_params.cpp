#include "track_params.h"

#include "media/panative/root_tree.h"
#include "media/panative/stg_xml.h"

namespace research::phase1 {
using namespace ai_arranger::media::panative;
using roottree::Node;

namespace {
const char* kRoleNames[] = {"Bass", "Drum", "Perc", "Acc1", "Acc2", "Acc3", "Acc4", "Acc5"};
// Root spellings seen in L2: C D Eb E F Fs A. The others follow the same pattern but are UNVERIFIED, so refused.
const char* kRootName[12] = {"C", nullptr, "D", "Eb", "E", "F", "Fs", "G", nullptr, "A", nullptr, "B"};
// Canonical chord names -> the names Pa5X uses in CHORD_TABLE / ORIGINAL_CHORD (same mapping as the repo's
// stg_template_audit normalizer, restricted to the 24 names the Pa5X chord table holds).
std::string pa5xChord(const std::string& c) {
    static const std::pair<const char*, const char*> m[] = {
        {"Major", "Maj"}, {"Maj", "Maj"}, {"Major7", "Maj7"}, {"Maj7", "Maj7"}, {"Major6", "Maj6"}, {"Maj6", "Maj6"},
        {"Minor", "Min"}, {"Min", "Min"}, {"Minor7", "Min7"}, {"Min7", "Min7"}, {"Minor6", "Min6"}, {"Min6", "Min6"},
        {"Min7b5", "Min7b5"}, {"Minmaj7", "Minmaj7"}, {"Dom7", "Dom7"}, {"Dominant7", "Dom7"}, {"Dom7b5", "Dom7b5"},
        {"Dom7sus4", "Dom7sus4"}, {"Dim", "Dim"}, {"Dim7", "Dim7"}, {"Dimmaj7", "Dimmaj7"}, {"Aug", "Aug"}, {"Aug7", "Aug7"},
        {"Augmaj7", "Augmaj7"}, {"Sus2", "Sus2"}, {"Sus4", "Sus4"}, {"Maj7b5", "Maj7b5"}, {"Maj7sus4", "Maj7sus4"},
        {"Majb5", "Majb5"}, {"MajNo3", "MajNo3"}, {"MajNo3No5", "MajNo3No5"}};
    for (auto& [k, v] : m) if (c == k) return v;
    return {};
}
Node* child(Node& n, const std::string& name) {
    for (auto& c : n.children) if (c.name == name) return &c;
    return nullptr;
}
std::string line(const std::string& tag, const std::vector<std::pair<std::string, std::string>>& a) {
    std::string o = "    <" + tag;
    for (auto& [k, v] : a) o += " " + k + "=\"" + v + "\"";
    return o + " />\n";
}
}  // namespace

TrackParamPatch writeTrackParams(const std::string& stg, const CanonicalStyle& s, bool writeOriginalChord) {
    TrackParamPatch r;
    auto tree = roottree::parse(reinterpret_cast<const uint8_t*>(stg.data()), stg.size());
    if (!tree.ok) { r.findings.push_back("input is not a Root tree: " + tree.error); return r; }
    Node* main = child(tree.root, "Main.ssn");
    Node* song = main ? child(*main, "SongStyle1.scn") : nullptr;
    Node* stc = nullptr;
    if (song) for (auto& c : song->children) if (c.name.size() > 4 && c.name.compare(c.name.size() - 4, 4, ".stc") == 0) stc = &c;
    Node* ses = stc ? child(*stc, "Main.ssn") : nullptr;
    if (!ses) { r.findings.push_back("style session not found"); return r; }

    for (size_t i = 0; i < s.elements.size(); ++i) {
        const auto& el = s.elements[i];
        if (!el.present) continue;
        const std::string elName = kElementMappings[i].name;
        Node* scene = child(*ses, elName + ".scn");
        if (!scene) { r.findings.push_back(elName + ": scene not found"); continue; }
        for (const auto& cv : el.cvs) {
            const bool cv1 = cv.cvIndex == 1;
            for (const auto& t : cv.tracks) {
                const std::string where = elName + " CV" + std::to_string(cv.cvIndex) + " role " + std::to_string(t.role);
                std::string add;
                int values = 0;
                auto bad = [&](const std::string& m) { r.findings.push_back(where + ": " + m); };
                for (auto [nm, p] : {std::pair{"chordFollow", &t.chordFollow}, {"bassInv", &t.bassInv}, {"guitarMode", &t.guitarMode}})
                    if (p->state == Knowledge::Known) bad(std::string(nm) + " has no verified place in a real Pa5X file yet");
                const bool drumLike = t.role == 2 || t.role == 3;  // L2: Drum/Perc PadClips carry none of these
                const bool anyPad = t.ntt.state == Knowledge::Known || t.ntr.state == Knowledge::Known || t.wrap.state == Knowledge::Known ||
                                    t.retrigger.state == Knowledge::Known || t.limitLow.state == Knowledge::Known || t.limitHigh.state == Knowledge::Known;
                if (anyPad && drumLike) { bad("Drum/Perc tracks carry no NTT/NTR/key range/wrap/retrigger in real files"); continue; }
                if (anyPad && !cv1) { bad("only CV1 is written by the structural writer"); continue; }
                if (t.retrigger.state == Knowledge::Known) {
                    if (t.retrigger.value < 1 || t.retrigger.value > 2) bad("retrigger must be 1 or 2 (values seen in real files)");
                    else { add += line("ReTrigger", {{"mode", std::to_string(t.retrigger.value)}}); ++values; }
                }
                const bool lo = t.limitLow.state == Knowledge::Known, hi = t.limitHigh.state == Knowledge::Known;
                if (lo != hi) bad("key range needs both limitLow and limitHigh");
                else if (lo) {
                    if (t.limitLow.value < 0 || t.limitHigh.value > 127 || t.limitLow.value > t.limitHigh.value) bad("key range must be 0 <= low <= high <= 127");
                    else {
                        add += line("KeyRange", {{"enabled", "true"}}) + line("KeyLow", {{"value", std::to_string(t.limitLow.value)}}) +
                               line("KeyHigh", {{"value", std::to_string(t.limitHigh.value)}});
                        values += 2;
                    }
                }
                if (t.wrap.state == Knowledge::Known) {
                    if (t.wrap.value < 2 || t.wrap.value > 11) bad("wrap must be 2..11 (range seen in real files)");
                    else { add += line("WrapAroundDegree", {{"value", std::to_string(t.wrap.value)}}); ++values; }
                }
                if (t.ntt.state == Knowledge::Known) {
                    if (t.ntt.value < 0 || t.ntt.value > 3) bad("ntt must be 0..3");
                    else { add += line("NTT", {{"value", std::to_string(t.ntt.value)}}); ++values; }
                }
                if (t.ntr.state == Knowledge::Known) {
                    if (t.ntr.value < 0 || t.ntr.value > 1) bad("ntr must be 0 or 1");
                    else { add += line("NTR", {{"value", std::to_string(t.ntr.value)}}); ++values; }
                }
                if (writeOriginalChord && cv1 && !drumLike) {
                    const std::string ch = pa5xChord(cv.referenceChord);
                    const char* root = cv.referenceRoot >= 0 && cv.referenceRoot < 12 ? kRootName[cv.referenceRoot] : nullptr;
                    if (!root) bad("reference root " + std::to_string(cv.referenceRoot) + " has no verified Pa5X spelling");
                    else if (ch.empty()) bad("reference chord " + cv.referenceChord + " has no Pa5X name");
                    else { add += "    <ORIGINAL_CHORD>\n      <CV1 root=\"" + std::string(root) + "\" chord=\"" + ch + "\" />\n    </ORIGINAL_CHORD>\n"; ++values; }
                }
                if (add.empty()) continue;
                Node* pad = child(*scene, std::string(kRoleNames[t.role - 1]) + ".pdc");
                Node* desc = pad ? child(*pad, "ClipDescription.xml") : nullptr;
                if (!desc) { bad("PadClip ClipDescription.xml not found"); continue; }
                const std::string anchor = "    <CHORD_TABLE>\n";
                const auto at = desc->payload.find(anchor);
                if (at == std::string::npos || desc->payload.find("<NTT") != std::string::npos) { bad("unexpected PadClip description layout"); continue; }
                desc->payload.insert(at, add);
                ++r.tracksWritten;
                r.valuesWritten += values;
            }
        }
    }
    if (!r.findings.empty()) return r;
    std::string err;
    if (!roottree::write(tree.root, r.bytes, err)) { r.findings.push_back("write failed: " + err); r.bytes.clear(); return r; }
    r.ok = true;
    return r;
}

bool readTrackParams(const std::string& xml, CanonicalTrack& t, std::string& err) {
    stgxml::Element e;
    stgxml::Parser p(xml);
    if (!p.parse(e)) { err = "bad ClipDescription"; return false; }
    const stgxml::Element* params = nullptr;
    for (const auto& c : e.children) if (c.name == "PARAMS") params = &c;
    if (!params) return true;
    auto num = [&](const stgxml::Element& x, const char* key, Parameter& out) {
        const auto* v = stgxml::attr(x, key);
        if (!v) { err = x.name + " without " + key; return false; }
        try { size_t used = 0; int n = std::stoi(*v, &used); if (used != v->size()) throw 0; out = {Knowledge::Known, n}; }
        catch (...) { err = x.name + " bad number"; return false; }
        return true;
    };
    bool range = false;
    for (const auto& c : params->children) {
        if (c.name == "NTT" && !num(c, "value", t.ntt)) return false;
        if (c.name == "NTR" && !num(c, "value", t.ntr)) return false;
        if (c.name == "WrapAroundDegree" && !num(c, "value", t.wrap)) return false;
        if (c.name == "ReTrigger" && !num(c, "mode", t.retrigger)) return false;
        if (c.name == "KeyRange") range = stgxml::equals(c, "enabled", "true");
        if (c.name == "KeyLow" && !num(c, "value", t.limitLow)) return false;
        if (c.name == "KeyHigh" && !num(c, "value", t.limitHigh)) return false;
    }
    if (!range) { t.limitLow = {}; t.limitHigh = {}; }
    return true;
}
}  // namespace research::phase1
