#include "stg_decode.h"
#include "track_params.h"

#include <deque>

#include <cmath>
#include <cstdlib>
#include <algorithm>
#include <map>

#include "media/panative/root_tree.h"
#include "media/panative/stg_xml.h"

namespace research::phase1 {
using namespace ai_arranger::media::panative;
using roottree::Node;

namespace {
const char* kRoles[] = {"Bass", "Drum", "Perc", "Acc1", "Acc2", "Acc3", "Acc4", "Acc5"};

const Node* child(const Node& n, const std::string& name) {
    for (const auto& c : n.children)
        if (c.name == name) return &c;
    return nullptr;
}

bool xmlOf(const Node* leaf, stgxml::Element& e) {
    if (!leaf || leaf->kind != Node::Leaf) return false;
    stgxml::Parser p(leaf->payload);
    return p.parse(e);
}

const stgxml::Element* find(const stgxml::Element& e, const std::string& name) {
    if (e.name == name) return &e;
    for (const auto& c : e.children)
        if (const auto* r = find(c, name)) return r;
    return nullptr;
}

void collect(const stgxml::Element& e, const std::string& name, std::vector<const stgxml::Element*>& out) {
    if (e.name == name) out.push_back(&e);
    for (const auto& c : e.children) collect(c, name, out);
}

struct Smf {
    std::vector<std::vector<std::pair<uint32_t, std::string>>> tracks;  // (absolute tick, raw event bytes)
    std::vector<uint32_t> ends;
    int division = 0, format = -1;
};

bool vlq(const std::string& s, size_t& i, size_t end, uint32_t& v) {
    v = 0;
    for (int k = 0; k < 4; ++k) {
        if (i >= end) return false;
        const uint8_t b = static_cast<uint8_t>(s[i++]);
        v = (v << 7) | (b & 0x7f);
        if (!(b & 0x80)) return true;
    }
    return false;
}

bool parseSmf(const std::string& s, Smf& out, std::string& err) {
    auto be = [&](size_t i, int n) { uint32_t v = 0; for (int k = 0; k < n; ++k) v = (v << 8) | uint8_t(s[i + k]); return v; };
    if (s.size() < 14 || s.compare(0, 4, "MThd") != 0 || be(4, 4) != 6) { err = "bad MThd"; return false; }
    out.format = int(be(8, 2));
    const uint32_t ntr = be(10, 2);
    out.division = int(be(12, 2));
    size_t i = 14;
    for (uint32_t t = 0; t < ntr; ++t) {
        if (i + 8 > s.size() || s.compare(i, 4, "MTrk") != 0) { err = "bad MTrk"; return false; }
        const size_t len = be(i + 4, 4), start = i + 8, end = start + len;
        if (end > s.size()) { err = "track overruns file"; return false; }
        std::vector<std::pair<uint32_t, std::string>> evs;
        uint32_t tick = 0;
        uint8_t running = 0;
        size_t j = start;
        bool eot = false;
        while (j < end) {
            uint32_t d;
            if (!vlq(s, j, end, d)) { err = "bad delta"; return false; }
            tick += d;
            if (j >= end) { err = "truncated event"; return false; }
            uint8_t st = uint8_t(s[j]);
            if (st == 0xff) {
                if (j + 2 > end) { err = "truncated meta"; return false; }
                const uint8_t type = uint8_t(s[j + 1]);
                size_t k = j + 2;
                uint32_t ml;
                if (!vlq(s, k, end, ml) || k + ml > end) { err = "bad meta length"; return false; }
                if (type == 0x2f) { eot = true; out.ends.push_back(tick); j = k + ml; break; }
                evs.push_back({tick, s.substr(j, k + ml - j)});
                j = k + ml;
            } else if (st == 0xf0 || st == 0xf7) {
                size_t k = j + 1;
                uint32_t ml;
                if (!vlq(s, k, end, ml) || k + ml > end) { err = "bad sysex length"; return false; }
                evs.push_back({tick, s.substr(j, k + ml - j)});
                j = k + ml;
            } else {
                size_t k = j;
                if (st & 0x80) { running = st; ++k; } else if (!running) { err = "running status without status"; return false; } else st = running;
                const int n = ((st & 0xf0) == 0xc0 || (st & 0xf0) == 0xd0) ? 1 : 2;
                if (k + n > end) { err = "truncated channel event"; return false; }
                std::string ev(1, char(st));
                ev += s.substr(k, n);
                evs.push_back({tick, ev});
                j = k + n;
            }
        }
        if (!eot) { err = "missing end of track"; return false; }
        out.tracks.push_back(std::move(evs));
        i = end;
    }
    return true;
}
}  // namespace

DecodeResult decodeStg(const std::string& bytes) {
    DecodeResult r;
    auto fail = [&](const std::string& m) { r.ok = false; r.error = m; return r; };
    const auto tree = roottree::parse(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
    if (!tree.ok) return fail("root tree: " + tree.error);
    CanonicalStyle& st = r.style;
    st.identity.clear();
    st.provenance.clear();
    st.source = SourceKind::Unknown;

    stgxml::Element stage;
    if (!xmlOf(child(tree.root, "StageDescription.xml"), stage)) return fail("StageDescription.xml missing or bad");
    if (const auto* t = find(stage, "Tempo"); t && stgxml::attr(*t, "value")) st.tempoBpm = std::strtod(stgxml::attr(*t, "value")->c_str(), nullptr);
    else return fail("Stage Tempo missing");
    if (const auto* sg = find(stage, "Signature"); sg && stgxml::attr(*sg, "value")) {
        const std::string v = *stgxml::attr(*sg, "value");
        const auto slash = v.find('/');
        if (slash == std::string::npos) return fail("bad Signature");
        st.defaultMeter.numerator = std::atoi(v.substr(0, slash).c_str());
        st.defaultMeter.denominator = std::atoi(v.substr(slash + 1).c_str());
    } else return fail("Stage Signature missing");

    const Node* main = child(tree.root, "Main.ssn");
    const Node* song = main ? child(*main, "SongStyle1.scn") : nullptr;
    if (!song) return fail("SongStyle1.scn missing");
    const Node* stc = nullptr;
    for (const auto& c : song->children)
        if (c.name.size() > 4 && c.name.compare(c.name.size() - 4, 4, ".stc") == 0) stc = &c;
    if (!stc) return fail("StyleClip .stc missing");
    st.identity = stc->name.substr(0, stc->name.size() - 4);
    const Node* ses = child(*stc, "Main.ssn");
    if (!ses) return fail("style session missing");

    for (size_t i = 0; i < kElementMappings.size(); ++i) {
        CanonicalElement& el = st.elements[i];
        el = CanonicalElement{};
        const Node* scene = child(*ses, std::string(kElementMappings[i].name) + ".scn");
        if (!scene) return fail(std::string("scene missing: ") + kElementMappings[i].name);
        stgxml::Element sd;
        if (!xmlOf(child(*scene, "SceneDescription.xml"), sd)) return fail("SceneDescription bad");
        if (const auto* ts = find(sd, "TimeSignature")) {
            unsigned num = 0, den = 0;
            if (!stgxml::number(*ts, "numerator", num) || !stgxml::number(*ts, "denominator", den) || den > 7) return fail("bad TimeSignature");
            el.meter.numerator = int(num);
            el.meter.denominator = 1 << den;
        }
        CanonicalCv cv;
        cv.cvIndex = 1;
        std::vector<const stgxml::Element*> resources;
        collect(sd, "RESOURCE", resources);
        for (const auto* rp : resources) {
            const auto& res = *rp;
            if (!stgxml::equals(res, "type", "PadClip")) continue;
            unsigned role = 0;
            const auto* nm = stgxml::attr(res, "name");
            if (!nm || !stgxml::number(res, "track", role) || role < 1 || role > 8) return fail("bad RESOURCE");
            if (*nm != std::string(kRoles[role - 1]) + ".pdc") r.notes.push_back("pad name/role mismatch: " + *nm);
            const Node* pad = child(*scene, *nm);
            if (!pad) return fail("pad missing: " + *nm);
            stgxml::Element cd;
            if (!xmlOf(child(*pad, "ClipDescription.xml"), cd)) return fail("pad ClipDescription bad");
            if (const auto* lp = find(cd, "Loop")) {
                unsigned len = 0, number = 0;
                if (!stgxml::number(*lp, "length", len) || !stgxml::number(*lp, "number", number)) return fail("bad Loop");
                el.bars = int(len);
                el.loop = number == 0;
                el.oneShot = number != 0;
            } else return fail("Loop missing");
            const Node* mid = child(*pad, "Main.mid");
            if (!mid) return fail("Main.mid missing");
            Smf smf;
            std::string err;
            if (!parseSmf(mid->payload, smf, err)) return fail("SMF: " + err);
            if (smf.division != 384) return fail("division not 384");
            st.ppqn = smf.division;
            CanonicalTrack tr;
            tr.role = int(role);
            if (std::string perr; !readTrackParams(child(*pad, "ClipDescription.xml")->payload, tr, perr)) return fail("track params: " + perr);
            int msb = -1, lsb = -1, pc = -1;
            // pitch -> indices of sounding notes in tr.events, oldest first. Real Pa5X files re-strike a sounding pitch
            // (L2: 11 of 12 files), so a note-off ends the oldest open note of that pitch (first in, first out).
            std::map<int, std::deque<size_t>> open;
            for (size_t k = 0; k < smf.tracks.size(); ++k) {
                for (const auto& [tick, ev] : smf.tracks[k]) {
                    const uint8_t s0 = uint8_t(ev[0]);
                    if (s0 == 0xff || s0 == 0xf0 || s0 == 0xf7) {
                        if (s0 != 0xff) r.notes.push_back(std::string(kElementMappings[i].name) + "/" + *nm + ": SysEx not represented");
                        continue;
                    }
                    const int hi = s0 & 0xf0, d1 = uint8_t(ev[1]), d2 = ev.size() > 2 ? uint8_t(ev[2]) : 0;
                    if (k == 0) {
                        if (hi == 0xb0 && d1 == 0) msb = d2;
                        else if (hi == 0xb0 && d1 == 32) lsb = d2;
                        else if (hi == 0xc0) pc = d1;
                        else r.notes.push_back("unexpected channel event in header track");
                        continue;
                    }
                    if (k > 1) { r.notes.push_back("extra SMF track not represented (possible CV>1)"); continue; }
                    if (hi == 0x90 && d2 > 0) {
                        // Record the note at its note-on so same-tick order matches the SMF (and the writer's input order).
                        CanonicalEvent e;
                        e.kind = EventKind::Note;
                        e.tick = tick;
                        e.pitch = d1;
                        e.velocity = d2;
                        e.channel = 1;
                        open[d1].push_back(tr.events.size());
                        tr.events.push_back(e);
                    } else if (hi == 0x80 || (hi == 0x90 && d2 == 0)) {
                        auto it = open.find(d1);
                        if (it == open.end() || it->second.empty()) return fail("note off without note on");
                        auto& e = tr.events[it->second.front()];
                        e.duration = int64_t(tick) - e.tick;
                        if (e.duration <= 0) return fail("zero-length note");
                        it->second.pop_front();
                        if (it->second.empty()) open.erase(it);
                    } else if (hi == 0xb0) {
                        CanonicalEvent e;
                        e.kind = EventKind::ControlChange;
                        e.tick = tick;
                        e.controller = d1;
                        e.value = d2;
                        tr.events.push_back(e);
                    } else if (hi == 0xe0) {
                        CanonicalEvent e;
                        e.kind = EventKind::PitchBend;
                        e.tick = tick;
                        e.value = d1 | (d2 << 7);
                        tr.events.push_back(e);
                    } else {
                        r.notes.push_back("channel event not represented");
                    }
                }
            }
            if (!open.empty()) return fail("hanging note");
            if (msb < 0 || lsb < 0 || pc < 0) return fail("sound select incomplete");
            tr.sound.bankMsb = msb;
            tr.sound.bankLsb = lsb;
            tr.sound.program = pc;
            tr.sound.selectionKnown = true;
            if (!smf.ends.empty()) {
                el.loopStart = 0;
                el.loopEnd = smf.ends.back();
            }
            cv.tracks.push_back(std::move(tr));
        }
        if (!cv.tracks.empty()) {
            el.present = true;
            el.cvs.push_back(std::move(cv));
        }
    }
    r.ok = true;
    return r;
}
}  // namespace research::phase1
