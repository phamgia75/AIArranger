// P7-M5: Intro 1..3 / Ending 1..3 selection, CASM dest_channel + chord_mute_mask, section-entry CC11/Bank/PC state.
#include "engine/integration/performer_adapter.h"
#include "engine/arranger/style_player.h"
#include "engine/realtime/clock.h"
#include "engine/midi/scheduler.h"
#include "engine/midi/panic.h"
#include "engine/uasf/types.h"
#include <cstdio>
#include <vector>

using namespace ai_arranger;
using control::ControlAction;
using uasf::SectionType;

static int failures = 0;
#define TEST(name, expr) do { if (!(expr)) { std::fprintf(stderr, "  FAIL: %s\n", name); ++failures; } else std::printf("  PASS: %s\n", name); } while (0)

static uasf::MidiEvent ev(uasf::MidiEventType t, uint8_t ch, uint8_t a, uint8_t b, uint64_t tick) {
    uasf::MidiEvent e{}; e.type = t; e.channel = ch; e.data1 = a; e.data2 = b; e.tick = tick; return e;
}
static uasf::SectionDefinition sec(SectionType t, uint8_t ch, bool cc11At0, bool casmDest = false, uint64_t mute = 0x3FFFFFFFFull, bool fadeOut = false) {
    uasf::SectionDefinition s; s.type = t; s.name = "s"; s.bars = 1; s.resolution = 480; s.beats_per_bar = 4; s.beat_note = 4;
    uasf::TrackDefinition tr; tr.name = "t"; tr.midi_channel = ch; tr.role = uasf::TrackRole::Chord;
    if (casmDest) { tr.articulation.has_casm_meta = true; tr.articulation.dest_channel = 13; tr.articulation.chord_mute_mask = mute; }
    if (cc11At0) tr.events.push_back(ev(uasf::MidiEventType::ControlChange, ch, 11, 90, 0));
    if (fadeOut) {   // Ending-style fade: CC7/CC11 start at tick 0 (CC7 96 is the channel default) and drop to 0
        tr.events.push_back(ev(uasf::MidiEventType::ControlChange, ch, 7, 96, 0));
        tr.events.push_back(ev(uasf::MidiEventType::ControlChange, ch, 11, 127, 0));
        tr.events.push_back(ev(uasf::MidiEventType::ControlChange, ch, 7, 0, 200));
        tr.events.push_back(ev(uasf::MidiEventType::ControlChange, ch, 11, 0, 200));
    }
    tr.events.push_back(ev(uasf::MidiEventType::NoteOn, ch, 60, 90, 0));
    tr.events.push_back(ev(uasf::MidiEventType::NoteOff, ch, 60, 0, 240));
    s.tracks.push_back(tr);
    return s;
}

struct Rig {
    realtime::RealtimeClock clock; midi::MidiScheduler scheduler; midi::PanicHandler panic;
    arranger::StylePlayer player{clock, scheduler, panic};
    integration::PerformerAdapter adapter{clock, player};
    std::vector<uasf::MidiEvent> out;
    explicit Rig(const uasf::StyleDefinition& st) {
        player.loadStyle(st);
        clock.setSampleRate(48000); clock.setResolution(480); clock.setTempo(120);
        scheduler.setOutputCallback([this](const uasf::MidiEvent& e) { out.push_back(e); });
    }
    void run(int iters) { for (int i = 0; i < iters; ++i) { adapter.tick(); clock.advance(256); scheduler.advanceTo(clock.getPosition()); } }
};

static uasf::StyleDefinition fullStyle(bool casm, uint64_t mute = 0x3FFFFFFFFull) {
    uasf::StyleDefinition st; st.resolution = 480; st.tempo_bpm = 120;
    for (SectionType t : {SectionType::Intro1, SectionType::Intro2, SectionType::Intro3, SectionType::Main1,
                          SectionType::Ending1, SectionType::Ending2, SectionType::Ending3})
        st.sections.push_back(sec(t, 8, false, casm, mute));
    return st;
}

int main() {
    for (int n = 1; n <= 3; ++n) {
        Rig r(fullStyle(false));
        r.adapter.postEvent({ControlAction::Start, 0, 0});
        r.run(4);
        r.adapter.postEvent({ControlAction::Intro, n, 0});
        r.run(400);
        // Intro n was queued (it then hands back to Main); it must have been reached at some point.
        bool seen = false;
        Rig r2(fullStyle(false));
        r2.adapter.postEvent({ControlAction::Start, 0, 0}); r2.run(4);
        r2.adapter.postEvent({ControlAction::Intro, n, 0});
        for (int i = 0; i < 600 && !seen; ++i) { r2.run(1); const auto* d = r2.player.getCurrentSectionDef(); seen = d && d->type == static_cast<SectionType>(static_cast<int>(SectionType::Intro1) + n - 1); }
        char nm[40]; std::snprintf(nm, sizeof nm, "Intro %d selected exactly", n); TEST(nm, seen);
    }
    for (int n = 1; n <= 3; ++n) {
        Rig r(fullStyle(false));
        r.adapter.postEvent({ControlAction::Start, 0, 0}); r.run(4);
        r.adapter.postEvent({ControlAction::Ending, n, 0});
        bool seen = false;
        for (int i = 0; i < 600 && !seen; ++i) { r.run(1); const auto* d = r.player.getCurrentSectionDef(); seen = d && d->type == static_cast<SectionType>(static_cast<int>(SectionType::Ending1) + n - 1); }
        char nm[40]; std::snprintf(nm, sizeof nm, "Ending %d selected exactly", n); TEST(nm, seen);
    }
    {   // dest_channel honoured
        Rig r(fullStyle(true));
        r.adapter.postEvent({ControlAction::Start, 0, 0}); r.run(30);
        bool onDest = false, onSrc = false;
        for (const auto& e : r.out) if (e.type == uasf::MidiEventType::NoteOn) { onDest |= e.channel == 13; onSrc |= e.channel == 8; }
        TEST("CASM dest_channel remaps playback channel", onDest && !onSrc);
    }
    {   // chord_mute_mask: only Minor (Yamaha idx 8) active -> default C major chord is muted
        Rig r(fullStyle(true, 1ull << 8));
        r.adapter.postEvent({ControlAction::Start, 0, 0}); r.run(30);
        bool anyNote = false;
        for (const auto& e : r.out) if (e.type == uasf::MidiEventType::NoteOn && e.data2 > 0) anyNote = true;
        TEST("CASM chord_mute_mask mutes a chord type it excludes", !anyNote);
    }
    {   // section-entry CC11 reset when the section does not set it
        Rig r(fullStyle(false));
        r.adapter.postEvent({ControlAction::Start, 0, 0}); r.run(30);
        bool cc11 = false;
        for (const auto& e : r.out) if (e.type == uasf::MidiEventType::ControlChange && e.data1 == 11 && e.data2 == 127) cc11 = true;
        TEST("section entry initialises CC11 for channels without tick-0 CC11", cc11);
    }
    {   // Ending fades CC7/CC11 to 0; the next section (no tick-0 CC7/CC11) must restore CC7 (96) and CC11 (127)
        uasf::StyleDefinition st; st.resolution = 480; st.tempo_bpm = 120;
        st.sections.push_back(sec(SectionType::Main1, 8, false));
        st.sections.push_back(sec(SectionType::Main2, 8, false));
        st.sections.push_back(sec(SectionType::Ending1, 8, false, false, 0x3FFFFFFFFull, true));
        Rig r(st);
        r.adapter.postEvent({ControlAction::Start, 0, 0}); r.run(4);
        r.adapter.postEvent({ControlAction::Ending, 1, 0});
        size_t zeroAt = 0; bool z7 = false, z11 = false;
        for (int i = 0; i < 1500 && !(z7 && z11); ++i) {
            r.run(1);
            for (size_t k = 0; k < r.out.size(); ++k) {
                const auto& e = r.out[k];
                if (e.type != uasf::MidiEventType::ControlChange || e.channel != 8 || e.data2 != 0) continue;
                if (e.data1 == 7) z7 = true; else if (e.data1 == 11) z11 = true; else continue;
                zeroAt = k + 1;
            }
        }
        TEST("Ending fades CC7 and CC11 to 0", z7 && z11);
        r.adapter.postEvent({ControlAction::Start, 0, 0});
        r.adapter.postEvent({ControlAction::VariationB, 0, 0});
        r.run(600);
        bool r7 = false, r11 = false;
        for (size_t k = zeroAt; k < r.out.size(); ++k) {
            const auto& e = r.out[k];
            if (e.type != uasf::MidiEventType::ControlChange || e.channel != 8) continue;
            r7 |= e.data1 == 7 && e.data2 == 96; r11 |= e.data1 == 11 && e.data2 == 127;
        }
        TEST("section entry after Ending CC7=0 restores CC7", r7);
        TEST("section entry after Ending CC11=0 restores CC11", r11);
    }
    std::printf("%s (%d failures)\n", failures ? "FAILED" : "ALL PASSED", failures);
    return failures ? 1 : 0;
}
