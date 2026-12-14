#include "media/panative/canonical_style.h"
#include "exporters/korg/korg_style_smf.h"
#include <cmath>
#include <set>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <map>
#include <algorithm>
#include <charconv>
#include <type_traits>

namespace ai_arranger::media::panative {
namespace {
bool meterValid(Meter m) {
    return m.numerator > 0 && m.numerator <= 255 && m.denominator > 0 &&
           m.denominator <= 128 && (m.denominator & (m.denominator - 1)) == 0;
}
bool midi(int n) { return n >= 0 && n <= 127; }
}
std::vector<std::string> validateCanonicalStyle(const CanonicalStyle& s) {
    std::vector<std::string> errors;
    size_t totalEvents=0;
    auto boundedString=[&](const std::string& v) { if(v.size()>4096) errors.emplace_back("string exceeds canonical limit"); };
    boundedString(s.identity); boundedString(s.provenance); boundedString(s.l3Status); boundedString(s.epistemicLabel);
    if(s.diagnostics.size()>1024) errors.emplace_back("too many diagnostics");
    for(const auto& d:s.diagnostics) boundedString(d);
    if (s.schemaVersion < 1 || s.schemaVersion > kCanonicalSchemaVersionMax) errors.emplace_back("unsupported schema version");
    if (int(s.chordFollowMask.state) < 0 || int(s.chordFollowMask.state) > 2) errors.emplace_back("invalid parameter state");
    else if (s.chordFollowMask.state != Knowledge::Unknown && s.schemaVersion < 2) errors.emplace_back("style chord follow needs schema version 2");
    else if (s.chordFollowMask.state == Knowledge::Known && (s.chordFollowMask.value < 0 || s.chordFollowMask.value > kChordFollowMaskMax))
        errors.emplace_back("invalid style chord follow mask");
    if (s.identity.empty() || s.provenance.empty()) errors.emplace_back("identity and provenance are required");
    if (!std::isfinite(s.tempoBpm) || s.tempoBpm < 4 || s.tempoBpm > 1000 || !meterValid(s.defaultMeter) || s.ppqn != 384 ||
        int(s.source) < 0 || int(s.source) > 3)
        errors.emplace_back("invalid tempo, meter, or timebase");
    if (s.hardwareVerified || s.l3Status != "NOT_TESTED" || s.epistemicLabel != "STRUCTURALLY_VALID_UNVERIFIED_ON_PA5X")
        errors.emplace_back("unsupported verification claim");
    for (const auto& e : s.elements) {
        if (!meterValid(e.meter)) errors.emplace_back("invalid element meter");
        if(e.cvs.size()>6) errors.emplace_back("too many CVs");
        if (!e.present) { if (!e.cvs.empty()) errors.emplace_back("absent element contains CVs"); continue; }
        if (!meterValid(e.meter) || (1536 % e.meter.denominator) != 0 || e.bars <= 0 ||
            e.loopStart < 0 || e.loopEnd <= e.loopStart || e.loopEnd > 0x0fffffff || e.cvs.empty()) {
            errors.emplace_back("invalid element meter, length, or CVs");
        } else {
            const int64_t beatTicks = 1536 / static_cast<int64_t>(e.meter.denominator);
            const int64_t barTicks = static_cast<int64_t>(e.meter.numerator) * beatTicks;
            const int64_t maxBars = 0x0fffffff / barTicks;
            if (static_cast<int64_t>(e.bars) > maxBars) {
                errors.emplace_back("element bars * meterTicks overflows canonical tick range");
            } else {
                const int64_t expectedDurationTicks = static_cast<int64_t>(e.bars) * barTicks;
                if ((e.loopEnd - e.loopStart) != expectedDurationTicks) {
                    errors.emplace_back("element duration (loopEnd - loopStart) does not match bars * meterTicks");
                }
            }
        }
        if (e.loop == e.oneShot) {
            errors.emplace_back(e.loop ? "element playback mode cannot set both loop and oneShot"
                                       : "element playback mode must set exactly one of loop or oneShot");
        }
        std::set<int> cvs;
        for (const auto& cv : e.cvs) {
            boundedString(cv.referenceChord);
            if(cv.tracks.size()>8 || cv.chordTable.size()>4096) errors.emplace_back("CV exceeds canonical limits");
            if (cv.cvIndex < 1 || cv.cvIndex > 6 || !cvs.insert(cv.cvIndex).second ||
                cv.referenceRoot < 0 || cv.referenceRoot > 11 || cv.referenceChord.empty() ||
                int(cv.applicabilityState) < 0 || int(cv.applicabilityState) > 2 ||
                int(cv.chordTableState) < 0 || int(cv.chordTableState) > 2)
                errors.emplace_back("invalid or duplicate CV");
            std::set<int> roles;
            for (const auto& t : cv.tracks) {
                boundedString(t.sound.mappingConfidence); boundedString(t.sound.soundLabel);
                if(t.events.size()>65536-totalEvents) errors.emplace_back("too many events");
                else totalEvents+=t.events.size();
                const auto& sound = t.sound;
                const bool user = (sound.bankMsb == 120 || sound.bankMsb == 121) && sound.bankLsb >= 64 && sound.bankLsb <= 75;
                if (t.role < 1 || t.role > 8 || !roles.insert(t.role).second || !midi(sound.bankMsb) ||
                    !midi(sound.bankLsb) || !midi(sound.program) || sound.isUserBank != user)
                    errors.emplace_back("invalid track or sound identity");
                const Parameter* params[] = {&t.chordFollow, &t.ntr, &t.ntt, &t.limitLow, &t.limitHigh,
                                             &t.wrap, &t.bassInv, &t.guitarMode, &t.retrigger};
                for (const auto* p : params) if (int(p->state) < 0 || int(p->state) > 2) errors.emplace_back("invalid parameter state");
                if ((t.limitLow.state == Knowledge::Known && !midi(t.limitLow.value)) ||
                    (t.limitHigh.state == Knowledge::Known && !midi(t.limitHigh.value)) ||
                    (t.limitLow.state == Knowledge::Known && t.limitHigh.state == Knowledge::Known && t.limitLow.value > t.limitHigh.value))
                    errors.emplace_back("invalid key range");
                int64_t previous = -1;
                for (const auto& event : t.events) {
                    boundedString(event.articulation);
                    if (int(event.kind) < 0 || int(event.kind) > 6 || event.tick < previous || event.tick < e.loopStart || event.tick >= e.loopEnd ||
                        event.channel < 1 || event.channel > 16)
                        errors.emplace_back("invalid event timing or channel");
                    previous = event.tick;
                    if (event.tick < 0 || event.tick >= e.loopEnd) continue;
                    if (event.kind == EventKind::Note || event.kind == EventKind::Keyswitch) {
                        if (!midi(event.pitch) || event.velocity < 1 || event.velocity > 127 || event.duration <= 0 ||
                            event.duration > e.loopEnd - event.tick ||
                            (event.kind == EventKind::Keyswitch && event.articulation.empty()))
                            errors.emplace_back("invalid note or keyswitch");
                    }
                    if ((event.kind == EventKind::ControlChange || event.kind == EventKind::Sustain || event.kind == EventKind::Expression || event.kind == EventKind::Mix) && (!midi(event.controller) || !midi(event.value)))
                        errors.emplace_back("invalid controller");
                    if (event.kind == EventKind::PitchBend && (event.value < 0 || event.value > 16383)) errors.emplace_back("invalid pitch bend");
                }
            }
        }
    }
    return errors;
}

namespace {
struct Codec {
    std::ostream* out = nullptr;
    std::istream* in = nullptr;
    size_t totalEvents = 0;
    template<class T> void scalar(T& v) {
        if (out) { *out << v << ' '; return; }
        std::string token; *in >> std::ws;
        while (*in && in->peek()!=std::char_traits<char>::eof() && !std::isspace(static_cast<unsigned char>(in->peek()))) {
            if(token.size()>=128) { in->setstate(std::ios::failbit); return; }
            token+=char(in->get());
        }
        if (!*in || token.empty() || token.size() > 128) { in->setstate(std::ios::failbit); return; }
        if constexpr (std::is_same_v<T,bool>) {
            if (token == "0") v=false; else if (token == "1") v=true; else in->setstate(std::ios::failbit);
        } else if constexpr (std::is_integral_v<T>) {
            T parsed{}; auto result=std::from_chars(token.data(),token.data()+token.size(),parsed);
            if (result.ec != std::errc() || result.ptr != token.data()+token.size()) in->setstate(std::ios::failbit); else v=parsed;
        } else {
            std::istringstream part(token); part.imbue(std::locale::classic()); T parsed{}; part >> parsed;
            if (!part || part.peek()!=std::char_traits<char>::eof()) in->setstate(std::ios::failbit); else v=parsed;
        }
    }
    void string(std::string& v) {
        if (out) { *out << std::quoted(v) << ' '; return; }
        *in >> std::ws; if (in->get()!='"') { in->setstate(std::ios::failbit); return; }
        std::string result; char c;
        while (in->get(c)) {
            if (c=='"') { v=std::move(result); return; }
            if (c=='\\' && !in->get(c)) break;
            if (result.size()>=4096) break;
            result+=c;
        }
        in->setstate(std::ios::failbit);
    }
    template<class E> void enumeration(E& v, int maximum) {
        int n = static_cast<int>(v); scalar(n);
        if (in) { if (n < 0 || n > maximum) in->setstate(std::ios::failbit); else v = static_cast<E>(n); }
    }
    template<class T, class F> void vector(std::vector<T>& v, size_t limit, F f) {
        size_t n = v.size(); scalar(n);
        if (in) {
            if (!*in || n > limit) { in->setstate(std::ios::failbit); return; }
            v.clear(); for(size_t i=0;i<n;++i) { T item{}; f(item); if(!*in)return; v.push_back(std::move(item)); }
        } else for (auto& item : v) f(item);
    }
    void meter(Meter& m) { scalar(m.numerator); scalar(m.denominator); }
    void parameter(Parameter& p) { enumeration(p.state, 2); scalar(p.value); }
    void event(CanonicalEvent& e) {
        enumeration(e.kind, 6); scalar(e.tick); scalar(e.duration); scalar(e.channel); scalar(e.pitch);
        scalar(e.velocity); scalar(e.value); scalar(e.controller); string(e.articulation);
    }
    void track(CanonicalTrack& t) {
        scalar(t.role); scalar(t.sound.bankMsb); scalar(t.sound.bankLsb); scalar(t.sound.program); scalar(t.sound.selectionKnown);
        scalar(t.sound.isUserBank); string(t.sound.mappingConfidence); string(t.sound.soundLabel);
        parameter(t.chordFollow); parameter(t.ntr); parameter(t.ntt); parameter(t.limitLow); parameter(t.limitHigh);
        parameter(t.wrap); parameter(t.bassInv); parameter(t.guitarMode); parameter(t.retrigger);
        vector(t.events, 65536-totalEvents, [&](auto& e) { if(in) ++totalEvents; event(e); });
    }
    void cv(CanonicalCv& c) {
        scalar(c.cvIndex); scalar(c.referenceRoot); string(c.referenceChord); enumeration(c.applicabilityState, 2);
        scalar(c.applicabilityMask); enumeration(c.chordTableState, 2);
        vector(c.chordTable, 4096, [&](auto& n) { scalar(n); }); vector(c.tracks, 8, [&](auto& t) { track(t); });
    }
    void element(CanonicalElement& e) {
        scalar(e.present); meter(e.meter); scalar(e.oneShot); scalar(e.loop); scalar(e.bars);
        scalar(e.loopStart); scalar(e.loopEnd); vector(e.cvs, 6, [&](auto& c) { cv(c); });
    }
    void style(CanonicalStyle& s, bool includeVersion = true) {
        if(includeVersion) scalar(s.schemaVersion); string(s.identity); string(s.provenance); enumeration(s.source, 3);
        scalar(s.tempoBpm); meter(s.defaultMeter); scalar(s.ppqn);
        for (auto& e : s.elements) element(e);
        vector(s.diagnostics, 1024, [&](auto& d) { string(d); }); scalar(s.hardwareVerified); string(s.l3Status); string(s.epistemicLabel);
        if (s.schemaVersion >= 2) parameter(s.chordFollowMask);  // schema 2 appends; schema-1 bytes are unchanged
    }
};
}
std::string serializeCanonicalStyle(const CanonicalStyle& style) {
    if (!validateCanonicalStyle(style).empty()) return {};
    std::ostringstream out; out.imbue(std::locale::classic());
    out << std::setprecision(std::numeric_limits<double>::max_digits10) << "AICANON1 ";
    auto copy = style; Codec{&out, nullptr}.style(copy); return out.str();
}
bool deserializeCanonicalStyle(const std::string& bytes, CanonicalStyle& style, std::string& error) {
    if (bytes.size() > 64 * 1024 * 1024) { error = "canonical input too large"; return false; }
    int version = 0;
    if (bytes.size() >= 11 && bytes.compare(0,11,"AICANON1 1 ") == 0) version = 1;
    else if (bytes.size() >= 11 && bytes.compare(0,11,"AICANON1 2 ") == 0) version = 2;
    if (version == 0) { error = "invalid canonical header or schema version"; return false; }
    std::istringstream in(bytes); in.imbue(std::locale::classic());
    in.ignore(11);
    CanonicalStyle result; result.schemaVersion = version; Codec codec{nullptr, &in};
    codec.style(result,false);
    in >> std::ws;
    if (!in || !in.eof()) { error = "malformed canonical input"; return false; }
    const auto errors = validateCanonicalStyle(result);
    if (!errors.empty()) { error = errors.front(); return false; }
    style = std::move(result); error.clear(); return true;
}
bool fromKorgStyle(const exporters::korg::Style& source, CanonicalStyle& style, std::string& error) {
    const auto issues = exporters::korg::validate(source);
    if (!issues.empty() || !source.mpqn) { error = issues.empty() ? "missing tempo" : issues.front(); return false; }
    CanonicalStyle result; result.identity = "Imported style"; result.provenance = "Korg marker SMF";
    result.source = SourceKind::Unknown; result.tempoBpm = 60000000.0 / source.mpqn;
    result.diagnostics = {"Source kind requires caller confirmation", "Sound mapping, chord table, NTT, wrap, bass inversion and guitar mode unresolved", "Source keyswitch and articulation classification unresolved", "Timing is quantized to 384 PPQN"};
    auto scale = [&](uint64_t tick) -> int64_t { return int64_t(tick * 384 / source.ppqn); };
    for (const auto& src : source.elements) {
        int index = 11, cvIndex = 1;
        if (src.marker != "br") {
            const int number = src.marker[1] - '1'; cvIndex = src.marker[4] - '0';
            switch (src.marker[0]) { case 'i': index = number; break; case 'v': index = 3 + number; break;
                case 'f': index = 7 + number; break; case 'e': index = 12 + number; break; default: error = "invalid marker"; return false; }
        }
        auto& el = result.elements[size_t(index)];
        const int64_t length = scale(src.length);
        if (el.present && (el.loopEnd != length || el.meter.numerator != src.num || el.meter.denominator != src.den)) {
            error = "CVs have inconsistent element meter or length"; return false;
        }
        el.present = true; el.meter = {src.num, src.den}; el.loopEnd = length;
        const uint64_t barNumerator = uint64_t(src.num) * 4 * 384;
        if (!src.den || (uint64_t(length) * src.den) % barNumerator) { error = "nonintegral bar length"; return false; }
        el.bars = int(uint64_t(length) * src.den / barNumerator); el.loop = index >= 3 && index <= 6; el.oneShot = !el.loop;
        CanonicalCv cv; cv.cvIndex = cvIndex;
        std::map<int, CanonicalTrack> tracks;
        std::map<int, unsigned> selects;
        std::map<std::pair<int,int>, std::pair<int64_t,int>> active;
        for (const auto& ev : src.events) {
            int ch = (ev.status & 15) + 1, kind = ev.status & 0xf0;
            if (ch < 9 || ch > 16) { error = "unsupported source channel"; return false; }
            auto& track = tracks[ch]; track.role = ch - 8;
            auto key = std::make_pair(ch, int(ev.d1));
            if (kind == 0x90 && ev.d2) {
                if (!active.emplace(key, std::make_pair(scale(ev.tick), int(ev.d2))).second) { error = "overlapping source note"; return false; }
            } else if (kind == 0x80 || (kind == 0x90 && !ev.d2)) {
                auto it = active.find(key); if (it == active.end()) { error = "unmatched source note off"; return false; }
                CanonicalEvent note; note.channel = ch; note.tick = it->second.first; note.duration = scale(ev.tick) - note.tick;
                note.pitch = ev.d1; note.velocity = it->second.second; track.events.push_back(note); active.erase(it);
            } else if (kind == 0xb0) {
                if ((ev.d1 == 0 || ev.d1 == 32) && ev.tick != 0) { error = "mid-clip bank change unsupported"; return false; }
                if ((ev.d1 == 0 || ev.d1 == 32) && (selects[ch] & 4)) { error = "bank change after program unsupported"; return false; }
                if (ev.d1 == 0) { track.sound.bankMsb = ev.d2; selects[ch] |= 1; }
                else if (ev.d1 == 32) { track.sound.bankLsb = ev.d2; selects[ch] |= 2; }
                else { CanonicalEvent c; c.kind = EventKind::ControlChange; c.channel = ch; c.tick = scale(ev.tick); c.controller = ev.d1; c.value = ev.d2; track.events.push_back(c); }
            } else if (kind == 0xc0) { if (ev.tick != 0 || (selects[ch] & 3) != 3) { error = "program change without tick-zero bank unsupported"; return false; } track.sound.program = ev.d1; selects[ch] |= 4; }
            else if (kind == 0xe0) { CanonicalEvent bend; bend.kind = EventKind::PitchBend; bend.channel = ch; bend.tick = scale(ev.tick); bend.value = int(ev.d1) | (int(ev.d2) << 7); track.events.push_back(bend); }
            else { error = "unsupported source event"; return false; }
        }
        if (!active.empty()) { error = "unclosed source note"; return false; }
        for (auto& [ch, track] : tracks) {
            auto& snd = track.sound; snd.selectionKnown = selects[ch] == 7; snd.isUserBank = (snd.bankMsb == 120 || snd.bankMsb == 121) && snd.bankLsb >= 64 && snd.bankLsb <= 75;
            std::stable_sort(track.events.begin(), track.events.end(), [](const auto& a, const auto& b) { return a.tick < b.tick; });
            cv.tracks.push_back(std::move(track));
        }
        el.cvs.push_back(std::move(cv));
    }
    const auto errors = validateCanonicalStyle(result); if (!errors.empty()) { error = errors.front(); return false; }
    style = std::move(result); error.clear(); return true;
}
}
