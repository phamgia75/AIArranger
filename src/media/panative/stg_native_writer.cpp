#include "media/panative/stg_native_writer.h"
#include "media/panative/kst_builders.h"
#include "media/panative/kst_closure.h"
#include "media/panative/stg_pipeline_internal.h"
#include "media/panative/stg_validator.h"
#include "media/panative/stg_xml.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <locale>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace ai_arranger::media::panative {
namespace {

using namespace build;
using roottree::Node;

const char* kTrackRoleNames[] = {"Bass", "Drum", "Perc", "Acc1", "Acc2", "Acc3", "Acc4", "Acc5"};

std::string formatCanonicalTempoBpm(double bpm) {
    std::ostringstream o;
    o.imbue(std::locale::classic());
    const double rounded = std::round(bpm);
    if (std::fabs(bpm - rounded) < 1e-6) {
        o << static_cast<long long>(rounded);
    } else {
        o << std::fixed << std::setprecision(2) << bpm;
    }
    return o.str();
}

StgBuildResult fail(StgBuildError e, const std::string& s) {
    StgBuildResult r;
    r.error = e;
    r.message = sanitizeDiagnosticText(s, 384u);
    return r;
}

StgBuildResult preflight(const CanonicalStyle& s) {
    for (const auto& el : s.elements) {
        if (!el.present) {
            continue;
        }
        if (el.cvs.size() > 1u || (!el.cvs.empty() && el.cvs[0].cvIndex != 1)) {
            return fail(StgBuildError::UnresolvedMultiCvNativeEncoding, "native CV mapping unresolved");
        }
        for (const auto& cv : el.cvs) {
            for (const auto& t : cv.tracks) {
                if (t.sound.isUserBank ||
                    ((t.sound.bankMsb == 120 || t.sound.bankMsb == 121) &&
                     t.sound.bankLsb >= 64 && t.sound.bankLsb <= 75)) {
                    return fail(StgBuildError::UserBankRejected, "native sound write hold");
                }
                if (!t.sound.selectionKnown) {
                    return fail(StgBuildError::UnresolvedSoundSelection, "sound bank and program are unresolved");
                }
            }
        }
    }
    const auto errors = validateCanonicalStyle(s);
    if (!errors.empty()) {
        return fail(StgBuildError::InvalidCanonicalStyle, errors.front());
    }
    return {};
}

Node* child(Node& n, const std::string& name) {
    for (auto& c : n.children) {
        if (c.name == name) {
            return &c;
        }
    }
    return nullptr;
}

Node* styleSession(Node& root, std::string& path) {
    Node* main = child(root, "Main.ssn");
    if (!main) {
        return nullptr;
    }
    Node* song = child(*main, "SongStyle1.scn");
    if (!song) {
        return nullptr;
    }
    Node* clip = nullptr;
    for (auto& c : song->children) {
        if (c.kind == Node::Branch && c.name.size() > 4u && c.name.compare(c.name.size() - 4u, 4u, ".stc") == 0) {
            if (clip) {
                return nullptr;
            }
            clip = &c;
        }
    }
    if (!clip) {
        return nullptr;
    }
    path = "/Main.ssn/SongStyle1.scn/" + clip->name + "/Main.ssn";
    return child(*clip, "Main.ssn");
}

bool sysexEvents(const std::string& b, std::vector<std::vector<build::detail::Ev>>& tracks) {
    std::vector<closure::Select> selects;
    std::string error;
    const auto* p = reinterpret_cast<const unsigned char*>(b.data());
    const size_t n = b.size();
    if (!closure::selects(p, n, selects, error)) {
        return false;
    }
    auto be32 = [&](size_t i) -> uint32_t {
        return (uint32_t(p[i]) << 24u) | (uint32_t(p[i + 1u]) << 16u) |
               (uint32_t(p[i + 2u]) << 8u) | uint32_t(p[i + 3u]);
    };
    auto vlq = [&](size_t& o, size_t end, uint32_t& v) -> bool {
        v = 0u;
        for (int i = 0; i < 4 && o < end; ++i) {
            const auto c = p[o++];
            v = (v << 7u) | (c & 127u);
            if ((c & 128u) == 0u) {
                return true;
            }
        }
        return false;
    };
    size_t o = 8u + be32(4u);
    while (o < n) {
        const size_t end = o + 8u + be32(o + 4u);
        o += 8u;
        tracks.emplace_back();
        uint32_t tick = 0u;
        unsigned status = 0u;
        while (o < end) {
            uint32_t d = 0u;
            if (!vlq(o, end, d) || o >= end || d > 0x0FFFFFFFu - tick) {
                return false;
            }
            tick += d;
            const unsigned b0 = p[o];
            if (b0 == 0xFFu) {
                o += 2u;
                uint32_t len = 0u;
                if (!vlq(o, end, len) || len > end - o) {
                    return false;
                }
                o += len;
                status = 0u;
            } else if (b0 == 0xF0u || b0 == 0xF7u) {
                const size_t start = o++;
                uint32_t len = 0u;
                if (!vlq(o, end, len) || len > end - o) {
                    return false;
                }
                o += len;
                tracks.back().push_back({tick, 6, b.substr(start, o - start)});
                status = 0u;
            } else {
                if ((b0 & 128u) != 0u) {
                    status = b0;
                    ++o;
                }
                const size_t k = ((status & 0xF0u) == 0xC0u || (status & 0xF0u) == 0xD0u) ? 1u : 2u;
                if (k > end - o) {
                    return false;
                }
                o += k;
            }
        }
    }
    return true;
}

bool midiFor(const CanonicalStyle& style,
             const CanonicalElement& el,
             const CanonicalTrack& t,
             const std::string* original,
             std::string& out) {
    std::vector<std::vector<build::detail::Ev>> events;
    if (original && !sysexEvents(*original, events)) {
        return false;
    }
    if (events.size() < 2u) {
        events.resize(2u);
    }
    int power = 0;
    for (int d = el.meter.denominator; d > 1; d >>= 1) {
        ++power;
    }
    const uint32_t us = static_cast<uint32_t>(60000000.0 / style.tempoBpm);
    events[0].push_back({0u, 0,
                         std::string("\xff\x58\x04", 3u) +
                             static_cast<char>(el.meter.numerator) +
                             static_cast<char>(power) +
                             static_cast<char>(24) +
                             static_cast<char>(8)});
    events[0].push_back({0u, 1,
                         std::string("\xff\x51\x03", 3u) +
                             static_cast<char>(us >> 16u) +
                             static_cast<char>(us >> 8u) +
                             static_cast<char>(us)});
    build::detail::select(events[0],
                          {static_cast<uint8_t>(t.sound.bankMsb),
                           static_cast<uint8_t>(t.sound.bankLsb),
                           static_cast<uint8_t>(t.sound.program)});
    for (const auto& e : t.events) {
        const uint32_t tick = static_cast<uint32_t>(e.tick - el.loopStart);
        if (e.kind == EventKind::Note) {
            if (!e.articulation.empty()) {
                return false;
            }
            events[1].push_back({tick, 1,
                                 {static_cast<char>(0x90), static_cast<char>(e.pitch), static_cast<char>(e.velocity)}});
            events[1].push_back({tick + static_cast<uint32_t>(e.duration), 0,
                                 {static_cast<char>(0x80), static_cast<char>(e.pitch), static_cast<char>(0)}});
        } else if (e.kind == EventKind::ControlChange ||
                   e.kind == EventKind::Sustain ||
                   e.kind == EventKind::Expression ||
                   e.kind == EventKind::Mix) {
            if (e.controller == 0 || e.controller == 32) {
                return false;
            }
            events[1].push_back({tick, 1,
                                 {static_cast<char>(0xB0),
                                  static_cast<char>(e.controller),
                                  static_cast<char>(e.value)}});
        } else if (e.kind == EventKind::PitchBend) {
            events[1].push_back({tick, 1,
                                 {static_cast<char>(0xE0),
                                  static_cast<char>(e.value & 127),
                                  static_cast<char>(e.value >> 7)}});
        } else {
            return false;
        }
    }
    std::vector<std::string> encoded;
    const uint32_t lengthTicks = static_cast<uint32_t>(el.loopEnd - el.loopStart);
    for (auto& tr : events) {
        for (const auto& e : tr) {
            if (e.tick > lengthTicks) {
                return false;
            }
        }
        encoded.push_back(build::detail::track(tr, lengthTicks));
    }
    out = build::detail::smf(1u, encoded);
    return true;
}

StgBuildResult finish(
    Node& root,
    StgValidationResult* postEmitValidationOut = nullptr,
    bool* postEmitValidatedOut = nullptr) {
    if (postEmitValidatedOut != nullptr) {
        *postEmitValidatedOut = false;
    }
    StgBuildResult r;
    std::string error;
    if (!roottree::write(root, r.bytes, error)) {
        return fail(StgBuildError::ValidationFailed, error);
    }
    const auto validation = validateNativeStg(r.bytes, /*enforceNativeSoundWriteHold=*/true);
    if (postEmitValidationOut != nullptr) {
        *postEmitValidationOut = validation;
    }
    if (postEmitValidatedOut != nullptr) {
        *postEmitValidatedOut = true;
    }
    if (!validation.ok()) {
        return fail(StgBuildError::ValidationFailed, validation.error);
    }
    return r;
}

StgBuildError classifyCompatibilityFailure(const StgTemplateCompatibilityReport& compat) noexcept {
    for (const auto& f : compat.findings) {
        if (f.verdict == StgCompatibilityVerdict::Compatible) {
            continue;
        }
        if (f.family == StgAssumptionFamily::EmbeddedResourcesAndHold &&
            (f.reason.find("NATIVE_SOUND_WRITE_HOLD") != std::string::npos ||
             f.reason.find("forbidden native sound artifact") != std::string::npos)) {
            return StgBuildError::UserBankRejected;
        }
    }
    for (const auto& f : compat.findings) {
        if (f.verdict == StgCompatibilityVerdict::Compatible) {
            continue;
        }
        if (f.family == StgAssumptionFamily::StageTempoSignature &&
            (f.reason.find("TimeSignature") != std::string::npos)) {
            return StgBuildError::InvalidTemplate;
        }
    }
    for (const auto& f : compat.findings) {
        if (f.verdict == StgCompatibilityVerdict::Compatible) {
            continue;
        }
        if (f.reason.find("missing required target track role") != std::string::npos) {
            return StgBuildError::MissingTarget;
        }
    }
    return StgBuildError::IncompatibleTemplate;
}

} // namespace

namespace detail {

StgBuildResult buildStructuralStgValidated(
    const CanonicalStyle& s,
    StgValidationResult& postEmitValidationOut,
    bool& postEmitValidatedOut) {
    postEmitValidationOut = {};
    postEmitValidatedOut = false;
    const auto check = preflight(s);
    if (!check.ok()) {
        return check;
    }
    const auto strictFindings = strictStructuralFindings(s);
    if (!strictFindings.empty()) {
        return fail(StgBuildError::StrictStructureRejected,
                    strictFindings.front() + (strictFindings.size() > 1u
                        ? " (+" + std::to_string(strictFindings.size() - 1u) + " more)" : std::string()));
    }
    StyleSpec spec;
    spec.name = "Synthetic";
    spec.bpm = static_cast<uint32_t>(s.tempoBpm);
    for (int i = 0; i < 4; ++i) {
        spec.kbdSetNames[static_cast<size_t>(i)] = "Keyboard" + std::to_string(i + 1);
        spec.pads[static_cast<size_t>(i)].name = "Pad" + std::to_string(i + 1);
    }
    Node root = styleTree(spec);
    const std::string tempoStr = formatCanonicalTempoBpm(s.tempoBpm);
    const std::string sigStr =
        std::to_string(s.defaultMeter.numerator) + "/" + std::to_string(s.defaultMeter.denominator);

    // Emit exact-once StageDescription.xml Tempo and Signature matching CanonicalStyle so
    // structurally built .stg files satisfy NF-12A Family 1 mandatory presence invariants.
    if (Node* stageDesc = child(root, "StageDescription.xml")) {
        build::detail::X stparams{"PARAMS", {}, {}};
        stparams.kids.push_back({"Setupscene", {{"scene", "1"}}, {}});
        stparams.kids.push_back({"Tempo", {{"value", tempoStr}}, {}});
        stparams.kids.push_back({"Signature", {{"value", sigStr}}, {}});
        for (int t = 1; t <= 8; ++t) {
            stparams.kids.push_back({"Track" + std::to_string(t) + "Params", {{"fxGroup", "0"}, {"mute", "0"}}, {}});
        }
        for (int p = 1; p <= 4; ++p) {
            stparams.kids.push_back({"Pad" + std::to_string(p) + "Params", {{"mute", "0"}, {"trackroute", "3"}}, {}});
        }
        const build::detail::X stage{
            "STAGE",
            {{"type", "1"}, {"version", "1"}, {"release", "2"}},
            {{"RESOURCE", {{"mainsessionname", "Main.ssn"}}, {}}, stparams}};
        stageDesc->payload = build::detail::xml(stage);
    }

    // Ensure SongStyle1.scn/SceneDescription.xml accurately records CanonicalStyle defaultMeter
    // and StyleClip ClipDescription.xml records exact-once Tempo@bpm so structurally built
    // .stg files are self-consistent when reused as minimal templates.
    if (Node* main = child(root, "Main.ssn")) {
        if (Node* song = child(*main, "SongStyle1.scn")) {
            if (Node* stc = child(*song, spec.name + ".stc")) {
                if (Node* stcDesc = child(*stc, "ClipDescription.xml")) {
                    const build::detail::X stcXml = build::detail::clip(
                        "StyleClip", "7",
                        {{"name", "Main.ssn"}, {"complement", "MFX.mid"}},
                        {{"Tempo", {{"bpm", tempoStr}}, {}}});
                    stcDesc->payload = build::detail::xml(stcXml);
                }
            }
            if (Node* songDesc = child(*song, "SceneDescription.xml")) {
                int defPow = 0;
                for (int d = s.defaultMeter.denominator; d > 1; d >>= 1) {
                    ++defPow;
                }
                const build::detail::X defMeter{
                    "TimeSignature",
                    {{"beatsubdivisions", "1"},
                     {"denominator", std::to_string(defPow)},
                     {"numerator", std::to_string(s.defaultMeter.numerator)}},
                    {}};
                const build::detail::X core{
                    "SCENE",
                    {},
                    {{"RESOURCE",
                      {{"name", spec.name + ".stc"},
                       {"numoftracks", "10"},
                       {"t1", "9"},
                       {"t2", "10"},
                       {"t3", "11"},
                       {"t4", "12"},
                       {"t5", "13"},
                       {"t6", "14"},
                       {"t7", "15"},
                       {"t8", "16"},
                       {"t9", "27"},
                       {"t10", "25"},
                       {"type", "StyleClip"}},
                      {}},
                     {"PARAMS", {}, {defMeter, build::detail::tuning0()}}}};
                songDesc->payload = build::detail::xml(core);
            }
        }
    }

    std::string base;
    Node* session = styleSession(root, base);
    if (!session) {
        return fail(StgBuildError::ValidationFailed, "missing generated session");
    }
    for (size_t i = 0u; i < s.elements.size(); ++i) {
        Node* scene = child(*session, std::string(kElementMappings[i].name) + ".scn");
        if (!scene) {
            return fail(StgBuildError::ValidationFailed, "missing generated scene");
        }
        scene->children.clear();
        build::detail::X xml{"SCENE", {}, {}};
        const auto& el = s.elements[i];
        if (el.present) {
            for (const auto& t : el.cvs[0].tracks) {
                std::string bytes;
                if (!midiFor(s, el, t, nullptr, bytes)) {
                    return fail(StgBuildError::UnsupportedEvent, "unsupported track event");
                }
                const std::string name = std::string(kTrackRoleNames[t.role - 1]) + ".pdc";
                auto pad = padClipTree(
                    {static_cast<uint8_t>(t.sound.bankMsb),
                     static_cast<uint8_t>(t.sound.bankLsb),
                     static_cast<uint8_t>(t.sound.program)},
                    {}, 1u, static_cast<uint32_t>(s.tempoBpm));
                // Emit exact-once canonical <Loop length="..." number="..."/> and complete 24-entry
                // uniform CV1-only <CHORD_TABLE> inside each style track PadClip ClipDescription.xml
                // so structurally built .stg files satisfy NF-12A Family 3 & Family 4 mandatory
                // invariants without modifying kst_builders.h.
                if (Node* padDesc = child(pad, "ClipDescription.xml")) {
                    static const char* kUniformCv1ChordNames[] = {
                        "Aug", "Aug7", "Augmaj7",
                        "Dim", "Dim7", "Dimmaj7",
                        "Dom7", "Dom7b5", "Dom7sus4",
                        "Maj", "Maj6", "Maj7", "Maj7b5", "Maj7sus4", "MajNo3", "MajNo3No5", "Majb5",
                        "Min", "Min6", "Min7", "Min7b5", "Minmaj7",
                        "Sus2", "Sus4"
                    };
                    build::detail::X chordTable{"CHORD_TABLE", {}, {}};
                    for (const char* chordName : kUniformCv1ChordNames) {
                        chordTable.kids.push_back({chordName, {{"cv", "1"}}, {}});
                    }
                    const build::detail::X padXml = build::detail::clip(
                        "PadClip", "4", {{"name", "Main.mid"}},
                        {build::detail::ts1(),
                         {"Start", {{"fineSlide", "0"}}, {}},
                         {"Loop",
                          {{"length", std::to_string(el.bars)},
                           {"number", el.loop ? "0" : "1"}},
                          {}},
                         {"MidiEffect",
                          {{"attenuation", "5"}, {"deltatime", "5"}, {"interval", "0"},
                           {"repetitions", "1"}, {"type", "0"}, {"wetonly", "no"}},
                          {}},
                         build::detail::eq(),
                         build::detail::tuning0(),
                         chordTable});
                    padDesc->payload = build::detail::xml(padXml);
                }
                child(pad, "Main.mid")->payload = std::move(bytes);
                scene->children.push_back(build::detail::branch(name, std::move(pad.children)));
                xml.kids.push_back(
                    {"RESOURCE", {{"name", name}, {"track", std::to_string(t.role)}, {"type", "PadClip"}}, {}});
            }
        }
        int power = 0;
        for (int d = el.meter.denominator; d > 1; d >>= 1) {
            ++power;
        }
        const build::detail::X meter{
            "TimeSignature",
            {{"beatsubdivisions", "1"},
             {"denominator", std::to_string(power)},
             {"numerator", std::to_string(el.meter.numerator)}},
            {}};
        xml.kids.push_back({"PARAMS", {}, {meter, build::detail::tuning0()}});
        scene->children.push_back(build::detail::leaf("SceneDescription.xml", build::detail::xml(xml)));
    }
    return finish(root, &postEmitValidationOut, &postEmitValidatedOut);
}

StgBuildResult patchAuditedStgTemplate(
    const std::string& input,
    ValidatedTemplateAudit&& audited,
    const CanonicalStyle& s,
    StgValidationResult& postEmitValidationOut,
    bool& postEmitValidatedOut) {
    postEmitValidationOut = {};
    postEmitValidatedOut = false;

    const auto check = preflight(s);
    if (!check.ok()) {
        return check;
    }

    if (!audited.baseValidation_.ok()) {
        StgBuildResult r = fail(
            audited.baseValidation_.code == StgValidationCode::UserBankRejected
                ? StgBuildError::UserBankRejected
                : StgBuildError::InvalidTemplate,
            audited.baseValidation_.error);
        r.templateCompatibility = std::move(audited.compatibility_);
        return r;
    }

    const bool hasRoot = audited.hasParsedRoot_;
    audited.hasParsedRoot_ = false;
    StgTemplateCompatibilityReport compat = std::move(audited.compatibility_);
    if (!compat.compatible || !hasRoot) {
        StgBuildResult r;
        r.error = classifyCompatibilityFailure(compat);
        r.message = "template compatibility audit blocked patching: " +
                    formatTemplateCompatibilityOneLineSummary(compat);
        if (!compat.blockingReasons.empty()) {
            r.message += " — " + compat.blockingReasons.front();
        }
        r.message = sanitizeDiagnosticText(r.message, 512u);
        r.templateCompatibility = std::move(compat);
        r.bytes.clear();
        return r;
    }

    Node treeRoot = std::move(audited.parsedRoot_);
    std::string base;
    Node* session = styleSession(treeRoot, base);
    if (!session) {
        StgBuildResult r = fail(StgBuildError::InvalidTemplate, "missing style session");
        r.templateCompatibility = std::move(compat);
        return r;
    }

    std::set<std::string> patched;
    for (size_t i = 0u; i < s.elements.size(); ++i) {
        if (!s.elements[i].present) {
            continue;
        }
        const auto& el = s.elements[i];
        const std::string sceneName = std::string(kElementMappings[i].name) + ".scn";
        Node* scene = child(*session, sceneName);
        if (!scene) {
            StgBuildResult r = fail(StgBuildError::MissingTarget, sceneName);
            r.templateCompatibility = std::move(compat);
            return r;
        }
        Node* desc = child(*scene, "SceneDescription.xml");
        if (!desc) {
            StgBuildResult r = fail(StgBuildError::InvalidTemplate, "missing scene description");
            r.templateCompatibility = std::move(compat);
            return r;
        }
        stgxml::Element sceneXml;
        if (!stgxml::Parser(desc->payload).parse(sceneXml)) {
            StgBuildResult r = fail(StgBuildError::InvalidTemplate, "invalid scene description");
            r.templateCompatibility = std::move(compat);
            return r;
        }
        const stgxml::Element* params = nullptr;
        for (const auto& c : sceneXml.children) {
            if (c.name == "PARAMS") {
                if (params) {
                    StgBuildResult r = fail(StgBuildError::InvalidTemplate, "duplicate scene params");
                    r.templateCompatibility = std::move(compat);
                    return r;
                }
                params = &c;
            }
        }
        const stgxml::Element* ts = nullptr;
        if (params) {
            for (const auto& c : params->children) {
                if (c.name == "TimeSignature") {
                    if (ts) {
                        StgBuildResult r = fail(StgBuildError::InvalidTemplate, "duplicate scene time signature");
                        r.templateCompatibility = std::move(compat);
                        return r;
                    }
                    ts = &c;
                }
            }
        }
        unsigned num = 0u;
        unsigned denPow = 0u;
        if (!ts || !stgxml::number(*ts, "numerator", num) || !stgxml::number(*ts, "denominator", denPow) ||
            denPow > 7u || num != static_cast<unsigned>(el.meter.numerator) ||
            (1u << denPow) != static_cast<unsigned>(el.meter.denominator)) {
            StgBuildResult r = fail(StgBuildError::InvalidTemplate, "scene time signature mismatch");
            r.templateCompatibility = std::move(compat);
            return r;
        }

        for (const auto& t : el.cvs[0].tracks) {
            std::string name;
            for (const auto& resource : sceneXml.children) {
                if (resource.name == "RESOURCE") {
                    unsigned role = 0u;
                    if (stgxml::number(resource, "track", role) && role == static_cast<unsigned>(t.role)) {
                        const auto* target = stgxml::attr(resource, "name");
                        if (!target || !name.empty()) {
                            StgBuildResult r = fail(StgBuildError::InvalidTemplate, "duplicate track role");
                            r.templateCompatibility = std::move(compat);
                            return r;
                        }
                        name = *target;
                    }
                }
            }
            if (name.empty()) {
                StgBuildResult r = fail(StgBuildError::MissingTarget, "track role missing");
                r.templateCompatibility = std::move(compat);
                return r;
            }
            Node* clip = child(*scene, name);
            Node* mid = clip ? child(*clip, "Main.mid") : nullptr;
            if (!mid || mid->kind != Node::Leaf) {
                StgBuildResult r = fail(StgBuildError::MissingTarget, name);
                r.templateCompatibility = std::move(compat);
                return r;
            }
            std::string bytes;
            if (!midiFor(s, el, t, &mid->payload, bytes)) {
                StgBuildResult r = fail(StgBuildError::UnsupportedEvent, "unsupported MIDI or event");
                r.templateCompatibility = std::move(compat);
                return r;
            }
            mid->payload = std::move(bytes);
            patched.insert(base + "/" + sceneName + "/" + name + "/Main.mid");
        }
    }

    auto result = finish(treeRoot, &postEmitValidationOut, &postEmitValidatedOut);
    if (!result.ok()) {
        result.templateCompatibility = std::move(compat);
        return result;
    }
    const auto preserved = verifyOpaqueLeavesPreserved(input, result.bytes, patched);
    if (!preserved.ok()) {
        StgBuildResult r = fail(StgBuildError::ValidationFailed, preserved.error);
        r.templateCompatibility = std::move(compat);
        return r;
    }
    result.templateCompatibility = std::move(compat);
    return result;
}

} // namespace detail

std::vector<std::string> strictStructuralFindings(const CanonicalStyle& s) {
    std::vector<std::string> findings;
    // kElementMappings index 3 is Var1 (Intro1, Intro2, CountIn, Var1..Var4, Fill1..Fill4, Break, End1..End3).
    if (!s.elements[3].present) {
        findings.emplace_back("Var1 is missing");
    }
    // Style-level chord follow (schema 2) has a known place in real files, but what its bits mean is unverified,
    // so a set value is refused instead of written or dropped.
    if (s.chordFollowMask.state == Knowledge::Known) {
        findings.emplace_back("Style chordFollowMask is set but cannot be written yet");
    }
    for (size_t i = 0; i < s.elements.size(); ++i) {
        const auto& el = s.elements[i];
        if (!el.present) {
            continue;
        }
        for (const auto& cv : el.cvs) {
            for (const auto& t : cv.tracks) {
                const std::string where = std::string(kElementMappings[i].name) + " role " + std::to_string(t.role);
                const std::pair<const char*, const Parameter*> params[] = {
                    {"chordFollow", &t.chordFollow}, {"ntr", &t.ntr}, {"ntt", &t.ntt},
                    {"limitLow", &t.limitLow}, {"limitHigh", &t.limitHigh}, {"wrap", &t.wrap},
                    {"bassInv", &t.bassInv}, {"guitarMode", &t.guitarMode}, {"retrigger", &t.retrigger}};
                for (const auto& [name, p] : params) {
                    if (p->state == Knowledge::Known) {
                        findings.emplace_back(where + ": " + name + " is set but cannot be written yet");
                    }
                }
            }
        }
    }
    return findings;
}

std::vector<std::string> strictStructuralWarnings(const CanonicalStyle& s) {
    std::vector<std::string> warnings;
    for (size_t i = 0; i < s.elements.size(); ++i) {
        const auto& el = s.elements[i];
        if (!el.present) {
            continue;
        }
        for (const auto& cv : el.cvs) {
            for (const auto& t : cv.tracks) {
                std::map<int, int64_t> soundingUntil;
                for (const auto& e : t.events) {
                    if (e.kind != EventKind::Note) {
                        continue;
                    }
                    const auto it = soundingUntil.find(e.pitch);
                    if (it != soundingUntil.end() && e.tick < it->second) {
                        warnings.emplace_back(std::string(kElementMappings[i].name) + " role " + std::to_string(t.role) +
                                              ": pitch " + std::to_string(e.pitch) + " re-struck at tick " +
                                              std::to_string(e.tick) + " while still sounding");
                        break;
                    }
                    soundingUntil[e.pitch] = std::max(soundingUntil[e.pitch], e.tick + e.duration);
                }
            }
        }
    }
    return warnings;
}

StgBuildResult buildStructuralStg(const CanonicalStyle& s) {
    StgValidationResult ignoredValidation;
    bool ignoredValidated = false;
    auto result = panative::detail::buildStructuralStgValidated(s, ignoredValidation, ignoredValidated);
    if (result.ok()) {
        result.warnings = strictStructuralWarnings(s);
    }
    return result;
}

StgBuildResult patchStgTemplate(const std::string& input, const CanonicalStyle& s, bool strict) {
    // NF-12A Family 10 hardening: strict fail-closed compatibility and NATIVE_SOUND_WRITE_HOLD
    // cannot be silently bypassed by passing strict=false.
    (void)strict;

    const auto check = preflight(s);
    if (!check.ok()) {
        return check;
    }

    auto audited = panative::detail::validateAndAuditStgTemplate(input, s);
    StgValidationResult ignoredValidation;
    bool ignoredValidated = false;
    return panative::detail::patchAuditedStgTemplate(
        input, std::move(audited), s, ignoredValidation, ignoredValidated);
}

} // namespace ai_arranger::media::panative
