#include "ingest/style_ingester.h"

#include <algorithm>
#include <cmath>

namespace ai_arranger::aimt::ingest {
namespace {

namespace korg = ai_arranger::exporters::korg;

// Octave-fold into [kMelodicMinPitch, 127]; the span is > 12 so one direction always terminates.
uint8_t foldMelodic(int p) {
    while (p < kMelodicMinPitch) p += 12;
    while (p > 127) p -= 12;
    return uint8_t(p);
}

struct Slot { const char* kind; char letter; int max; uasf::SectionType first; };
const Slot kSlots[] = {
    {"main", 'v', 4, uasf::SectionType::Main1},   {"intro", 'i', 3, uasf::SectionType::Intro1},
    {"fill", 'f', 4, uasf::SectionType::Fill1},   {"ending", 'e', 3, uasf::SectionType::Ending1},
};

uasf::TrackRole uasfRole(const std::string& r) {
    if (r == "DRUM") return uasf::TrackRole::Drum;
    if (r == "PERC") return uasf::TrackRole::Percussion;
    if (r == "BASS") return uasf::TrackRole::Bass;
    return uasf::TrackRole::Accompaniment;
}

}  // namespace

IngestResult ingest(const AimtTranscription& tr, float min_reliability) {
    IngestResult res;
    auto fail = [&](std::string m) { res.ok = false; res.error = std::move(m); return res; };
    if (!(min_reliability >= 0.f && min_reliability <= 1.f)) return fail("min_reliability must be in [0,1]");
    if (tr.sections.empty()) return fail("no sections");

    res.korg_style.ppqn = uint16_t(tr.ppqn);
    res.korg_style.mpqn = uint32_t(std::llround(60e6 / tr.tempo_bpm));
    res.style.name = tr.source_stem.empty() ? "AIMT Import" : tr.source_stem;
    res.style.format_version = "1.1";
    res.style.tempo_bpm = uint32_t(std::llround(tr.tempo_bpm));
    res.style.resolution = tr.ppqn;

    int used[4] = {0, 0, 0, 0};
    for (const auto& sec : tr.sections) {
        int si = -1;
        for (int k = 0; k < 4; ++k) if (sec.role_guess == kSlots[k].kind) si = k;
        if (si < 0) return fail("section '" + sec.id + "': unknown role_guess");
        const int n = ++used[si];
        if (n > kSlots[si].max) return fail("more '" + std::string(kSlots[si].kind) + "' sections than Korg elements exist");

        korg::Element el;
        el.marker = std::string{kSlots[si].letter} + char('0' + n) + "cv1";
        if (!korg::isValidMarker(el.marker)) return fail("derived marker '" + el.marker + "' is invalid");
        el.num = tr.num;
        el.den = tr.den;
        const uint64_t len = sectionLengthTicks(sec.bars, tr.ppqn, tr.num, tr.den);
        if (len == 0 || len > 0xFFFFFFFFull) return fail("section '" + sec.id + "': bad length");
        el.length = uint32_t(len);

        uasf::SectionDefinition us;
        us.type = uasf::SectionType(uint8_t(kSlots[si].first) + (n - 1));
        us.name = sec.id;
        us.bars = sec.bars;
        us.resolution = tr.ppqn;
        us.beats_per_bar = tr.num;
        us.beat_note = tr.den;

        struct Ev { uint32_t tick; bool on; uint8_t ch, pitch, vel; };
        std::vector<Ev> evs;
        for (const auto& t : tr.tracks) {
            if (t.section_id != sec.id) continue;
            if (t.excluded || !(t.reliability >= min_reliability)) {
                res.excluded_tracks.push_back({t.role, t.section_id,
                    t.excluded ? (t.exclude_reason.empty() ? "excluded by producer" : t.exclude_reason)
                               : "reliability below threshold"});
                continue;
            }
            const bool melodic = korg::isChordDriven(t.korg_channel);   // BASS, ACC1..5 only; DRUM/PERC are never shifted
            uasf::TrackDefinition ut;
            ut.name = t.role;
            ut.midi_channel = t.korg_channel;
            ut.role = uasfRole(t.role);
            ut.is_drum = t.role == "DRUM";
            uint32_t emitted = 0;
            for (const auto& n : t.notes) {
                if (uint64_t{n.tick} + 1 >= len) { ++res.dropped_notes; continue; }   // would need on == off tick
                const uint8_t p = melodic ? foldMelodic(int(n.pitch) + sec.transpose_to_cmajor7) : n.pitch;
                const uint32_t off = uint32_t(std::min<uint64_t>(uint64_t{n.tick} + n.dur, len - 1));
                evs.push_back({n.tick, true, t.korg_channel, p, n.vel});
                evs.push_back({off, false, t.korg_channel, p, 0});
                ut.events.push_back({uasf::MidiEventType::NoteOn, t.korg_channel, p, n.vel, n.tick});
                ut.events.push_back({uasf::MidiEventType::NoteOff, t.korg_channel, p, 0, off});
                ++emitted;
            }
            std::stable_sort(ut.events.begin(), ut.events.end(), [](const auto& a, const auto& b) {
                if (a.tick != b.tick) return a.tick < b.tick;
                return a.type == uasf::MidiEventType::NoteOff && b.type != uasf::MidiEventType::NoteOff;
            });
            ++res.included_tracks;
            res.emitted_notes += emitted;
            us.tracks.push_back(std::move(ut));
        }
        // NoteOff first at equal ticks: a retrigger releases before it strikes; on != off tick is guaranteed above.
        std::stable_sort(evs.begin(), evs.end(), [](const Ev& a, const Ev& b) {
            if (a.tick != b.tick) return a.tick < b.tick;
            return !a.on && b.on;
        });
        for (const auto& e : evs)
            el.events.push_back({e.tick, uint8_t((e.on ? 0x90 : 0x80) | e.ch), e.pitch, e.vel, 0,
                                 uint8_t(korg::NoteProvenance::Synthesized)});
        res.korg_style.elements.push_back(std::move(el));
        res.style.sections.push_back(std::move(us));
    }
    if (res.emitted_notes == 0) return fail("no usable notes after reliability gating");

    res.validate_errors = korg::validate(res.korg_style);   // unconditional; a model never waives a rule
    if (!res.validate_errors.empty()) return fail("korg::validate rejected the style: " + res.validate_errors.front());
    res.ok = true;
    return res;
}

}  // namespace ai_arranger::aimt::ingest
