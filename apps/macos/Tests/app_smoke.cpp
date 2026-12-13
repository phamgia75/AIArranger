// P2.5 UI smoke test: the real LiveHostComponent (the app's window content),
// driven only through what a user can reach: buttons found by their visible
// text, clicked with triggerClick(), the JUCE message loop run, and the labels
// the user sees read back. No hardware: no output is selected and
// AIARR_MIDI_HW_TX=0 blocks any send at the CoreMIDI boundary.

#include <juce_gui_extra/juce_gui_extra.h>
#include "../Source/LiveHostComponent.h"
#include "../Source/ResourcesComponent.h"
#include "../Source/StudioComponent.h"
#include "../Source/StudioMenu.h"
#include "engine/uasf/deserializer.h"
#include "engine/uasf/serializer.h"
#include "jobs/export_specs.h"
#include "jobs/import_kit.h"
#include "media/kst_diff.h"
#include "media/sound/additive_source.h"
#include "media/sound/drum_source.h"
#include "media/sound/package_writer.h"
#include "media/sound/wav_writer.h"
#include "../../../tests/support/korg_fixture.h"
#include "../../../tests/support/panative_fixture.h"
#include <chrono>
#include <set>
#include <csignal>
#include <mach/mach.h>
#include <fstream>
#include <cmath>
#include <unistd.h>
#include <cstdio>
#include <cstdlib>
#include <sys/resource.h>
#include <chrono>
#include <ctime>

static int failures = 0, passes = 0;
#define TEST(name, expr) do { \
    if (!(expr)) { std::fprintf(stderr, "  FAIL: %s\n", name); ++failures; } \
    else { std::printf("  PASS: %s\n", name); ++passes; } } while (0)

static void pump(int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil(ms); }
// The leftover banner is listed on a worker thread (Codex r2 #2): wait until the newest listing has landed.
static void settleLeftovers(ai_arranger::app::StudioComponent& s) { for (int i = 0; i < 500 && s.leftoversChecking(); ++i) pump(10); }
static std::string slurp(const std::filesystem::path& p) { std::ifstream f(p, std::ios::binary); return {std::istreambuf_iterator<char>(f), {}}; }

// Per-phase timing (instrumentation only, no check): wall vs process CPU (all threads; children separately) and the
// 1-minute load average. CPU tracking wall under load = slow; wall growing with flat CPU = blocked or starved.
// "phase-start" lines carry the epoch second so a harness can sample a stalled phase.
static void phase(const char* next) {
    static std::string name;
    static double wall0 = 0, cpu0 = 0, child0 = 0;
    const auto secs = [](const timeval& t) { return double(t.tv_sec) + double(t.tv_usec) / 1e6; };
    rusage self{}, kids{};
    getrusage(RUSAGE_SELF, &self);
    getrusage(RUSAGE_CHILDREN, &kids);
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    const double cpu = secs(self.ru_utime) + secs(self.ru_stime), child = secs(kids.ru_utime) + secs(kids.ru_stime);
    double load[1] = {0};
    getloadavg(load, 1);
    if (!name.empty())
        std::printf("  phase-end: %-38s wall %7.2fs  cpu %7.2fs  cpu/wall %4.2f  child-cpu %6.2fs  load1 %5.1f\n", name.c_str(), wall - wall0,
                    cpu - cpu0, (cpu - cpu0) / std::max(wall - wall0, 1e-3), child - child0, load[0]);
    name = next ? next : "";
    wall0 = wall, cpu0 = cpu, child0 = child;
    if (next) std::printf("  phase-start: %s at %lld\n", next, (long long)std::time(nullptr));
}

template <typename T>
static T* find(juce::Component& root, const juce::String& textPrefix) {
    for (auto* c : root.getChildren()) {
        if (auto* b = dynamic_cast<juce::Button*>(c); b && std::is_base_of_v<juce::Button, T>)
            if (b->getButtonText() == textPrefix) return dynamic_cast<T*>(c);
        if (auto* l = dynamic_cast<juce::Label*>(c); l && std::is_same_v<T, juce::Label>)
            if (l->getText().startsWith(textPrefix)) return dynamic_cast<T*>(c);
        if (auto* s = dynamic_cast<juce::Slider*>(c); s && std::is_same_v<T, juce::Slider>)
            return dynamic_cast<T*>(c);
    }
    return nullptr;
}

static void click(juce::Component& root, const char* text) {
    if (auto* b = find<juce::Button>(root, text)) b->triggerClick();
    else { std::fprintf(stderr, "  FAIL: no button '%s'\n", text); ++failures; }
    pump(60);
}

// Disabled buttons under root that give no reason (tooltip = VoiceOver help); checked while work runs, when buttons go off
static juce::StringArray silentDisabled(juce::Component& root) {
    juce::StringArray out;
    std::function<void(juce::Component&)> walk = [&](juce::Component& c) {
        if (auto* b = dynamic_cast<juce::Button*>(&c); b && !b->isEnabled() && b->getTooltip().trim().isEmpty()) out.add(b->getButtonText());
        for (auto* k : c.getChildren()) walk(*k);
        if (auto* t = dynamic_cast<juce::TabbedComponent*>(&c))   // only the current tab's page is a child
            for (int i = 0; i < t->getNumTabs(); ++i)
                if (auto* p = t->getTabContentComponent(i); p && p->getParentComponent() != t) walk(*p);
    };
    walk(root);
    for (const auto& n : out) std::printf("  info: disabled without a reason while busy: %s\n", n.toRawUTF8());
    return out;
}

static juce::String section(juce::Component& root) {
    auto* l = find<juce::Label>(root, "Section:");
    return l ? l->getText() : juce::String();
}

// ── AIMT-M4C: internal GM synth bus ────────────────────────────────────
namespace m4c {
using namespace ai_arranger;
using app::MidiSynthBus; using app::MidiEventRing; using app::SynthMidi; using app::TapMidiOutputProvider; using app::IMidiAudioSynth;

// Deterministic synth: while any note is held it renders a constant `amp` (DC) on both channels, so the crossfade maths are exact.
struct FakeState { int prepares = 0, releases = 0, resets = 0, renders = 0, maxN = 0, destroyed = 0; double rate = 0; int soundOffs = 0; };
struct FakeSynth final : IMidiAudioSynth {
    FakeSynth(std::shared_ptr<FakeState> s, bool fail = false, float a = 0.4f) : st(std::move(s)), failPrepare(fail), amp(a) {}
    ~FakeSynth() override { ++st->destroyed; }
    bool prepare(double sr, int) override { ++st->prepares; if (failPrepare) return false; st->rate = sr; notes.fill(0); return true; }
    void release() override { ++st->releases; notes.fill(0); }
    void resetOffRt() override { ++st->resets; notes.fill(0); }
    void midi(uint8_t s, uint8_t a, uint8_t b) noexcept override {
        const uint8_t t = s & 0xF0, ch = s & 0x0F;
        ++evCount;
        if (log.size() < log.capacity()) log.push_back({s, a, b});
        if (t == 0xB0 && a == 121) ++n121;
        if (t == 0xC0) { prog[ch] = a; progAt[ch] = evCount; }
        else if (t == 0xE0) bend[ch] = a | (b << 7);
        else if (t == 0xB0 && a != 120 && a != 123 && a != 121) cc[ch][a] = b;
        if (t == 0x90 && b > 0) { notes[ch * 128 + a] = 1; if (firstNoteOn < 0) firstNoteOn = evCount; }
        else if (t == 0x80 || t == 0x90) notes[ch * 128 + a] = 0;
        else if (t == 0xB0 && (a == 120 || a == 123)) { if (a == 120 && ch == 0) ++st->soundOffs; for (int n = 0; n < 128; ++n) notes[ch * 128 + n] = 0; }
    }
    bool render(float* l, float* r, int n) noexcept override {
        ++st->renders; st->maxN = std::max(st->maxN, n);
        const float v = held() ? amp : 0.f;
        for (int i = 0; i < n; ++i) l[i] = r[i] = v;
        return true;
    }
    bool held() const { for (auto x : notes) if (x) return true; return false; }
    std::shared_ptr<FakeState> st; bool failPrepare; float amp; std::array<uint8_t, 16 * 128> notes{};
    long evCount = 0, firstNoteOn = -1; int prog[16] = {-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1}; long progAt[16] = {};
    int cc[16][128] = {}; int bend[16] = {}; int n121 = 0; std::vector<std::array<uint8_t, 3>> log = [] { std::vector<std::array<uint8_t, 3>> v; v.reserve(1 << 15); return v; }();
    long indexOf(uint8_t st, int d1 = -1, int d2 = -1, long from = 0) const { for (long i = from; i < long(log.size()); ++i) if (log[i][0] == st && (d1 < 0 || log[i][1] == d1) && (d2 < 0 || log[i][2] == d2)) return i; return -1; }
    long count(uint8_t st, int d1 = -1) const { long n = 0; for (auto& l : log) n += l[0] == st && (d1 < 0 || l[1] == d1); return n; }
};
struct StubOut final : midi::IMidiOutputProvider {
    std::vector<midi::MidiOutDeviceInfo> enumerate() override { return {}; }
    bool select(int) override { return true; }
    int selected() const override { return -1; }
    bool hasLiveDestination() const override { return false; }
    bool send(const uasf::MidiEvent&) override { ++sent; return result; }
    uint64_t dispatchedCount() const override { return sent; }
    uint64_t sent = 0; bool result = true;
};
static uasf::MidiEvent ev(uasf::MidiEventType t, int ch, int d1, int d2) { return {t, uint8_t(ch), uint8_t(d1), uint8_t(d2), 0}; }
static double rms(const float* p, int n) { double a = 0; for (int i = 0; i < n; ++i) a += double(p[i]) * p[i]; return n ? std::sqrt(a / n) : 0.0; }
static bool near(float a, float b, float tol = 2e-3f) { return std::fabs(a - b) <= tol; }

static void run() {
    phase("m4c synth bus");
    using uasf::MidiEventType;
    {   // ring + tap: mirroring, overflow, stuck-note prevention
        StubOut stub; TapMidiOutputProvider tap(stub);
        auto st = std::make_shared<FakeState>();
        MidiSynthBus bus(tap.ring());
        bus.setSynth(std::make_unique<FakeSynth>(st));
        TEST("M4C bus: prepare at a valid rate succeeds, ready()", bus.prepare(48000.0) && bus.ready() && st->rate == 48000.0);
        TEST("M4C bus: invalid rates (3999, 192001, NaN, Inf) fail closed and leave the bus silent",
             !bus.prepare(3999.0) && !bus.ready() && !bus.prepare(192001.0) && !bus.prepare(std::nan("")) && !bus.prepare(INFINITY) && !bus.ready());
        bus.prepare(48000.0);
        stub.result = false;
        const bool fwd = !tap.send(ev(MidiEventType::NoteOn, 0, 60, 100)) && stub.sent == 1;
        stub.result = true;
        TEST("M4C tap: external MIDI output is called first and its result returned (the tap itself has no on/off flag to race)", fwd);
        const uint32_t tail0 = tap.ring().tailSnapshot();
        tap.send(ev(MidiEventType::TimingClock, 0, 0, 0)); tap.send(ev(MidiEventType::Start, 0, 0, 0));
        TEST("M4C tap: real-time clock/start are not mirrored", tap.ring().tailSnapshot() == tail0);
        tap.send(ev(MidiEventType::NoteOff, 0, 60, 0));   // the forwarded NoteOn above is mirrored too
        tap.send(ev(MidiEventType::NoteOn, 3, 64, 90));
        bus.beginBlock(); bus.renderChunk(64);
        TEST("M4C bus: a mirrored NoteOn (channel 3) reaches the synth and is audible on the bus", near(bus.left()[63], 0.4f) && near(bus.right()[63], 0.4f));
        tap.send(ev(MidiEventType::NoteOff, 3, 64, 0));
        bus.beginBlock(); bus.renderChunk(64);
        TEST("M4C bus: the matching NoteOff silences it", bus.left()[63] == 0.f);
        // Stop = in-band silence marker, ordered after the notes before it and before the notes after it
        tap.send(ev(MidiEventType::NoteOn, 0, 60, 100)); tap.send(ev(MidiEventType::Stop, 0, 0, 0)); tap.send(ev(MidiEventType::NoteOn, 1, 62, 100));
        bus.beginBlock(); bus.renderChunk(32);
        TEST("M4C bus: Stop silences earlier notes synchronously, notes queued after it still sound", near(bus.left()[31], 0.4f));
        tap.send(ev(MidiEventType::Stop, 0, 0, 0));
        bus.beginBlock(); bus.renderChunk(32);
        TEST("M4C bus: Stop alone -> total silence (CC120/CC123/CC121 on all 16 channels)", bus.left()[31] == 0.f && st->soundOffs >= 1);
        // overflow: Note On, then flood past capacity (the Note Off is dropped) -> all-sound-off, no stuck note
        tap.send(ev(MidiEventType::NoteOn, 0, 60, 100));
        bus.beginBlock();                                                  // note is now sounding
        int dropped = 0;
        for (uint32_t i = 0; i < MidiEventRing::kCapacity + 50; ++i) dropped += !tap.ring().push({0x90, 70, 0});
        tap.ring().push({0x80, 60, 0});
        bus.beginBlock(); bus.renderChunk(32);
        TEST("M4C ring: overflow is reported (events dropped, never blocked/overwritten) and answered with all-sound-off: no stuck note",
             dropped > 0 && bus.left()[31] == 0.f);
        tap.send(ev(MidiEventType::NoteOn, 5, 50, 100));
        bus.beginBlock(); bus.renderChunk(32);
        TEST("M4C ring: normal service resumes after an overflow", near(bus.left()[31], 0.4f));
        bus.requestSilence(); tap.send(ev(MidiEventType::NoteOn, 6, 50, 100));
        bus.beginBlock(); bus.renderChunk(32);
        TEST("M4C bus: requestSilence (toggle / output switch) drops the queue and every voice", bus.left()[31] == 0.f);
        bus.setSynth(nullptr);
        bus.beginBlock(); bus.renderChunk(16);
        TEST("M4C bus: no synth -> silent bus, no crash", !bus.ready() && bus.left()[15] == 0.f && st->destroyed == 1);
    }
    {   // unavailable synth degrades honestly
        auto st = std::make_shared<FakeState>();
        StubOut stub; TapMidiOutputProvider tap(stub); MidiSynthBus bus(tap.ring());
        bus.setSynth(std::make_unique<FakeSynth>(st, true));
        const bool p = bus.prepare(48000.0);
        bus.beginBlock(); bus.renderChunk(64);
        TEST("M4C bus: a synth that fails to initialise leaves ready()==false and a silent MIDI bus", !p && !bus.ready() && bus.left()[0] == 0.f);
    }
    {   // component wiring: fake synth + non-silent reference, exact equal-power blend, oversized block, restart, teardown
        auto st = std::make_shared<FakeState>();
        {
            auto host = std::make_unique<app::LiveHostComponent>();
            pump(100);
            TEST("M4C UI: the internal-synth toggle exists and defaults ON", find<juce::ToggleButton>(*host, "Internal GM synth") != nullptr && host->internalSynthWanted());
            host->synthBusForTest().setSynth(std::make_unique<FakeSynth>(st));
            TEST("M4C UI: prepare at the device rate", host->synthBusForTest().prepare(48000.0) && st->rate == 48000.0);
            ui::live::ReferenceAudioBuffer ref;
            ref.sample_rate = 48000; ref.num_frames = 48000; ref.left.assign(48000, 0.5f); ref.right.assign(48000, 0.5f);
            std::string err;
            TEST("M4C UI: a non-silent (DC 0.5) Original reference publishes", host->crossfade().publishBuffer(std::move(ref), &err));
            host->setAudioBusActiveForTest(48000.0, true);
            pump(50);
            TEST("M4C UI: status text says the internal GM synth is the MIDI side", host->internalSynthActive() && host->balanceLabelText().contains("internal GM synth") && host->synthBusForTest().wanted());
            auto waitFor = [&](auto pred) { for (int i = 0; i < 500 && !pred(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2)); return pred(); };
            find<juce::Button>(*host, "Start")->onClick();
            const bool playing = waitFor([&] { return host->enginePlaying() && host->isReferenceAudioGatedPlaying(); });
            host->pauseEngineTickForTest(true);                            // the tap's producer is quiesced: this thread is the only one pushing
            TEST("M4C UI: transport playing gates the Original on", playing);
            host->synthTapForTest().mirror(ev(MidiEventType::NoteOn, 0, 60, 100));
            std::vector<float> L(480), R(480);
            auto settle = [&](float bal) { host->crossfade().setBalance(bal); for (int k = 0; k < 6; ++k) host->renderBusForTest(L.data(), R.data(), 480); };
            settle(0.f);   TEST("M4C mix: balance 0.0 = 100% Original (0.5), MIDI synth (0.4) absent", near(L[479], 0.5f) && near(R[0], 0.5f));
            settle(0.5f);  TEST("M4C mix: balance 0.5 = equal-power blend of BOTH, (0.5+0.4)/sqrt(2)", near(L[479], 0.9f * 0.70710678f) && near(R[100], 0.9f * 0.70710678f));
            settle(1.f);   TEST("M4C mix: balance 1.0 = 100% MIDI synth (0.4), Original absent", near(L[479], 0.4f) && near(R[0], 0.4f));
            {   // a host block larger than the synth chunk is sliced, never overrun
                std::vector<float> bigL(4096 + 8, -7.f), bigR(4096 + 8, -7.f);
                st->maxN = 0;
                host->renderBusForTest(bigL.data(), bigR.data(), 4096);
                bool ok = st->maxN <= MidiSynthBus::kChunk && st->maxN > 0;
                for (int i = 0; i < 4096; ++i) ok = ok && near(bigL[i], 0.4f) && near(bigR[i], 0.4f);
                for (int i = 4096; i < 4104; ++i) ok = ok && bigL[i] == -7.f && bigR[i] == -7.f;
                TEST("M4C RT: a 4096-frame device block is rendered in <=512-frame slices, output exact, no write past the block", ok);
            }
            host->synthTapForTest().mirror(ev(MidiEventType::Stop, 0, 0, 0));
            host->renderBusForTest(L.data(), R.data(), 480);
            TEST("M4C RT: Stop/PANIC marker -> the MIDI bus is silent in the very next block", near(L[479], 0.f, 1e-6f) && near(R[0], 0.f, 1e-6f));
            host->synthTapForTest().mirror(ev(MidiEventType::NoteOn, 0, 60, 100));
            host->renderBusForTest(L.data(), R.data(), 480);
            const int resetsBefore = st->resets;
            host->deviceStoppedForTest();                                   // device stop/restart: every voice reset, tap off
            host->renderBusForTest(L.data(), R.data(), 480);
            TEST("M4C RT: device stop resets the synth, deactivates the bus and leaves no stale audio", st->resets == resetsBefore + 1 && !host->audioBusActive() && L[479] == 0.f && R[479] == 0.f);
            host->synthBusForTest().prepare(44100.0);
            TEST("M4C RT: re-prepare at a new sample rate (44.1 kHz) re-initialises the synth", st->rate == 44100.0 && host->synthBusForTest().ready());
            host->setInternalSynthWanted(false);
            TEST("M4C UI: toggle OFF -> bus gate closed, status says the internal synth is off", !host->synthBusForTest().wanted() && !host->internalSynthActive());
            host->pauseEngineTickForTest(false);
        }
        TEST("M4C teardown: destroying the host released and destroyed the synth exactly once", st->destroyed == 1 && st->releases >= 1);
    }
    {   // real Apple DLSMusicDevice
        auto synth = app::makeAppleGmSynth();
        if (!synth->prepare(48000.0, MidiSynthBus::kChunk)) {
            std::printf("  info: DLSMusicDevice unavailable here; real-synth checks skipped\n");
            TEST("M4C DLS: unavailable synth fails prepare() cleanly and render() writes nothing", !synth->render(nullptr, nullptr, 0));
        } else {
            synth->release();
            StubOut stub; TapMidiOutputProvider tap(stub);
            MidiSynthBus bus(tap.ring());
            bus.setSynth(std::move(synth));
            TEST("M4C DLS: initialises at 48 kHz", bus.prepare(48000.0));
            auto energy = [&](int blocks) { double e = 0; bool fin = true; for (int b = 0; b < blocks; ++b) { bus.beginBlock(); bus.renderChunk(MidiSynthBus::kChunk);
                for (int i = 0; i < MidiSynthBus::kChunk; ++i) fin = fin && std::isfinite(bus.left()[i]) && std::isfinite(bus.right()[i]);
                e = std::max(e, std::max(rms(bus.left(), MidiSynthBus::kChunk), rms(bus.right(), MidiSynthBus::kChunk))); } return fin ? e : -1.0; };
            TEST("M4C DLS: idle synth renders silence", energy(4) < 1e-6);
            tap.send(ev(MidiEventType::ProgramChange, 0, 0, 0));
            for (int n : {60, 64, 67}) tap.send(ev(MidiEventType::NoteOn, 0, n, 110));
            const double on = energy(60);
            std::printf("  info: DLS note-on peak block RMS = %.5f\n", on);
            TEST("M4C DLS: a NoteOn chord renders real, finite, audible stereo audio (RMS > 1e-3)", on > 1e-3);
            tap.send(ev(MidiEventType::Stop, 0, 0, 0));
            energy(1);                                                     // the one-chunk mute ramp
            const double off = energy(8);
            std::printf("  info: DLS after the Stop marker, post-ramp RMS = %.7f\n", off);
            TEST("M4C DLS: Stop/PANIC (CC120/CC123 x16 + bus mute) -> exact silence from the block after the ramp, even over DLS release/reverb tails", off == 0.0);
            tap.send(ev(MidiEventType::NoteOn, 0, 72, 110));
            TEST("M4C DLS: the next Note On lifts the mute and sounds again", energy(40) > 1e-3);
            for (int n : {60, 64}) tap.send(ev(MidiEventType::NoteOn, 0, n, 110));
            energy(20);
            bus.silenceOffRt();                                            // AudioUnitReset path
            energy(1);
            TEST("M4C DLS: AudioUnitReset (device stop path) leaves no stale audio after the in-flight block", energy(6) == 0.0);
            TEST("M4C DLS: re-prepare at 44.1 kHz and 96 kHz, still audible", bus.prepare(44100.0) && bus.prepare(96000.0) && (tap.send(ev(MidiEventType::NoteOn, 0, 60, 110)), energy(60) > 1e-3));
            bus.shutdown(); bus.shutdown();
            TEST("M4C DLS: teardown is idempotent and the bus is silent after it", !bus.ready() && (bus.beginBlock(), bus.renderChunk(64), bus.left()[63] == 0.f));
        }
    }
    {   // AIMT-M4C audit round 1, P1-3: a producer that was already past its (former) enabled check pushes a NoteOn after the switch-off
        auto st = std::make_shared<FakeState>(); auto* fk = new FakeSynth(st);
        StubOut stub; TapMidiOutputProvider tap(stub); MidiSynthBus bus(tap.ring());
        bus.setSynth(std::unique_ptr<IMidiAudioSynth>(fk)); bus.prepare(48000.0);
        tap.send(ev(MidiEventType::NoteOn, 0, 60, 100));
        bus.beginBlock(); bus.renderChunk(32);
        const bool was = near(bus.left()[31], 0.4f);
        bus.setWanted(false);
        bus.beginBlock(); bus.renderChunk(32);                          // the audio thread processes OFF + silence
        const bool offSilent = bus.left()[31] == 0.f && !fk->held();
        tap.send(ev(MidiEventType::NoteOn, 0, 61, 100));                // the delayed producer's stale NoteOn lands now
        bus.beginBlock(); bus.renderChunk(32);
        TEST("M4C P1-3: a stale NoteOn enqueued after the OFF block was processed is dropped; the synth stays silent while OFF", was && offSilent && !fk->held() && bus.left()[31] == 0.f);
        tap.send(ev(MidiEventType::NoteOn, 0, 62, 100)); tap.send(ev(MidiEventType::NoteOff, 0, 62, 0));   // stale pair seen only after ON
        bus.setWanted(true);
        bus.beginBlock(); bus.renderChunk(32);
        TEST("M4C P1-3: a stale NoteOn/NoteOff pair that straddles the ON edge cannot leave a stuck note", !fk->held() && bus.left()[31] == 0.f);
        for (int i = 0; i < 1000; ++i) { tap.send(ev(MidiEventType::NoteOn, 1, 70, 100)); tap.send(ev(MidiEventType::NoteOff, 1, 70, 0));
            if (i % 100 == 0) { bus.setWanted(i % 200 != 0); } bus.beginBlock(); }
        bus.setWanted(false); bus.beginBlock();
        TEST("M4C P1-3: 1000 note pairs across repeated ON/OFF toggles end with no sounding voice", !fk->held());
    }
    {   // round 1, P2: program / controller changes while OFF are replayed on ON, before the first note; post-ON notes are not discarded
        auto st = std::make_shared<FakeState>(); auto* fk = new FakeSynth(st);
        StubOut stub; TapMidiOutputProvider tap(stub); MidiSynthBus bus(tap.ring());
        bus.setSynth(std::unique_ptr<IMidiAudioSynth>(fk)); bus.prepare(48000.0);
        tap.send(ev(MidiEventType::ProgramChange, 2, 5, 0));
        bus.beginBlock();
        bus.setWanted(false); bus.beginBlock();
        tap.send(ev(MidiEventType::ControlChange, 2, 0, 1)); tap.send(ev(MidiEventType::ControlChange, 2, 32, 2));
        tap.send(ev(MidiEventType::ProgramChange, 2, 40, 0)); tap.send(ev(MidiEventType::ControlChange, 2, 7, 90));
        tap.send(ev(MidiEventType::ControlChange, 2, 10, 20)); tap.send(ev(MidiEventType::ControlChange, 2, 11, 80));
        tap.send(ev(MidiEventType::ControlChange, 2, 64, 127)); tap.send(ev(MidiEventType::PitchBend, 2, 0x10, 0x50));
        bus.beginBlock();                                                // still OFF: dropped from the queue, kept in the shadow
        TEST("M4C P2: while OFF nothing reaches the synth (program stays at the pre-OFF value)", fk->prog[2] == 5 && fk->cc[2][7] == 0);
        bus.setWanted(true);
        tap.send(ev(MidiEventType::NoteOn, 2, 60, 100));                 // produced right after ON, before the next audio block
        bus.beginBlock(); bus.renderChunk(32);
        TEST("M4C P2: ON restores program 40, bank 1/2, vol 90, pan 20, expr 80, sustain 127 and the bend on channel 3",
             fk->prog[2] == 40 && fk->cc[2][0] == 1 && fk->cc[2][32] == 2 && fk->cc[2][7] == 90 && fk->cc[2][10] == 20 && fk->cc[2][11] == 80 &&
             fk->cc[2][64] == 127 && fk->bend[2] == (0x10 | (0x50 << 7)));
        TEST("M4C P2: the replay precedes the first note, and the note queued right after ON is NOT discarded (audible)",
             fk->progAt[2] > 0 && fk->progAt[2] < fk->firstNoteOn && near(bus.left()[31], 0.4f));
        bus.setWanted(false); bus.beginBlock(); bus.setWanted(true); tap.send(ev(MidiEventType::NoteOn, 3, 62, 100));
        bus.beginBlock(); bus.renderChunk(32);
        TEST("M4C P2: a second OFF->ON cycle plays its first note too", near(bus.left()[31], 0.4f));
    }
    {   // round 1, P1-2: the REAL host Stop / PANIC / output switch (the engine emits Note Offs and CCs, never a Stop MIDI event)
        for (const bool realDls : {false, true}) {
            for (const char* how : {"PANIC", "Stop", "output switch"}) {
                auto st = std::make_shared<FakeState>();
                auto host = std::make_unique<app::LiveHostComponent>();
                pump(50);
                if (!realDls) host->synthBusForTest().setSynth(std::make_unique<FakeSynth>(st));
                const bool prepared = host->synthBusForTest().prepare(48000.0);
                if (!prepared) { std::printf("  info: synth unavailable (%s %s); skipped\n", realDls ? "DLS" : "fake", how); continue; }
                host->setAudioBusActiveForTest(48000.0, true);
                const juce::String name = juce::String("M4C P1-2 (") + (realDls ? "real DLSMusicDevice" : "fake synth") + ", " + how + ")";
                auto waitFor = [&](auto pred) { for (int i = 0; i < 500 && !pred(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2)); return pred(); };
                if (juce::String(how) == "Stop") { find<juce::Button>(*host, "Start")->onClick(); waitFor([&] { return host->enginePlaying(); }); }
                host->pauseEngineTickForTest(true);                           // the tap's producer is quiesced: this thread alone pushes the notes
                for (int n : {60, 64, 67}) host->synthTapForTest().mirror(ev(MidiEventType::NoteOn, 0, n, 110));
                std::vector<float> L(480), R(480);
                auto rmsNow = [&] { host->renderBusForTest(L.data(), R.data(), 480); return std::max(rms(L.data(), 480), rms(R.data(), 480)); };
                double peak = 0; for (int i = 0; i < 80; ++i) peak = std::max(peak, rmsNow());
                host->pauseEngineTickForTest(false);
                if (juce::String(how) == "output switch") host->switchOutputForTest(-1);
                else if (juce::String(how) == "Stop") find<juce::Button>(*host, "Stop")->onClick();
                else find<juce::Button>(*host, "PANIC")->onClick();
                const bool silent = waitFor([&] { rmsNow(); return rmsNow() == 0.0; });
                TEST((name + ": notes were sounding, then the executed command silences the bus exactly").toRawUTF8(), peak > (realDls ? 1e-3 : 0.1) && silent);
                if (!realDls) TEST((name + ": the synth received all-sound-off (CC120/123 x16)").toRawUTF8(), st->soundOffs >= 1);
            }
        }
    }
    {   // round 2, P1-1 + P2-1: generation-tagged toggle
        auto st = std::make_shared<FakeState>(); auto* fk = new FakeSynth(st);
        StubOut stub; TapMidiOutputProvider tap(stub); MidiSynthBus bus(tap.ring());
        bus.setSynth(std::unique_ptr<IMidiAudioSynth>(fk)); bus.prepare(48000.0);
        bus.beginBlock();
        tap.send(ev(MidiEventType::NoteOn, 0, 60, 100)); bus.beginBlock(); bus.renderChunk(32);
        const bool sounding = fk->held() && near(bus.left()[31], 0.4f);
        const int offs = st->soundOffs;
        bus.setWanted(false); bus.setWanted(true);                       // OFF then ON before a single audio callback
        bus.beginBlock(); bus.renderChunk(32);
        TEST("M4C R2 P1-1: OFF->ON between two audio blocks still silences the old voices (all-sound-off fired, no held note)",
             sounding && st->soundOffs > offs && !fk->held() && bus.left()[31] == 0.f);
        bus.setWanted(false); bus.beginBlock();
        tap.send(ev(MidiEventType::NoteOn, 0, 61, 100));                 // produced while OFF, after the last OFF callback
        bus.setWanted(true);
        bus.beginBlock(); bus.renderChunk(32);
        TEST("M4C R2 P2-1: a Note On produced while OFF never sounds when ON arrives", !fk->held() && bus.left()[31] == 0.f);
        tap.send(ev(MidiEventType::NoteOn, 0, 62, 100));
        bus.beginBlock(); bus.renderChunk(32);
        TEST("M4C R2 P2-1: a Note On produced after ON does sound", fk->held() && near(bus.left()[31], 0.4f));
        // a delayed producer that captured the old generation before the toggle
        const uint64_t oldGen = MidiEventRing::genOf(tap.ring().toggleState());
        bus.setWanted(false); bus.beginBlock();
        tap.ring().pushWithGen({0x90, 63, 100}, oldGen);
        bus.beginBlock(); bus.renderChunk(32);
        const bool offQuiet = !fk->held() && bus.left()[31] == 0.f;
        bus.setWanted(true); bus.beginBlock();
        tap.ring().pushWithGen({0x90, 64, 100}, oldGen);
        tap.ring().pushWithGen({0xB0 | 3, 7, 77}, oldGen);                // stale controller: tracked and applied, never a note
        bus.beginBlock(); bus.renderChunk(32);
        TEST("M4C R2 P1-1: a producer that read the pre-toggle generation cannot start a note (OFF or after ON); its controller still lands",
             offQuiet && !fk->held() && fk->cc[3][7] == 77);
    }
    {   // round 2, P2-2: a bank select is pending until the next Program Change
        auto st = std::make_shared<FakeState>(); auto* fk = new FakeSynth(st);
        StubOut stub; TapMidiOutputProvider tap(stub); MidiSynthBus bus(tap.ring());
        bus.setSynth(std::unique_ptr<IMidiAudioSynth>(fk)); bus.prepare(48000.0);
        bus.beginBlock();
        tap.send(ev(MidiEventType::ControlChange, 0, 0, 0)); tap.send(ev(MidiEventType::ProgramChange, 0, 10, 0));
        bus.beginBlock();
        bus.setWanted(false); bus.beginBlock();
        tap.send(ev(MidiEventType::ControlChange, 0, 0, 1));              // Bank 1 selected while OFF, no Program Change yet
        bus.beginBlock();
        fk->log.clear();
        bus.setWanted(true); bus.beginBlock();
        const long bank0 = fk->indexOf(0xB0, 0, 0), pc = fk->indexOf(0xC0, 10), bank1 = fk->indexOf(0xB0, 0, 1);
        TEST("M4C R2 P2-2: ON replays committed Bank 0 + Program 10 first, then the pending Bank 1 with NO extra Program Change",
             bank0 >= 0 && pc > bank0 && bank1 > pc && fk->count(0xC0) == 1);
        tap.send(ev(MidiEventType::ProgramChange, 0, 20, 0)); bus.beginBlock();
        fk->log.clear(); bus.setWanted(false); bus.beginBlock(); bus.setWanted(true); bus.beginBlock();
        const long b1 = fk->indexOf(0xB0, 0, 1), pc20 = fk->indexOf(0xC0, 20);
        TEST("M4C R2 P2-2: a later Program Change 20 commits Bank 1; the next replay is Bank 1 / Program 20 and nothing else pending", fk->prog[0] == 20 && b1 >= 0 && pc20 > b1 && fk->count(0xB0, 0) == 1);
    }
    {   // round 2, P2-3: controller state across Stop and CC121
        auto st = std::make_shared<FakeState>(); auto* fk = new FakeSynth(st);
        StubOut stub; TapMidiOutputProvider tap(stub); MidiSynthBus bus(tap.ring());
        bus.setSynth(std::unique_ptr<IMidiAudioSynth>(fk)); bus.prepare(48000.0);
        bus.beginBlock();
        tap.send(ev(MidiEventType::PitchBend, 1, 0x00, 0x60)); tap.send(ev(MidiEventType::ControlChange, 1, 64, 127));
        tap.send(ev(MidiEventType::NoteOn, 1, 60, 100)); bus.beginBlock();
        fk->log.clear();
        tap.pushSilence(); bus.beginBlock(); bus.renderChunk(32);
        const long off = fk->indexOf(0xB1, 120), bendAt = fk->indexOf(0xE1, 0x00, 0x60);
        TEST("M4C R2 P2-3: a Stop marker silences the voices, sends no CC121, and replays the bend and sustain right after (parity with the external synth)",
             !fk->held() && fk->n121 == 0 && off >= 0 && bendAt > off && fk->cc[1][64] == 127 && fk->bend[1] == (0x60 << 7) && bus.left()[31] == 0.f);
        tap.send(ev(MidiEventType::ControlChange, 1, 121, 0)); bus.beginBlock();   // an incoming Reset All Controllers (what PANIC sends)
        bus.setWanted(false); bus.beginBlock(); bus.setWanted(true); bus.beginBlock();
        TEST("M4C R2 P2-3: after CC121 the shadow is reset: a later OFF->ON restores centre bend / no sustain, not the stale values",
             fk->bend[1] == 0x2000 && fk->cc[1][64] == 0 && fk->cc[1][11] == 127);
    }
    {   // round 2, P1-2: a Note On due in the Stop tick (emitted AFTER the executed Stop) is silenced by the marker behind it
        struct Ctx { app::LiveHostComponent* host; std::atomic<bool> fired{false}; };
        for (const bool realDls : {false, true}) for (const bool urgent : {false, true}) {
            auto st = std::make_shared<FakeState>(); FakeSynth* fk = nullptr;
            auto host = std::make_unique<app::LiveHostComponent>();
            pump(50);
            if (!realDls) { fk = new FakeSynth(st); host->synthBusForTest().setSynth(std::unique_ptr<IMidiAudioSynth>(fk)); }
            if (!host->synthBusForTest().prepare(48000.0)) { std::printf("  info: synth unavailable; skipped\n"); continue; }
            host->setAudioBusActiveForTest(48000.0, true);
            const juce::String name = juce::String("M4C R2 P1-2 (") + (realDls ? "real DLS" : "fake") + (urgent ? ", urgent full-ring Stop" : ", queued Stop") + ")";
            auto waitFor = [&](auto pred) { for (int i = 0; i < 500 && !pred(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2)); return pred(); };
            if (!urgent) { find<juce::Button>(*host, "Start")->onClick(); waitFor([&] { return host->enginePlaying(); }); }
            host->pauseEngineTickForTest(true);
            Ctx ctx{host.get(), {false}};
            host->engineOutputHookForTest([](void* p, int phase) {
                auto* c = static_cast<Ctx*>(p);
                if (phase == 1 && !c->fired.load()) { c->host->synthTapForTest().mirror(ev(MidiEventType::NoteOn, 0, 72, 120)); c->host->synthTapForTest().mirror(ev(MidiEventType::NoteOn, 0, 76, 120)); c->fired.store(true); } }, &ctx);
            int queued = 0;
            if (urgent) { while (host->pushVariationForTest(0) && queued < 2000) ++queued; host->requestUrgentStopForTest(); }
            else find<juce::Button>(*host, "Stop")->onClick();
            host->pauseEngineTickForTest(false);
            const bool fired = waitFor([&] { return ctx.fired.load(); });
            std::vector<float> L(480), R(480);
            auto rmsNow = [&] { host->renderBusForTest(L.data(), R.data(), 480); return std::max(rms(L.data(), 480), rms(R.data(), 480)); };
            for (int i = 0; i < 4; ++i) rmsNow();
            double worst = 0; for (int i = 0; i < 120; ++i) worst = std::max(worst, rmsNow());   // not just one silent block: every later block too
            { const juce::String t = name + ": the Stop-tick Note On is followed by the marker, so nothing lingers (120 blocks exactly silent)"; TEST(t.toRawUTF8(), fired && worst == 0.0 && (!fk || !fk->held())); }
            host->pauseEngineTickForTest(true); host->engineOutputHookForTest(nullptr, nullptr); host->pauseEngineTickForTest(false);
        }
    }
    {   // round 3, P1-1: a newer-generation entry is never consumed under an older toggle snapshot
        struct Ctx { MidiSynthBus* bus; TapMidiOutputProvider* tap; bool toggleTo; int note; bool done = false; };
        const auto hook = [](void* p) { auto* c = static_cast<Ctx*>(p); if (c->done) return; c->done = true; c->bus->setWanted(c->toggleTo); c->tap->send(ev(uasf::MidiEventType::NoteOn, 0, c->note, 100)); };
        {   // ON -> OFF during the drain, an OFF-era Note On arrives
            auto st = std::make_shared<FakeState>(); auto* fk = new FakeSynth(st);
            StubOut stub; TapMidiOutputProvider tap(stub); MidiSynthBus bus(tap.ring());
            bus.setSynth(std::unique_ptr<IMidiAudioSynth>(fk)); bus.prepare(48000.0); bus.beginBlock();
            tap.send(ev(MidiEventType::NoteOn, 0, 60, 100));
            Ctx c{&bus, &tap, false, 61}; bus.setSnapshotHookForTest(hook, &c);
            bus.beginBlock();
            const bool oldKept = fk->notes[60] == 1, offEraBlocked = fk->notes[61] == 0;
            bus.setSnapshotHookForTest(nullptr, nullptr);
            bus.beginBlock(); bus.renderChunk(32);
            TEST("M4C R3 P1-1: toggling ON->OFF during the drain: the OFF-era Note On is not forwarded under the ON snapshot, and nothing sounds after the next block",
                 oldKept && offEraBlocked && !fk->held() && bus.left()[31] == 0.f);
        }
        {   // OFF -> ON during the drain, a post-ON Note On arrives
            auto st = std::make_shared<FakeState>(); auto* fk = new FakeSynth(st);
            StubOut stub; TapMidiOutputProvider tap(stub); MidiSynthBus bus(tap.ring());
            bus.setSynth(std::unique_ptr<IMidiAudioSynth>(fk)); bus.prepare(48000.0); bus.setWanted(false); bus.beginBlock();
            Ctx c{&bus, &tap, true, 62}; bus.setSnapshotHookForTest(hook, &c);
            bus.beginBlock();
            const bool notDiscardedYet = fk->notes[62] == 0;       // still queued, not eaten by the OFF snapshot
            bus.setSnapshotHookForTest(nullptr, nullptr);
            bus.beginBlock(); bus.renderChunk(32);
            TEST("M4C R3 P1-1: toggling OFF->ON during the drain: the post-ON Note On survives the OFF snapshot and plays on the next block",
                 notDiscardedYet && fk->notes[62] == 1 && near(bus.left()[31], 0.4f));
        }
    }
    {   // round 3, P1-3: a producer that keeps refilling the ring cannot stretch beginBlock() past the entries queued when it started
        auto st = std::make_shared<FakeState>(); auto* fk = new FakeSynth(st);
        StubOut stub; TapMidiOutputProvider tap(stub); MidiSynthBus bus(tap.ring());
        bus.setSynth(std::unique_ptr<IMidiAudioSynth>(fk)); bus.prepare(48000.0); bus.beginBlock();
        std::atomic<bool> stop{false};
        std::thread prod([&] { uint8_t v = 0; while (!stop.load()) { tap.send(ev(MidiEventType::ControlChange, 0, 7, v++ & 0x7F)); tap.send(ev(MidiEventType::NoteOn, 1, 60, 100)); tap.send(ev(MidiEventType::NoteOff, 1, 60, 0)); } });
        uint32_t worst = 0; bool bounded = true;
        for (int i = 0; i < 3000; ++i) {
            if (i % 3 == 0) bus.requestSilence();                              // recovery path
            const uint32_t h0 = tap.ring().headSnapshot();
            bus.beginBlock();
            const uint32_t used = tap.ring().headSnapshot() - h0;
            worst = std::max(worst, used);
            bounded = bounded && used <= MidiEventRing::kCapacity;
            if (i % 50 == 0) std::this_thread::yield();
        }
        stop.store(true); prod.join();
        std::printf("  info: worst entries consumed in one block = %u (capacity %u)\n", worst, MidiEventRing::kCapacity);
        TEST("M4C R3 P1-3: with a producer refilling the ring non-stop, every block (overflow / silence recovery included) consumes <= ring capacity", bounded && worst > 0);
    }
    {   // round 3, P2-1: nothing the ring lost, or that was sent while no device ran, is lost for good
        auto st = std::make_shared<FakeState>(); auto* fk = new FakeSynth(st);
        StubOut stub; TapMidiOutputProvider tap(stub); MidiSynthBus bus(tap.ring());
        bus.setSynth(std::unique_ptr<IMidiAudioSynth>(fk));                      // device closed: not prepared, nobody consumes
        for (int i = 0; i < 1200; ++i) { tap.send(ev(MidiEventType::NoteOn, 0, 60, 100)); tap.send(ev(MidiEventType::NoteOff, 0, 60, 0)); }
        tap.send(ev(MidiEventType::ControlChange, 0, 0, 1)); tap.send(ev(MidiEventType::ControlChange, 0, 32, 3)); tap.send(ev(MidiEventType::ProgramChange, 0, 42, 0));
        tap.send(ev(MidiEventType::ControlChange, 0, 7, 99)); tap.send(ev(MidiEventType::PitchBend, 0, 0x11, 0x42));
        TEST("M4C R3 P2-1: the ring really overflowed while no device ran", tap.ring().tailSnapshot() - tap.ring().headSnapshot() == MidiEventRing::kCapacity);   // full: the rest was dropped
        bus.prepare(48000.0); bus.beginBlock();
        TEST("M4C R3 P2-1: opening the device replays Bank 1/3, Program 42, CC7 and the bend sent during the downtime (overflowed events included)",
             fk->prog[0] == 42 && fk->cc[0][0] == 1 && fk->cc[0][32] == 3 && fk->cc[0][7] == 99 && fk->bend[0] == (0x11 | (0x42 << 7)) && !fk->held());
        // overflow while the device runs
        for (int i = 0; i < 1200; ++i) { tap.send(ev(MidiEventType::NoteOn, 2, 60, 100)); tap.send(ev(MidiEventType::NoteOff, 2, 60, 0)); }
        tap.send(ev(MidiEventType::ProgramChange, 2, 17, 0)); tap.send(ev(MidiEventType::ControlChange, 2, 11, 66));
        bus.beginBlock();
        TEST("M4C R3 P2-1: overflow recovery restores the dropped Program Change 17 / CC11 and leaves no stuck note", fk->prog[2] == 17 && fk->cc[2][11] == 66 && !fk->held());
        // concurrent producer vs recovery (TSan target): the final state must win
        std::atomic<bool> stop{false}; std::atomic<int> last{0};
        std::thread prod([&] { int v = 0; while (!stop.load()) { const int p = v++ & 0x7F; tap.send(ev(MidiEventType::ProgramChange, 4, p, 0)); last.store(p); tap.send(ev(MidiEventType::NoteOn, 5, 60, 90)); tap.send(ev(MidiEventType::NoteOff, 5, 60, 0)); } });
        for (int i = 0; i < 2000; ++i) { if (i % 4 == 0) bus.requestSilence(); bus.beginBlock(); }
        stop.store(true); prod.join();
        bus.requestSilence(); bus.beginBlock();
        TEST("M4C R3 P2-1: after a concurrent burst, a recovery lands exactly on the producer's last Program Change", fk->prog[4] == last.load() && !fk->held());
    }
    {   // round 3, P2-2: a Program Change before any Bank Select commits the GM default bank 0
        auto st = std::make_shared<FakeState>(); auto* fk = new FakeSynth(st);
        StubOut stub; TapMidiOutputProvider tap(stub); MidiSynthBus bus(tap.ring());
        bus.setSynth(std::unique_ptr<IMidiAudioSynth>(fk)); bus.prepare(48000.0); bus.beginBlock();
        tap.send(ev(MidiEventType::ProgramChange, 0, 10, 0)); bus.beginBlock();
        tap.send(ev(MidiEventType::ControlChange, 0, 0, 1)); bus.beginBlock();            // pending Bank 1 while ON
        fk->log.clear();
        bus.setWanted(false); bus.beginBlock(); bus.setWanted(true); bus.beginBlock();
        const long b0 = fk->indexOf(0xB0, 0, 0), l0 = fk->indexOf(0xB0, 32, 0), pc = fk->indexOf(0xC0, 10), b1 = fk->indexOf(0xB0, 0, 1);
        TEST("M4C R3 P2-2: replay is CC0=0, CC32=0, Program 10 first, then the pending CC0=1 without a Program Change",
             b0 >= 0 && l0 >= 0 && pc > b0 && pc > l0 && b1 > pc && fk->count(0xC0) == 1);
        tap.send(ev(MidiEventType::ProgramChange, 0, 11, 0)); bus.beginBlock();
        TEST("M4C R3 P2-2: the next Program Change then commits the pending Bank 1", fk->cc[0][0] == 1 && fk->prog[0] == 11);
    }
    {   // round 3, P1-2: where the marker goes relative to the Stop tick's output (real host, hook emits the "due" notes)
        struct Ctx { app::LiveHostComponent* host; std::atomic<int> oldN{0}, newN{0}, stopN{0}; };
        auto hook = [](void* p, int phase) {
            auto* c = static_cast<Ctx*>(p);
            auto& tp = c->host->synthTapForTest();
            if (phase == 1 && c->stopN.fetch_add(1) == 0) tp.mirror(ev(MidiEventType::NoteOn, 0, 72, 120));             // due old note in the Stop tick
            else if (phase == 2 && c->oldN.fetch_add(1) == 0) tp.mirror(ev(MidiEventType::NoteOn, 0, 72, 120));        // due old note in the Stop flush
            else if (phase == 3 && c->newN.fetch_add(1) == 0) tp.mirror(ev(MidiEventType::NoteOn, 0, 76, 120));        // the restart's first note
        };
        for (const char* mode : {"Stop+Variation", "Stop+Start", "Stop+SyncStart chord"}) for (const bool realDls : {false, true}) {
            auto st = std::make_shared<FakeState>(); FakeSynth* fk = nullptr;
            auto host = std::make_unique<app::LiveHostComponent>();
            pump(50);
            if (!realDls) { fk = new FakeSynth(st); host->synthBusForTest().setSynth(std::unique_ptr<IMidiAudioSynth>(fk)); }
            if (!host->synthBusForTest().prepare(48000.0)) { std::printf("  info: synth unavailable; skipped\n"); continue; }
            host->setAudioBusActiveForTest(48000.0, true);
            auto waitFor = [&](auto pred) { for (int i = 0; i < 500 && !pred(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2)); return pred(); };
            find<juce::Button>(*host, "Start")->onClick(); waitFor([&] { return host->enginePlaying(); });
            Ctx ctx{host.get()};
            host->pauseEngineTickForTest(true);
            host->engineOutputHookForTest(hook, &ctx);
            std::vector<float> L(480), R(480);
            auto rmsNow = [&] { host->renderBusForTest(L.data(), R.data(), 480); return std::max(rms(L.data(), 480), rms(R.data(), 480)); };
            host->synthTapForTest().mirror(ev(MidiEventType::NoteOn, 0, 60, 110));   // an old voice sounding before the commands
            for (int i = 0; i < 20; ++i) rmsNow();
            const juce::String m(mode);
            find<juce::Button>(*host, "Stop")->onClick();
            if (m == "Stop+Variation") host->pushVariationForTest(1);
            else if (m == "Stop+Start") find<juce::Button>(*host, "Start")->onClick();
            else { find<juce::Button>(*host, "Sync Start")->onClick(); ai_arranger::midi::MidiInputMessage n; n.type = ai_arranger::midi::MidiInMsgType::NoteOn; n.data1 = 48; n.data2 = 100; host->injectMidiForTest(n); }
            host->pauseEngineTickForTest(false);
            const bool ran = waitFor([&] { return m == "Stop+Variation" ? ctx.stopN.load() > 0 : ctx.newN.load() > 0; });
            for (int i = 0; i < 6; ++i) rmsNow();
            double last = 0; for (int i = 0; i < 100; ++i) last = rmsNow();
            const juce::String nm = juce::String("M4C R3 P1-2 (") + m + (realDls ? ", real DLS" : ", fake") + ")";
            if (m == "Stop+Variation") {
                const juce::String t = nm + ": the due Note On in the Stop tick is followed by the marker; 100 later blocks exactly silent";
                TEST(t.toRawUTF8(), ran && last == 0.0 && (!fk || !fk->held()));
            } else {
                const juce::String t = nm + ": the old voices (incl. the due old note) are silenced, the restart's first note is NOT muted";
                TEST(t.toRawUTF8(), ran && last > (realDls ? 1e-3 : 0.1) && (!fk || (fk->notes[60] == 0 && fk->notes[72] == 0 && fk->notes[76] == 1)));
            }
            host->pauseEngineTickForTest(true); host->engineOutputHookForTest(nullptr, nullptr); host->pauseEngineTickForTest(false);
        }
    }
    {   // round 4, P1-1: sequence-bound recovery still stops at a newer generation (overflow and requestSilence alike)
        struct Ctx { MidiSynthBus* bus; TapMidiOutputProvider* tap; bool done = false; };
        const auto hook = [](void* p) { auto* c = static_cast<Ctx*>(p); if (c->done) return; c->done = true; c->bus->setWanted(true); c->tap->send(ev(uasf::MidiEventType::NoteOn, 0, 61, 100)); };
        for (const bool overflow : {true, false}) {
            auto st = std::make_shared<FakeState>(); auto* fk = new FakeSynth(st);
            StubOut stub; TapMidiOutputProvider tap(stub); MidiSynthBus bus(tap.ring());
            bus.setSynth(std::unique_ptr<IMidiAudioSynth>(fk)); bus.prepare(48000.0); bus.beginBlock();
            bus.setWanted(false);
            if (overflow) { for (int i = 0; i < 1100; ++i) tap.send(ev(MidiEventType::ControlChange, 0, 20, i & 0x7F)); SynthMidi d; for (int i = 0; i < 100; ++i) tap.ring().pop(d); } else { tap.send(ev(MidiEventType::ControlChange, 0, 20, 1)); bus.requestSilence(); }
            Ctx c{&bus, &tap}; bus.setSnapshotHookForTest(hook, &c);
            bus.beginBlock();                                     // the OFF snapshot; ON + a new Note On land before the tail snapshot
            const bool notYet = fk->notes[61] == 0;
            bus.setSnapshotHookForTest(nullptr, nullptr);
            bus.beginBlock(); bus.renderChunk(32);
            const juce::String t = juce::String("M4C R4 P1-1 (") + (overflow ? "overflow" : "requestSilence") + "): the ON-era Note On is not discarded by recovery under the OFF snapshot and plays on the next block";
            TEST(t.toRawUTF8(), notYet && fk->notes[61] == 1 && near(bus.left()[31], 0.4f));
        }
    }
    {   // round 4, P1-2: events produced after the recovery snapshot are applied in producer order, never under a later state
        struct Ctx { TapMidiOutputProvider* tap; bool done = false; };
        const auto hook = [](void* p) { auto* c = static_cast<Ctx*>(p); if (c->done) return; c->done = true;
            c->tap->send(ev(uasf::MidiEventType::NoteOn, 0, 60, 100)); c->tap->send(ev(uasf::MidiEventType::NoteOff, 0, 60, 0)); c->tap->send(ev(uasf::MidiEventType::ControlChange, 0, 64, 127)); };
        auto st = std::make_shared<FakeState>(); auto* fk = new FakeSynth(st);
        StubOut stub; TapMidiOutputProvider tap(stub); MidiSynthBus bus(tap.ring());
        bus.setSynth(std::unique_ptr<IMidiAudioSynth>(fk)); bus.prepare(48000.0); bus.beginBlock();
        for (int i = 0; i < 1100; ++i) tap.send(ev(MidiEventType::ControlChange, 0, 20, i & 0x7F));   // overflow pending
        { SynthMidi d; for (int i = 0; i < 100; ++i) tap.ring().pop(d); }                            // room for the hook's events (the consumer had drained some)
        Ctx c{&tap}; bus.setSnapshotHookForTest(hook, &c);
        bus.beginBlock(); bus.setSnapshotHookForTest(nullptr, nullptr);
        const long on = fk->indexOf(0x90, 60), off = fk->indexOf(0x80, 60), sus = fk->indexOf(0xB0, 64, 127);
        TEST("M4C R4 P1-2: Note On, Note Off and Sustain pushed after the snapshot arrive in that order (no future Sustain before them), held == 0", on >= 0 && off > on && sus > off && !fk->held());
        std::atomic<bool> stop{false};
        std::thread prod([&] { while (!stop.load()) { tap.send(ev(MidiEventType::NoteOn, 1, 60, 90)); tap.send(ev(MidiEventType::NoteOff, 1, 60, 0)); tap.send(ev(MidiEventType::ControlChange, 1, 64, 127)); tap.send(ev(MidiEventType::ControlChange, 1, 64, 0)); } });
        for (int i = 0; i < 3000; ++i) { if (i % 3 == 0) bus.requestSilence(); bus.beginBlock(); }
        stop.store(true); prod.join();
        bus.requestSilence(); bus.beginBlock(); bus.beginBlock();
        TEST("M4C R4 P1-2: a concurrent Note On / Off / Sustain producer vs recovery leaves no held note", !fk->held());
    }
    {   // round 4, P2-1: prepare() no longer folds older queued events (Program 10) back over the newer snapshot (Program 42)
        auto st = std::make_shared<FakeState>(); auto* fk = new FakeSynth(st);
        StubOut stub; TapMidiOutputProvider tap(stub); MidiSynthBus bus(tap.ring());
        bus.setSynth(std::unique_ptr<IMidiAudioSynth>(fk));
        tap.send(ev(MidiEventType::ProgramChange, 0, 10, 0));
        for (int i = 0; i < 1100; ++i) tap.send(ev(MidiEventType::ControlChange, 0, 20, i & 0x7F));   // fills the ring behind Program 10
        tap.send(ev(MidiEventType::ProgramChange, 0, 42, 0));                                           // dropped by the full ring, still tracked
        bus.prepare(48000.0); bus.beginBlock();
        long lastPc = -1; for (long i = 0; i < long(fk->log.size()); ++i) if (fk->log[i][0] == 0xC0) lastPc = fk->log[i][1];
        TEST("M4C R4 P2-1: after prepare() the first block lands on Program 42, never overwritten by the queued Program 10", fk->prog[0] == 42 && lastPc == 42);
    }
    {   // round 4, P1-3 / P2-2: Stop + restart in ONE tick (real engine, real scheduler, real input chord)
        for (const bool syncStart : {true, false}) {
            auto st = std::make_shared<FakeState>(); auto* fk = new FakeSynth(st);
            auto host = std::make_unique<app::LiveHostComponent>(); pump(50);
            host->synthBusForTest().setSynth(std::unique_ptr<IMidiAudioSynth>(fk));
            host->synthBusForTest().prepare(48000.0); host->setAudioBusActiveForTest(48000.0, true);
            auto waitFor = [&](auto pred) { for (int i = 0; i < 500 && !pred(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2)); return pred(); };
            find<juce::Button>(*host, "Start")->onClick(); waitFor([&] { return host->enginePlaying(); });
            host->pauseEngineTickForTest(true);
            std::vector<float> L(480), R(480);
            if (syncStart) {
                // a swing-delayed note of the old run, still in the engine scheduler when Stop executes
                uasf::MidiEvent old = ev(MidiEventType::NoteOn, 15, 3, 100); old.tick = uint64_t(host->enginePositionForTest() + 30);
                const bool queued = host->scheduleEngineEventForTest(old);
                find<juce::Button>(*host, "Stop")->onClick();
                find<juce::Button>(*host, "Sync Start")->onClick();
                ai_arranger::midi::MidiInputMessage n; n.type = ai_arranger::midi::MidiInMsgType::NoteOn; n.data1 = 48; n.data2 = 100; host->injectMidiForTest(n); n.data1 = 52; host->injectMidiForTest(n); n.data1 = 55; host->injectMidiForTest(n);
                host->stepEngineTickForTest();
                for (int i = 0; i < 700; ++i) { host->stepEngineTickForTest(); if (i % 10 == 0) host->renderBusForTest(L.data(), R.data(), 480); }
                const bool restarted = host->enginePlaying();
                host->renderBusForTest(L.data(), R.data(), 480);
                TEST("M4C R4 P1-3: Stop + Sync Start + chord: SyncStart still triggers on the chord and the old run's scheduled note never sounds after the restart",
                     queued && restarted && fk->count(0x9F, 3) == 0 && fk->count(0x90) + fk->count(0x91) + fk->count(0x92) + fk->count(0x99) > 0);
            } else {
                find<juce::Button>(*host, "Stop")->onClick();
                find<juce::Button>(*host, "Start")->onClick();
                for (uint8_t k : {45, 48, 52}) { ai_arranger::midi::MidiInputMessage n; n.type = ai_arranger::midi::MidiInMsgType::NoteOn; n.data1 = k; n.data2 = 100; host->injectMidiForTest(n); }
                host->stepEngineTickForTest();
                TEST("M4C R4 P2-2: Stop + Start + A-minor chord (A2 C3 E3) in one tick: the chord survives the Start reset (root A2 (45), not the default C (60))", host->enginePlaying() && host->engineChordRootForTest() == 45);
            }
            host->pauseEngineTickForTest(false);
        }
    }
    {   // round 5, P1-1: events between prepare() and the first block are live and replay IN ORDER after the prepare() boundary
        auto st = std::make_shared<FakeState>(); auto* fk = new FakeSynth(st);
        StubOut stub; TapMidiOutputProvider tap(stub); MidiSynthBus bus(tap.ring());
        bus.setSynth(std::unique_ptr<IMidiAudioSynth>(fk)); bus.prepare(48000.0);
        tap.send(ev(MidiEventType::NoteOn, 0, 60, 100)); tap.send(ev(MidiEventType::NoteOff, 0, 60, 0)); tap.send(ev(MidiEventType::ControlChange, 0, 64, 127));
        bus.beginBlock();
        const long on = fk->indexOf(0x90, 60), off = fk->indexOf(0x80, 60), sus = fk->indexOf(0xB0, 64, 127);
        TEST("M4C R5 P1-1: Note On / Note Off / Sustain sent after prepare() and before the first block play in that order (pedal ends down, nothing held)",
             on >= 0 && off > on && sus > off && fk->cc[0][64] == 127 && !fk->held());
    }
    {   // round 5, P2-1: a dropped event's overflow flag is published only AFTER its snapshot
        struct Ctx { MidiSynthBus* bus; bool done = false; };
        const auto hook = [](void* p) { auto* c = static_cast<Ctx*>(p); if (c->done) return; c->done = true; c->bus->beginBlock(); };   // consumer runs between the drop and the publish
        auto st = std::make_shared<FakeState>(); auto* fk = new FakeSynth(st);
        StubOut stub; TapMidiOutputProvider tap(stub); MidiSynthBus bus(tap.ring());
        bus.setSynth(std::unique_ptr<IMidiAudioSynth>(fk)); bus.prepare(48000.0); bus.beginBlock();
        for (uint32_t i = 0; i < MidiEventRing::kCapacity; ++i) tap.send(ev(MidiEventType::ControlChange, 0, 20, i & 0x7F));   // ring full
        Ctx c{&bus}; tap.ring().setPrePublishHookForTest(hook, &c);
        tap.send(ev(MidiEventType::ProgramChange, 0, 42, 0));                                                                    // dropped; the hook's block runs before its snapshot exists
        tap.ring().setPrePublishHookForTest(nullptr, nullptr);
        bus.beginBlock(); bus.beginBlock();
        TEST("M4C R5 P2-1: the Program Change dropped by the full ring is not lost when a block runs before its snapshot is published", fk->prog[0] == 42);
    }
    {   // round 5, P1-3 / P1-2: input forwarding is bounded, and a dropped release never leaves a key held
        const auto key = [](bool on, int n) { ai_arranger::midi::MidiInputMessage m; m.type = on ? ai_arranger::midi::MidiInMsgType::NoteOn : ai_arranger::midi::MidiInMsgType::NoteOff; m.data1 = uint8_t(n); m.data2 = on ? 100 : 0; return m; };
        const auto cc64 = [](int v) { ai_arranger::midi::MidiInputMessage m; m.type = ai_arranger::midi::MidiInMsgType::ControlChange; m.data1 = 64; m.data2 = uint8_t(v); return m; };
        for (const int variant : {0, 1}) {   // 0: 256-message burst with the release last; 1: the ring overflows and the releases are dropped
            auto host = std::make_unique<app::LiveHostComponent>(); pump(50);
            auto waitFor = [&](auto pred) { for (int i = 0; i < 500 && !pred(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2)); return pred(); };
            find<juce::Button>(*host, "Start")->onClick(); waitFor([&] { return host->enginePlaying(); });
            host->pauseEngineTickForTest(true);
            auto inj = [&](const ai_arranger::midi::MidiInputMessage& m) { host->injectMidiForTest(m); };
            for (int n : {45, 48, 52}) inj(key(true, n));
            if (variant == 1) { host->stepEngineTickForTest(); }
            const bool heldNow = variant == 0 || !host->engineNoChordForTest();
            const int fillers = variant == 0 ? 250 : 300;
            for (int i = 0; i < fillers / 2; ++i) { inj(key(true, 100)); inj(key(false, 100)); }
            for (int n : {52, 48, 45}) inj(key(false, n));
            for (int i = 0; i < 40; ++i) host->stepEngineTickForTest();          // all of it drained (128 per tick)
            for (int n : {50, 53, 57}) inj(key(true, n));                          // a fresh D minor: a key left held by the old chord would change the detected chord
            for (int i = 0; i < 4; ++i) host->stepEngineTickForTest();
            const juce::String t = juce::String("M4C R5 ") + (variant == 0 ? "P1-3: a 256-message burst (chord, filler, then its releases) drains across ticks: no release is dropped by the facade queue: a following chord is detected alone"
                                                                          : "P1-2: ring overflow drops the Note Offs: the reconcile releases the held keys: a following chord is detected alone");
            TEST(t.toRawUTF8(), heldNow && host->engineChordRootForTest() == 50);
            host->pauseEngineTickForTest(false);
        }
        {   // standalone tap with a model sink: sustain release dropped, a key whose Note On was dropped, and the per-call bound under a refilling producer
            midi::CoreMidiIn in; app::InputTap tap(in);
            std::set<int> held; bool sus = false; std::atomic<int> total{0};
            tap.setSink([&](const ai_arranger::midi::MidiInputMessage& m) { ++total; if (m.type == ai_arranger::midi::MidiInMsgType::NoteOn) held.insert(m.data1); else if (m.type == ai_arranger::midi::MidiInMsgType::NoteOff) held.erase(m.data1); else if (m.type == ai_arranger::midi::MidiInMsgType::ControlChange && m.data1 == 64) sus = m.data2 >= 64; });
            tap.enableTestInput();
            tap.injectForTest(cc64(127)); tap.injectForTest(key(true, 50)); tap.drainToFacade();
            for (int i = 0; i < 300; ++i) tap.injectForTest(key(true, 100));           // fills the ring; the rest is dropped
            tap.injectForTest(key(false, 50)); tap.injectForTest(cc64(0)); tap.injectForTest(key(true, 51));   // dropped: release, pedal up, a new key
            int guard = 0; while (guard++ < 20) tap.drainToFacade();
            TEST("M4C R5 P1-2: after the overflow the model facade has no stuck pedal and Note Off 50 arrived; the dropped Note On 51 is reconciled in", !sus && held.count(50) == 0 && held.count(51) == 1);
            tap.disableTestInput();
        }
        {
            midi::CoreMidiIn in; app::InputTap tap(in);
            std::atomic<int> got{0}; tap.setSink([&](const ai_arranger::midi::MidiInputMessage&) { ++got; });
            tap.enableTestInput();
            std::atomic<bool> stop{false}, go{false};
            std::atomic<long> postPrefillPushed{0};
            const long prefill = 256, wantMore = 512;
            for (int i = 0; i < prefill; ++i) tap.injectForTest(key(true, 100));  // start with a full ring
            uint32_t worst = tap.drainToFacade(), over = 0; long sum = worst;     // a full ring: exactly the per-call bound, deterministically
            std::thread prod([&] { while (!go.load()) std::this_thread::yield(); while (!stop.load()) { if (tap.injectForTest(key(true, 100))) ++postPrefillPushed; else std::this_thread::yield(); } });
            go.store(true);
            // drain until the producer demonstrably ran (>= 512 post-prefill pushes) and its events were forwarded; bounded, fail closed
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while ((postPrefillPushed.load() < wantMore || sum < prefill + wantMore) && std::chrono::steady_clock::now() < deadline) {
                const uint32_t n = tap.drainToFacade(); over += n > app::InputTap::kMaxForwardPerTick; sum += n; if (n < 100) std::this_thread::yield();
            }
            const long measuredPushed = postPrefillPushed.load(std::memory_order_acquire), measuredSum = sum;  // before any cleanup drain
            const auto measuredAt = std::chrono::steady_clock::now();
            const bool reachedBeforeDeadline = measuredSum >= prefill + wantMore && measuredPushed >= wantMore && measuredAt <= deadline;
            stop.store(true); prod.join();
            for (int i = 0; i < 4; ++i) { const uint32_t n = tap.drainToFacade(); over += n > app::InputTap::kMaxForwardPerTick; sum += n; }
            TEST("M4C R5 P1-3: with a producer refilling the tap, every drainToFacade() forwards <= 128 messages (a full ring: exactly 128)", reachedBeforeDeadline && worst == app::InputTap::kMaxForwardPerTick && over == 0 && sum == got.load());
            tap.disableTestInput();
        }
    }
    {   // round 6: InputTap overflow recovery is sequence-bound, keeps CC123 (PANIC), and shares the facade's adapter-queue budget
        const auto key = [](bool on, int n) { ai_arranger::midi::MidiInputMessage m; m.type = on ? ai_arranger::midi::MidiInMsgType::NoteOn : ai_arranger::midi::MidiInMsgType::NoteOff; m.data1 = uint8_t(n); m.data2 = on ? 100 : 0; return m; };
        const auto cc = [](int num, int v) { ai_arranger::midi::MidiInputMessage m; m.type = ai_arranger::midi::MidiInMsgType::ControlChange; m.data1 = uint8_t(num); m.data2 = uint8_t(v); return m; };
        {   // P1-1: Note On 60, Note Off 60, Sustain ON arrive right after the overflow discard
            midi::CoreMidiIn in; app::InputTap tap(in);
            std::set<int> held; bool sus = false; std::vector<int> order;
            tap.setSink([&](const ai_arranger::midi::MidiInputMessage& m) { if (m.type == ai_arranger::midi::MidiInMsgType::NoteOn) { held.insert(m.data1); order.push_back(m.data1); } else if (m.type == ai_arranger::midi::MidiInMsgType::NoteOff) { if (!sus) held.erase(m.data1); order.push_back(-m.data1); } else if (m.type == ai_arranger::midi::MidiInMsgType::ControlChange && m.data1 == 64) { sus = m.data2 >= 64; order.push_back(1000); } });   // like the engine: a Note Off under the pedal is deferred (the key stays held)
            tap.enableTestInput();
            struct Ctx { app::InputTap* t; decltype(key)* k; decltype(cc)* c; bool done = false; } c{&tap, &key, &cc};
            tap.setReconcileHookForTest([](void* p) { auto* x = static_cast<Ctx*>(p); if (x->done) return; x->done = true; x->t->injectForTest((*x->k)(true, 50)); x->t->injectForTest((*x->k)(false, 50)); x->t->injectForTest((*x->c)(64, 127)); }, &c);
            for (int i = 0; i < 300; ++i) tap.injectForTest(key(true, 100));
            for (int i = 0; i < 6; ++i) tap.drainToFacade();
            tap.setReconcileHookForTest(nullptr, nullptr);
            long on = -1, off = -1, sp = -1; for (long i = 0; i < long(order.size()); ++i) { if (order[i] == 50 && on < 0) on = i; if (order[i] == -50 && off < 0) off = i; if (order[i] == 1000 && sp < 0) sp = i; }
            TEST("M4C R6 P1-1: Note On 50, Note Off 50, Sustain ON queued after the overflow discard reach the facade in that order: key 50 not held, pedal down",
                 on >= 0 && off > on && sp > off && held.count(50) == 0 && sus);
            tap.disableTestInput();
        }
        for (const bool dropped : {false, true}) {   // P1-2: an external CC123 (PANIC) survives the overflow, whether it was queued or dropped
            auto host = std::make_unique<app::LiveHostComponent>(); pump(50);
            auto waitFor = [&](auto pred) { for (int i = 0; i < 500 && !pred(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2)); return pred(); };
            find<juce::Button>(*host, "Start")->onClick(); waitFor([&] { return host->enginePlaying(); });
            host->pauseEngineTickForTest(true);
            if (dropped) { for (int i = 0; i < 256; ++i) host->injectMidiForTest(key(i & 1 ? false : true, 100)); host->injectMidiForTest(cc(123, 0)); }
            else { host->injectMidiForTest(cc(123, 0)); for (int i = 0; i < 300; ++i) host->injectMidiForTest(key(i & 1 ? false : true, 100)); }
            for (int i = 0; i < 20; ++i) host->stepEngineTickForTest();
            const juce::String t = juce::String("M4C R6 P1-2: CC123 (PANIC) ") + (dropped ? "dropped by a full tap ring" : "queued in the backlog of an overflowing tap") + " still stops the transport";
            TEST(t.toRawUTF8(), !host->enginePlaying());
            host->pauseEngineTickForTest(false);
        }
        {   // P1-3: 300 ticks of 128 commands + 128 input messages each: the facade's 255-slot adapter queue never overflows, no release is lost
            auto host = std::make_unique<app::LiveHostComponent>(); pump(50);
            auto waitFor = [&](auto pred) { for (int i = 0; i < 500 && !pred(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2)); return pred(); };
            find<juce::Button>(*host, "Start")->onClick(); waitFor([&] { return host->enginePlaying(); });
            host->pauseEngineTickForTest(true);
            bool posted = true;
            for (int tick = 0; tick < 300; ++tick) {
                for (int i = 0; i < 128; ++i) posted = host->pushVariationForTest(i & 3) && posted;
                for (int i = 0; i < 128; ++i) {
                    if (tick == 0 && i < 3) host->injectMidiForTest(key(true, i == 0 ? 45 : i == 1 ? 48 : 52));
                    else if (tick == 299 && i >= 125) host->injectMidiForTest(key(false, i == 125 ? 52 : i == 126 ? 48 : 45));
                    else host->injectMidiForTest(key(i & 1 ? false : true, 100));
                }
                host->stepEngineTickForTest();
            }
            for (int i = 0; i < 80; ++i) host->stepEngineTickForTest();
            for (int n : {50, 53, 57}) host->injectMidiForTest(key(true, n));
            for (int i = 0; i < 4; ++i) host->stepEngineTickForTest();
            TEST("M4C R6 P1-3: 300 ticks of 128 commands + 128 inputs: every command accepted, the final releases arrive, a following chord is detected alone", posted && host->engineChordRootForTest() == 50);
            host->pauseEngineTickForTest(false);
        }
    }
    {   // round 7: the pedal and the keys it keeps alive survive an InputTap overflow
        const auto key = [](bool on, int n) { ai_arranger::midi::MidiInputMessage m; m.type = on ? ai_arranger::midi::MidiInMsgType::NoteOn : ai_arranger::midi::MidiInMsgType::NoteOff; m.data1 = uint8_t(n); m.data2 = on ? 100 : 0; return m; };
        const auto cc = [](int num, int v) { ai_arranger::midi::MidiInputMessage m; m.type = ai_arranger::midi::MidiInMsgType::ControlChange; m.data1 = uint8_t(num); m.data2 = uint8_t(v); return m; };
        // the engine's PerformerAdapter held / sustained / pedal logic (read from src/engine/integration/performer_adapter.cpp)
        struct Eng {
            std::multiset<int> held; std::set<int> sustained; bool sus = false; std::vector<int> pedal; int noteOns = 0;
            void feed(const ai_arranger::midi::MidiInputMessage& m) {
                using T = ai_arranger::midi::MidiInMsgType;
                if (m.type == T::NoteOn) { ++noteOns; if (m.data1 >= 60) return; sustained.erase(m.data1); if (held.size() >= 16) return; held.insert(m.data1); }   // split 60, 16 entries, a repeated pitch is inserted again
                else if (m.type == T::NoteOff) { if (sus) { if (held.count(m.data1)) sustained.insert(m.data1); } else { auto it = held.find(m.data1); if (it != held.end()) held.erase(it); } }
                else if (m.type == T::ControlChange && m.data1 == 64) { pedal.push_back(m.data2); const bool on = m.data2 >= 64; if (on != sus) { sus = on; if (!on) { for (int n : sustained) { auto it = held.find(n); if (it != held.end()) held.erase(it); } sustained.clear(); } } }
            }
        };
        const auto fill = [&](auto&& inj) { for (int i = 0; i < 256; ++i) inj(cc(20, i & 0x7F)); };   // controller noise: fills the ring, changes no key state
        {   // dropped pedal cycle: Note 60 sustained, then pedal up + pedal down are dropped
            midi::CoreMidiIn in; app::InputTap tap(in); Eng e;
            tap.setSink([&](const ai_arranger::midi::MidiInputMessage& m) { e.feed(m); }); tap.enableTestInput();
            tap.injectForTest(cc(64, 127)); tap.injectForTest(key(true, 50)); tap.injectForTest(key(false, 50)); for (int i = 0; i < 4; ++i) tap.drainToFacade();
            const bool before = e.sustained.count(50) == 1; e.pedal.clear();
            fill([&](const auto& m) { tap.injectForTest(m); }); tap.injectForTest(cc(64, 0)); tap.injectForTest(cc(64, 127));
            for (int i = 0; i < 10; ++i) tap.drainToFacade();
            TEST("M4C R7 dropped pedal cycle: the recovery sends pedal up then pedal down; the old sustained note 50 is gone, pedal down, nothing held",
                 before && e.pedal.size() >= 2 && e.pedal[0] == 0 && e.pedal.back() == 127 && e.sus && e.sustained.empty() && e.held.empty());
            tap.disableTestInput();
        }
        {   // a note pressed and released entirely under the pedal while the ring is full
            midi::CoreMidiIn in; app::InputTap tap(in); Eng e;
            tap.setSink([&](const ai_arranger::midi::MidiInputMessage& m) { e.feed(m); }); tap.enableTestInput();
            tap.injectForTest(cc(64, 127)); for (int i = 0; i < 2; ++i) tap.drainToFacade();
            fill([&](const auto& m) { tap.injectForTest(m); }); tap.injectForTest(key(true, 54)); tap.injectForTest(key(false, 54));
            for (int i = 0; i < 10; ++i) tap.drainToFacade();
            const bool kept = e.sus && e.sustained == std::set<int>{54} && e.held == std::multiset<int>{54};
            tap.injectForTest(cc(64, 0)); for (int i = 0; i < 4; ++i) tap.drainToFacade();
            TEST("M4C R7 pressed and released under the pedal during overflow: note 54 is kept as sustained, and pedal up releases it", kept && e.held.empty() && e.sustained.empty());
            tap.disableTestInput();
        }
        {   // round 8: keys the engine ignores (upper zone, beyond 16) never enter the tracked state
            midi::CoreMidiIn in; app::InputTap tap(in); Eng e;
            tap.setSink([&](const ai_arranger::midi::MidiInputMessage& m) { e.feed(m); }); tap.enableTestInput();
            tap.injectForTest(cc(64, 127)); for (int n : {45, 48, 52}) tap.injectForTest(key(true, n)); for (int n : {45, 48, 52}) tap.injectForTest(key(false, n));
            tap.injectForTest(key(true, 100)); tap.injectForTest(key(false, 100)); for (int i = 0; i < 4; ++i) tap.drainToFacade();
            const std::set<int> chord{45, 48, 52}; const bool before = e.sustained == chord;
            e.pedal.clear(); e.noteOns = 0;
            fill([&](const auto& m) { tap.injectForTest(m); }); tap.injectForTest(key(true, 100));   // dropped
            for (int i = 0; i < 10; ++i) tap.drainToFacade();
            TEST("M4C R8 upper-zone key re-pressed during overflow: no pedal event, no synthetic Note On, the sustained lower chord is intact", before && e.pedal.empty() && e.noteOns == 0 && e.sustained == chord && e.sus);
            tap.disableTestInput();
        }
        {   // the engine tracks 16 keys: a 17th lower key is refused, so re-pressing it during overflow changes nothing
            midi::CoreMidiIn in; app::InputTap tap(in); Eng e;
            tap.setSink([&](const ai_arranger::midi::MidiInputMessage& m) { e.feed(m); }); tap.enableTestInput();
            tap.injectForTest(cc(64, 127));
            for (int n = 30; n < 46; ++n) { tap.injectForTest(key(true, n)); tap.injectForTest(key(false, n)); }
            tap.injectForTest(key(true, 50)); tap.injectForTest(key(false, 50)); for (int i = 0; i < 6; ++i) tap.drainToFacade();
            const bool before = e.sustained.size() == 16 && !e.sustained.count(50);
            e.pedal.clear(); e.noteOns = 0;
            fill([&](const auto& m) { tap.injectForTest(m); }); tap.injectForTest(key(true, 50));   // dropped
            for (int i = 0; i < 10; ++i) tap.drainToFacade();
            TEST("M4C R8 17th lower key re-pressed during overflow: no pedal event, no synthetic Note On, the 16 sustained keys are intact", before && e.pedal.empty() && e.noteOns == 0 && e.sustained.size() == 16 && e.sus);
            tap.disableTestInput();
        }
        {   // real engine: armed Sync Start must not be triggered by an ignored upper-zone key
            auto host = std::make_unique<app::LiveHostComponent>(); pump(50);
            host->pauseEngineTickForTest(true);
            auto inj = [&](const ai_arranger::midi::MidiInputMessage& m) { host->injectMidiForTest(m); };
            auto steps = [&](int n) { for (int i = 0; i < n; ++i) host->stepEngineTickForTest(); };
            inj(cc(64, 127)); for (int n : {45, 48, 52}) inj(key(true, n)); for (int n : {45, 48, 52}) inj(key(false, n)); steps(3);
            inj(key(true, 100)); inj(key(false, 100)); steps(3);
            find<juce::Button>(*host, "Sync Start")->onClick(); steps(3);
            const bool armedStopped = !host->enginePlaying();
            fill(inj); inj(key(true, 100)); steps(20);
            TEST("M4C R8 real engine: upper key re-pressed during overflow with Sync Start armed and a sustained lower chord: the transport stays stopped", armedStopped && !host->enginePlaying());
            host->pauseEngineTickForTest(false);
        }
        {   // round 9: a repeated pitch counts once per press
            midi::CoreMidiIn in; app::InputTap tap(in); Eng e;
            tap.setSink([&](const ai_arranger::midi::MidiInputMessage& m) { e.feed(m); }); tap.enableTestInput();
            tap.injectForTest(key(true, 45)); tap.injectForTest(key(true, 45)); tap.injectForTest(key(false, 45)); for (int i = 0; i < 4; ++i) tap.drainToFacade();
            const bool before = e.held.count(45) == 1;
            fill([&](const auto& m) { tap.injectForTest(m); }); tap.injectForTest(key(false, 45));   // the second Note Off is dropped
            for (int i = 0; i < 10; ++i) tap.drainToFacade();
            TEST("M4C R9 duplicate Note On 45, first Note Off delivered, second dropped during overflow: the engine ends with no held key", before && e.held.empty());
            tap.disableTestInput();
        }
        {   // 16 copies fill the engine's 16 entries: a 17th pitch is refused and must not be reconciled in
            midi::CoreMidiIn in; app::InputTap tap(in); Eng e;
            tap.setSink([&](const ai_arranger::midi::MidiInputMessage& m) { e.feed(m); }); tap.enableTestInput();
            for (int i = 0; i < 16; ++i) tap.injectForTest(key(true, 45));
            for (int i = 0; i < 4; ++i) tap.drainToFacade();
            e.pedal.clear(); e.noteOns = 0;
            fill([&](const auto& m) { tap.injectForTest(m); }); tap.injectForTest(key(true, 48));   // dropped; the engine would refuse it anyway
            for (int i = 0; i < 10; ++i) tap.drainToFacade();
            TEST("M4C R9 16 copies of one pitch + a 17th pitch during overflow: no synthetic Note On, no pedal event, 16 copies intact", e.noteOns == 0 && e.pedal.empty() && e.held.size() == 16 && e.held.count(45) == 16);
            tap.disableTestInput();
        }
        {   // duplicate pitch under the pedal, with the pedal cycle dropped
            midi::CoreMidiIn in; app::InputTap tap(in); Eng e;
            tap.setSink([&](const ai_arranger::midi::MidiInputMessage& m) { e.feed(m); }); tap.enableTestInput();
            tap.injectForTest(cc(64, 127)); tap.injectForTest(key(true, 45)); tap.injectForTest(key(true, 45)); tap.injectForTest(key(false, 45)); for (int i = 0; i < 4; ++i) tap.drainToFacade();
            const bool before = e.held.count(45) == 2 && e.sustained.count(45) == 1;
            fill([&](const auto& m) { tap.injectForTest(m); }); tap.injectForTest(cc(64, 0)); tap.injectForTest(cc(64, 127));
            for (int i = 0; i < 10; ++i) tap.drainToFacade();
            const bool mid = e.held.count(45) == 1 && e.sustained.empty() && e.sus;   // pedal up released one copy, as the engine does for the real pedal cycle
            tap.injectForTest(key(false, 45)); for (int i = 0; i < 4; ++i) tap.drainToFacade();
            tap.injectForTest(cc(64, 0)); for (int i = 0; i < 4; ++i) tap.drainToFacade();
            TEST("M4C R9 duplicate pitch under the pedal with a dropped pedal cycle converges (one copy left, then released: nothing held)", before && mid && e.held.empty());
            tap.disableTestInput();
        }
        {   // real engine: the same duplicate-pitch loss
            auto host = std::make_unique<app::LiveHostComponent>(); pump(50);
            host->pauseEngineTickForTest(true);
            auto inj = [&](const ai_arranger::midi::MidiInputMessage& m) { host->injectMidiForTest(m); };
            auto steps = [&](int n) { for (int i = 0; i < n; ++i) host->stepEngineTickForTest(); };
            inj(key(true, 45)); inj(key(true, 45)); inj(key(false, 45)); steps(3);
            fill(inj); inj(key(false, 45)); steps(20);
            for (int n : {50, 53, 57}) inj(key(true, n));
            steps(4);
            TEST("M4C R9 real engine: duplicate Note On 45 with the second Note Off dropped during overflow leaves no stuck key (a following chord is detected alone)", host->engineChordRootForTest() == 50);
            host->pauseEngineTickForTest(false);
        }
        for (const int variant : {0, 1}) {   // the same two cases in the real engine, observed through the detected chord
            auto host = std::make_unique<app::LiveHostComponent>(); pump(50);
            auto waitFor = [&](auto pred) { for (int i = 0; i < 500 && !pred(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2)); return pred(); };
            find<juce::Button>(*host, "Start")->onClick(); waitFor([&] { return host->enginePlaying(); });
            host->pauseEngineTickForTest(true);
            auto inj = [&](const ai_arranger::midi::MidiInputMessage& m) { host->injectMidiForTest(m); };
            auto steps = [&](int n) { for (int i = 0; i < n; ++i) host->stepEngineTickForTest(); };
            inj(cc(64, 127));
            if (variant == 0) { for (int n : {45, 48, 52}) { inj(key(true, n)); } for (int n : {45, 48, 52}) { inj(key(false, n)); } steps(3); }
            fill(inj);
            if (variant == 0) { inj(cc(64, 0)); inj(cc(64, 127)); } else { for (int n : {45, 48, 52}) inj(key(true, n)); for (int n : {45, 48, 52}) inj(key(false, n)); }
            steps(20);
            if (variant == 0) { for (int n : {50, 53, 57}) inj(key(true, n)); steps(4); }
            const juce::String t = variant == 0 ? "M4C R7 real engine, dropped pedal cycle: the chord kept by the old pedal is released (a new chord is detected alone)"
                                                : "M4C R7 real engine, chord played and released under the pedal during overflow: it is kept (root A2)";
            TEST(t.toRawUTF8(), host->engineChordRootForTest() == (variant == 0 ? 50 : 45));
            host->pauseEngineTickForTest(false);
        }
    }
    {   // round 1, P1-1: the default-ON synth opens the audio output without a reference; headless/auto-attach-off stays detached
        app::LiveHostComponent::skipDeviceOpenForTest(true);
        app::LiveHostComponent::setDefaultAutoAttachForTest(true);
        { auto h = std::make_unique<app::LiveHostComponent>(); pump(100);
          TEST("M4C P1-1: a fresh host with the synth ON (default) requests the audio bus although no WAV is loaded", h->attachRequestsForTest() == 1 && !h->crossfade().hasReference() && h->internalSynthWanted()); }
        app::LiveHostComponent::setDefaultAutoAttachForTest(false);
        { auto h = std::make_unique<app::LiveHostComponent>(); pump(100);
          TEST("M4C P1-1: with auto-attach disabled (headless tests) the host stays detached; status text says no audio device",
               h->attachRequestsForTest() == 0 && !h->audioBusActive() && h->balanceLabelText().startsWith("Audio output bus inactive"));
          h->setInternalSynthWanted(false); h->setInternalSynthWanted(true);
          TEST("M4C P1-1: switching the synth ON by hand also requests the bus", h->attachRequestsForTest() == 1); }
        app::LiveHostComponent::skipDeviceOpenForTest(false);
    }
    phase(nullptr);
}
} // namespace m4c

int main() {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);   // under ctest stdout is a pipe: a killed run (timeout) still shows its last check
    setenv("AIARR_MIDI_HW_TX", "0", 1);
    const auto stateDir = std::filesystem::temp_directory_path() / ("aia-smoke-state-" + std::to_string(::getpid()));
    setenv("AIARR_STATE_DIR", stateDir.c_str(), 1);   // the output record: never the user's own
    ai_arranger::jobs::setOutputRecord(ai_arranger::app::appOutputRecordFile());   // as Main.cpp does at launch
    juce::ScopedJuceInitialiser_GUI gui;
    std::printf("Test: macOS app UI smoke (LiveHostComponent)\n");
    ai_arranger::app::LiveHostComponent::setDefaultAutoAttachForTest(false);   // the smoke never opens a real audio device unless a test says so
    m4c::run();
    if (std::getenv("AIARR_SMOKE_SYNTH_ONLY")) { std::printf("\n%d passed, %d failed\n", passes, failures); return failures ? 1 : 0; }   // fast iteration on the synth bus

    phase("live host");
    {
        auto host = std::make_unique<ai_arranger::app::LiveHostComponent>();
        pump(200);
        TEST("constructs at its design size", host->getWidth() == 720 && host->getHeight() == 500);
        for (const char* b : {"Start", "Stop", "Sync Start", "Intro 1", "Intro 2", "Intro 3", "A", "B", "C", "D", "Fill",
                              "Break", "Ending 1", "Ending 2", "Ending 3", "PANIC", "Refresh", "Load Style...", "Auto Fill"})
            TEST((juce::String("button present: ") + b).toRawUTF8(), find<juce::Button>(*host, b) != nullptr);
        for (const char* b : {"Intro 1", "Intro 2", "Intro 3", "Ending 1", "Ending 2", "Ending 3", "Auto Fill"}) {
            auto* btn = find<juce::Button>(*host, b);
            TEST((juce::String("button visible & unclipped: ") + b).toRawUTF8(),
                 btn && btn->isVisible() && host->getLocalBounds().contains(btn->getBounds()));
        }
        TEST("starts stopped", section(*host).contains("(stopped)"));

        click(*host, "Start");
        pump(300);
        TEST("Start -> section label says playing", section(*host).contains("(playing)"));

        for (const char* b : {"B", "C", "D", "A", "Fill", "Break", "Intro 1", "Intro 2", "Intro 3"}) click(*host, b);
        pump(200);
        TEST("section controls while playing keep it playing", section(*host).contains("(playing)"));

        if (auto* s = find<juce::Slider>(*host, "")) s->setValue(150.0, juce::sendNotificationSync);
        pump(200);
        auto* tempo = find<juce::Label>(*host, "Tempo ");
        TEST("tempo slider -> engine -> label 'Tempo 150'", tempo && tempo->getText() == "Tempo 150");

        auto* af = find<juce::ToggleButton>(*host, "Auto Fill");
        const bool before = af && af->getToggleState();
        click(*host, "Auto Fill");
        TEST("Auto Fill toggles", af && af->getToggleState() != before);

        click(*host, "Stop");
        pump(300);
        TEST("Stop -> section label says stopped", section(*host).contains("(stopped)"));

        click(*host, "Ending 1"); click(*host, "Ending 2"); click(*host, "Ending 3");   // ending while stopped: must not start playback
        pump(200);
        TEST("Ending while stopped stays stopped", section(*host).contains("(stopped)"));

        click(*host, "Start");
        pump(200);
        click(*host, "PANIC");
        pump(200);
        TEST("PANIC while playing stops", section(*host).contains("(stopped)"));

        click(*host, "Start");
        pump(200);
    }   // destroyed while playing: the stop path must silence and join cleanly
    TEST("destroyed while playing without hang or crash", true);

    bool cycles = true;
    for (int i = 0; i < 5; ++i) {
        auto h = std::make_unique<ai_arranger::app::LiveHostComponent>();
        pump(50);
        click(*h, "Start");
        cycles &= h->getWidth() == 720;
    }
    TEST("5 create/start/destroy cycles", cycles);

    {   // BL-A8: the menu bar mirrors the Studio sidebar (View) and the page's Undo / Redo (Edit)
        using SC = ai_arranger::app::StudioComponent;
        auto host = std::make_unique<ai_arranger::app::LiveHostComponent>();
        ai_arranger::app::StudioMenu menu(*host);
        auto items = [&](int index) {
            std::vector<std::pair<juce::String, juce::PopupMenu::Item>> out;
            const auto m = menu.getMenuForIndex(index, {});
            for (juce::PopupMenu::MenuItemIterator it(m); it.next();) out.push_back({it.getItem().text, it.getItem()});
            return out;
        };
        TEST("menu: Edit and View in the menu bar", (menu.getMenuBarNames() == juce::StringArray{"Edit", "View"}));
        juce::StringArray view;
        for (auto& [t, i] : items(1)) view.add(t);
        TEST("menu: View lists the Studio domains in sidebar order",
             (view == juce::StringArray{"Library Workspace", "Sample Lab", "Style Studio", "Import / Export Center", "Validation & Reports"}));
        auto edit = items(0);
        TEST("menu: Edit has Undo and Redo, disabled when Studio is closed and no text field is focused", edit.size() == 2 &&
             edit[0].first == "Undo" && !edit[0].second.isEnabled && edit[1].first == "Redo" && !edit[1].second.isEnabled);
        for (auto& [t, i] : items(1)) if (t == "Style Studio") menu.perform(juce::ApplicationCommandTarget::InvocationInfo(i.itemID));
        pump(50);
        TEST("menu: View > Style Studio opens the Studio on that domain", host->studio() && host->studio()->domain() == SC::Domain::StyleStudio);
        {   // owner: the menus show their shortcuts, and a focused text field keeps its own undo
            using MS = ai_arranger::app::StudioMenu;
            const auto keys = [&](int id) { return menu.commands().getKeyMappings()->getKeyPressesAssignedToCommand(id); };
            const juce::KeyPress cmdZ('z', juce::ModifierKeys::commandModifier, 0),
                cmdShiftZ('z', juce::ModifierKeys::commandModifier | juce::ModifierKeys::shiftModifier, 0);
            bool domainKeys = true;
            for (int i = 0; i < SC::kDomains; ++i)
                domainKeys &= keys(MS::kDomain + i).size() == 1 && keys(MS::kDomain + i)[0] == juce::KeyPress('1' + i, juce::ModifierKeys::commandModifier, 0);
            TEST("menu: Undo shows Cmd-Z, Redo Shift-Cmd-Z, the domains Cmd-1...Cmd-5",
                 keys(MS::kUndo).size() == 1 && keys(MS::kUndo)[0] == cmdZ && keys(MS::kRedo).size() == 1 && keys(MS::kRedo)[0] == cmdShiftZ && domainKeys);
            auto* sc = host->studio();
            auto* sw = dynamic_cast<juce::DocumentWindow*>(sc->getTopLevelComponent());
            juce::TextEditor field;
            field.setMultiLine(false);
            field.setText("a", false);
            field.insertTextAtCaret("bc");
            // Codex r3: through the command manager (what a native key equivalent or a menu click runs), with the focus/active window
            // injected because an offscreen window cannot take OS focus.
            juce::Component* focus = &field;
            juce::Component* activeWin = sw;
            ai_arranger::app::StudioMenu cmdMenu([sc] { return sc; }, [sc] { return sc; }, [&focus] { return focus; },
                                                 [&activeWin] { return activeWin; });
            auto cmdInfo = [&](int id) { juce::ApplicationCommandInfo i(id); cmdMenu.getCommandInfo(id, i); return i; };
            TEST("menu: Undo / Redo are enabled while an editable text field is focused",
                 !(cmdInfo(MS::kUndo).flags & juce::ApplicationCommandInfo::isDisabled) && !(cmdInfo(MS::kRedo).flags & juce::ApplicationCommandInfo::isDisabled));
            const auto before = sc->styleModel().undoLabel();
            const bool took = cmdMenu.commands().invokeDirectly(MS::kUndo, false);
            TEST("menu: Undo command with a text field focused undoes the field, not the Style", took && field.getText() != "abc" &&
                 sc->styleModel().undoLabel() == before);
            focus = nullptr;   // active Studio window, no text field focused, nothing to undo on Style Studio yet
            const bool pageTook = cmdMenu.commands().invokeDirectly(MS::kUndo, false);
            TEST("menu: on active Style Studio with nothing to undo, Undo is enabled and does nothing",
                 !(cmdInfo(MS::kUndo).flags & juce::ApplicationCommandInfo::isDisabled) && !pageTook &&
                 sc->styleModel().undoLabel() == before && field.getText() != "abc");
            {   // Window/visibility/focus scoping regression: Undo/Redo must respect all 4 Studio window states
                namespace fs = std::filesystem;
                using D = SC::Domain;
                using A = ai_arranger::app::LibraryManagerComponent::Action;
                const fs::path mroot = fs::temp_directory_path() / ("aia-smoke-menu-scope-" + std::to_string(::getpid()));
                fs::remove_all(mroot);
                auto put = [](const fs::path& p, const std::string& s) {
                    fs::create_directories(p.parent_path());
                    std::ofstream(p, std::ios::binary) << s;
                };
                // Prepare a real editable Style on Style Studio (tempo edited) AND a staged Library Manager plan step
                sc->showDomain(D::StyleStudio);
                sc->openStyle(juce::File(AIARR_REPO_TOOLS_DIR "/../fixtures/synthetic/SYNTH_WALTZ_68.sty"));
                const auto origTempo = sc->styleModel().style().tempo_bpm;
                const auto editedTempo = origTempo == 95 ? 97 : 95;
                sc->styleOp().setSelectedId(6);   // Tempo
                sc->styleValue().setText(juce::String(int(editedTempo)));
                click(sc->page(D::StyleStudio), "Apply");
                auto& lm = sc->manager();
                auto waitLm = [&] { for (int i = 0; i < 250 && (lm.busy() || lm.computing()); ++i) pump(20); };
                lm.setPlanStoreDir(juce::File((mroot / "plan-store").string()));
                put(mroot / "A.KST/STYLE/USER01/Ballad.STG", "s");
                put(mroot / "B.KST/STYLE/USER01/Other.STG", "o");
                lm.openLibrary('A', juce::File((mroot / "A.KST").string()));
                waitLm();
                lm.openLibrary('B', juce::File((mroot / "B.KST").string()));
                waitLm();
                lm.selectRow('A', 0);
                lm.addStep(A::Copy);
                waitLm();
                sc->showDomain(D::StyleStudio);

                click(*host, "Sound Tools...");   // open standalone Sounds & Resources window for unfocused-Studio check
                pump(50);
                auto* liveBtn = find<juce::Button>(*host, "Start");
                auto* resPage = host->resources() ? host->resources()->tabs().getTabContentComponent(0) : nullptr;
                auto* resBtn = resPage ? find<juce::Button>(*resPage, "Open Package...") : nullptr;
                auto* resWin = host->resources() ? host->resources()->getTopLevelComponent() : nullptr;

                juce::Component* scopeFocus = sc;
                juce::Component* scopeActiveWin = sw;
                ai_arranger::app::StudioMenu scopeMenu([&host] { return host->studio(); }, [&host] { return host->showStudio(); },
                                                       [&scopeFocus] { return scopeFocus; }, [&scopeActiveWin] { return scopeActiveWin; });
                auto scopeEdit = [&] {
                    std::vector<juce::PopupMenu::Item> out;
                    const auto m = scopeMenu.getMenuForIndex(0, {});
                    for (juce::PopupMenu::MenuItemIterator it(m); it.next();) out.push_back(it.getItem());
                    return out;
                };
                auto scopeDisabled = [&](int id) {
                    juce::ApplicationCommandInfo info(id);
                    scopeMenu.getCommandInfo(id, info);
                    return (info.flags & juce::ApplicationCommandInfo::isDisabled) != 0;
                };

                // 1) Studio visible & focused/active: Undo/Redo works on Style Studio and Library Manager
                TEST("menu scope (visible & focused): Undo/Redo enabled and acts on Style Studio",
                     sw && sw->isVisible() && !scopeDisabled(MS::kUndo) && !scopeDisabled(MS::kRedo) &&
                     scopeMenu.commands().invokeDirectly(MS::kUndo, false) && sc->styleModel().style().tempo_bpm == origTempo &&
                     scopeMenu.commands().invokeDirectly(MS::kRedo, false) && sc->styleModel().style().tempo_bpm == editedTempo);
                sc->showDomain(D::Library, 4);
                const bool lmUndone = scopeMenu.commands().invokeDirectly(MS::kUndo, false);
                waitLm();
                const bool lmEmptyAfterUndo = lm.plan().empty();
                const bool lmRedone = scopeMenu.commands().invokeDirectly(MS::kRedo, false);
                waitLm();
                TEST("menu scope (visible & focused): Undo/Redo acts on Library Manager plan",
                     lmUndone && lmEmptyAfterUndo && lmRedone && lm.plan().size() == 1);

                // 2) Studio hidden / closed via closeButtonPressed(): Undo/Redo is disabled & never mutates hidden Studio
                sw->closeButtonPressed();
                pump(30);
                scopeFocus = liveBtn;
                scopeActiveWin = host.get();
                auto hiddenItems = scopeEdit();
                const bool hiddenLmUndo = scopeMenu.commands().invokeDirectly(MS::kUndo, false);
                const bool hiddenLmPerform = scopeMenu.perform(juce::ApplicationCommandTarget::InvocationInfo(MS::kUndo));
                TEST("menu scope (hidden/closed Studio): Undo/Redo disabled and does not mutate hidden Library Manager plan",
                     host->studio() == sc && !sw->isVisible() && hiddenItems.size() == 2 &&
                     !hiddenItems[0].isEnabled && !hiddenItems[1].isEnabled && scopeDisabled(MS::kUndo) && scopeDisabled(MS::kRedo) &&
                     !hiddenLmUndo && !hiddenLmPerform && lm.plan().size() == 1);
                sc->showDomain(D::StyleStudio);
                scopeFocus = nullptr;
                scopeActiveWin = sw;   // even if active-window were stale, a hidden Studio is never in scope
                TEST("menu scope (hidden/closed Studio): does not mutate hidden Style Studio even with null focus",
                     scopeDisabled(MS::kUndo) && !scopeMenu.commands().invokeDirectly(MS::kUndo, false) &&
                     !scopeMenu.perform(juce::ApplicationCommandTarget::InvocationInfo(MS::kUndo)) &&
                     !sc->keyPressed(cmdZ) && sc->styleModel().style().tempo_bpm == editedTempo);
                // While Studio is hidden, a focused editable text field in another window still keeps its own Undo
                juce::TextEditor otherField;
                otherField.setText("x", false);
                otherField.insertTextAtCaret("yz");
                scopeFocus = &otherField;
                scopeActiveWin = host.get();
                TEST("menu scope (hidden Studio, text field focused): Undo undoes only the text field, not hidden Studio",
                     !scopeDisabled(MS::kUndo) && scopeMenu.commands().invokeDirectly(MS::kUndo, false) &&
                     otherField.getText() != "xyz" && sc->styleModel().style().tempo_bpm == editedTempo);

                // 3) Studio visible but unfocused (focus on Live Host or Sounds & Resources non-text control, or null focus with other window active)
                host->showStudio();
                pump(30);
                scopeFocus = liveBtn;
                scopeActiveWin = host.get();
                TEST("menu scope (visible, Live Host focused): Undo/Redo disabled and does not mutate background Style Studio",
                     sw->isVisible() && liveBtn && scopeDisabled(MS::kUndo) && scopeDisabled(MS::kRedo) &&
                     !scopeMenu.commands().invokeDirectly(MS::kUndo, false) &&
                     !scopeMenu.perform(juce::ApplicationCommandTarget::InvocationInfo(MS::kUndo)) &&
                     sc->styleModel().style().tempo_bpm == editedTempo);
                scopeFocus = nullptr;
                scopeActiveWin = resWin;
                TEST("menu scope (visible, other window active with null focus): Undo/Redo disabled and does not mutate background Style Studio",
                     sw->isVisible() && resWin && scopeDisabled(MS::kUndo) &&
                     !scopeMenu.commands().invokeDirectly(MS::kUndo, false) &&
                     sc->styleModel().style().tempo_bpm == editedTempo);
                sc->showDomain(D::Library, 4);
                scopeFocus = resBtn;
                scopeActiveWin = resWin;
                TEST("menu scope (visible, Sounds & Resources focused): Undo/Redo disabled and does not mutate background Library Manager plan",
                     sw->isVisible() && resBtn && scopeDisabled(MS::kUndo) && scopeDisabled(MS::kRedo) &&
                     !scopeMenu.commands().invokeDirectly(MS::kUndo, false) &&
                     !scopeMenu.perform(juce::ApplicationCommandTarget::InvocationInfo(MS::kUndo)) &&
                     lm.plan().size() == 1);

                // 4) Studio reopened / re-focused: Undo/Redo works cleanly again
                sw->closeButtonPressed();
                pump(20);
                host->showStudio();
                pump(30);
                scopeFocus = sc;
                scopeActiveWin = sw;
                const bool lmUndone2 = scopeMenu.commands().invokeDirectly(MS::kUndo, false);
                waitLm();
                const bool lmEmpty2 = lm.plan().empty();
                const bool lmRedone2 = scopeMenu.commands().invokeDirectly(MS::kRedo, false);
                waitLm();
                TEST("menu scope (reopened & re-focused): Undo/Redo works again on Library Manager plan",
                     sw->isVisible() && !scopeDisabled(MS::kUndo) && !scopeDisabled(MS::kRedo) &&
                     lmUndone2 && lmEmpty2 && lmRedone2 && lm.plan().size() == 1);
                sc->showDomain(D::StyleStudio);
                scopeFocus = nullptr;
                scopeActiveWin = sw;
                TEST("menu scope (reopened & re-focused): Undo/Redo works again on Style Studio",
                     scopeMenu.commands().invokeDirectly(MS::kUndo, false) && sc->styleModel().style().tempo_bpm == origTempo &&
                     scopeMenu.commands().invokeDirectly(MS::kRedo, false) && sc->styleModel().style().tempo_bpm == editedTempo);

                fs::remove_all(mroot);
            }
        }
    }

    // ── Resources window (read-only): what a musician reaches from "Resources..." ──
    phase("resources: open + KST");
    {
        namespace fs = std::filesystem;
        using namespace ai_arranger;
        auto host = std::make_unique<app::LiveHostComponent>();
        TEST("button present: Sound Tools...", find<juce::Button>(*host, "Sound Tools...") != nullptr);
        const fs::path root = fs::temp_directory_path() / ("aia-smoke-res-" + std::to_string(::getpid()));
        fs::remove_all(root);
        std::string err;
        media::sound::writePackage(media::sound::buildDemoOrgan(), root / "organ", "", &err);
        media::sound::writeDrumPackage(media::sound::buildDemoKit(), root / "drums", "", &err);
        {   // a load still running when the window goes away must not touch it (Codex P1/P2 round 1)
            auto gone = std::make_unique<app::ResourcesComponent>();
            gone->openPackage(juce::File(root.string() + "/organ"));
            gone.reset();
            pump(400);
            TEST("window destroyed during an async package load: no crash", true);
        }
        app::ResourcesComponent rc;
        auto open = [&](const char* sub) {
            rc.openPackage(juce::File(root.string() + sub));
            TEST("package load runs off the message thread (busy while loading)", rc.loading());
            for (int i = 0; i < 100 && rc.loading(); ++i) pump(20);
            return !rc.loading() && rc.detailsText().startsWith("Opened");
        };
        rc.setSize(980, 640);
        TEST("tabs in order", rc.tabs().getTabNames()[1] == "KST Library" && rc.tabs().getTabNames()[3] == "Convert Sound");
        TEST("empty: tells the user what to open", rc.detailsText().contains("Open Package"));
        open("/organ");
        rc.compareMemory();
        TEST("Memory Check: the untouched template compares without an error", rc.memoryText().contains("OBSERVATION ONLY") &&
             rc.memoryText().contains("Samples: not compared"));
        rc.model().clear();
        TEST("open two packages", open("/organ") && open("/drums"));
        TEST("same package twice refused with a reason", !open("/organ") && rc.detailsText().contains("already open"));
        {   // Close All while a load is pending: the load is dropped, not re-added (Codex round 2)
            app::ResourcesComponent c2;
            c2.openPackage(juce::File(root.string() + "/organ"));
            c2.model().clear();
            for (int i = 0; i < 100 && c2.loading(); ++i) pump(20);
            TEST("Close All during a load: the load is dropped", c2.model().packages().empty());
            std::ofstream(root / "ev.txt") << "aiarranger-evidence\t1\nsource\tR\towner ok\tpa-manager-report\nnode\tpa5x:USR/Style/1\tBallad\nend\t3\n";
            c2.openEvidence(juce::File(root.string() + "/ev.txt"));
            TEST("evidence loads off the message thread", c2.loading());
            for (int i = 0; i < 100 && c2.loading(); ++i) pump(20);
            TEST("evidence opened", c2.model().evidence().size() == 1 && c2.detailsText().contains("Opened evidence"));
        }
        auto* top = rc.tree().getRootItem();
        TEST("tree: Sound + Drum Kit at the top", top && top->getNumSubItems() == 2);
        juce::TreeViewItem* sound = nullptr;
        for (int i = 0; top && i < top->getNumSubItems(); ++i)
            if (top->getSubItem(i)->getUniqueName().contains("/Sound/")) sound = top->getSubItem(i);
        if (sound) sound->setOpen(true);
        TEST("expand Sound -> 2 oscillators", sound && sound->getNumSubItems() == 2);
        TEST("tree rows are announced by name and tag, not 'Level n row m' (GUI validation)",
             sound && sound->getAccessibilityName().startsWith("Sound '") && sound->getAccessibilityName().endsWith(", NO REFS"));
        auto* osc = sound && sound->getNumSubItems() ? sound->getSubItem(0) : nullptr;
        if (osc) osc->setOpen(true);
        auto* ms = osc && osc->getNumSubItems() ? osc->getSubItem(0) : nullptr;
        if (ms) ms->setOpen(true);
        TEST("expand oscillator -> multisample -> samples", ms && ms->getNumSubItems() > 0);
        if (ms && ms->getNumSubItems()) ms->getSubItem(0)->setSelected(true, true);
        pump(50);
        TEST("select a sample: exact bytes, where used, delete verdict, provisional identity",
             rc.detailsText().contains("uncompressed PCM:") && rc.detailsText().contains("Where used: 1") &&
             rc.detailsText().contains("Delete safety: IN USE") && rc.detailsText().contains("provisional: not a Pa5X slot"));
        TEST("summary: budget and unresolved dependencies", rc.summaryText().contains("Open: 2 package(s)") &&
             rc.summaryText().contains("Unresolved dependencies: 0"));
        fs::create_directories(root / "kst/STYLE");
        std::ofstream(root / "kst/STYLE/BANK01.STY") << "x";
        rc.runKst(ui::ResourceBrowserModel::KstAction::Inventory, juce::String(root.string() + "/kst"));
        for (int i = 0; i < 50 && rc.kstText().startsWith("Working"); ++i) pump(50);
        TEST("KST inventory runs in the background and says semantic merge is unavailable",
             rc.kstText().contains("UNAVAILABLE") && rc.kstText().contains("STY"));
        phase("resources: backup KST");
        {   // Backup KST: verified copy into a new folder; refusals, cancel and window close leave nothing presented as a backup
            const fs::path kst = root / "kst", bdir = root / "kst-backups";
            fs::create_directories(bdir);
            auto waitBackup = [&](app::ResourcesComponent& c) { for (int i = 0; i < 600 && c.backingUp(); ++i) pump(20); };
            const auto b1 = app::ResourcesComponent::backupFolderFor(juce::File(kst.string()), juce::File(bdir.string()));
            TEST("backup folder name: '<source> backup <date time>' inside the chosen folder",
                 b1.getParentDirectory() == juce::File(bdir.string()) && b1.getFileName().startsWith("kst backup 20"));
            rc.startBackup(juce::File(kst.string()), b1);
            TEST("backup runs in the background", rc.backingUp());
            TEST("a11y: while a backup runs, every disabled button says why", silentDisabled(rc).isEmpty());
            waitBackup(rc);
            const fs::path b1p = b1.getFullPathName().toStdString();
            TEST("Backup KST: complete and verified, manifest beside it, progress full",
                 rc.kstText().startsWith("Backup complete and verified") && media::diff(kst, b1p).same() && media::verifyBackup(b1p).empty() &&
                 rc.backupProgress() == 1.0);
            TEST("Backup KST: the copy ran on a worker thread, not the message thread", rc.lastBackupJob().writerThread != 0 &&
                 rc.lastBackupJob().writerThread != jobs::thisThread());
            TEST("Backup KST runs as an export job: its report sits beside the backup", fs::is_regular_file(b1p.string() + ".export.md") &&
                 rc.kstText().contains("Export job #"));
            rc.startBackup(juce::File(kst.string()), juce::File((kst / "STYLE/inside").string()));
            waitBackup(rc);
            TEST("Backup KST into a folder inside its source is refused, nothing created there (D18)", rc.kstText().contains("No backup was made") &&
                 (rc.kstText().contains("overlaps") || rc.kstText().contains("inside the source")) && !fs::exists(kst / "STYLE/inside") &&
                 !fs::exists(kst / "STYLE/inside.INCOMPLETE"));
            rc.startVerify(b1);
            TEST("Verify Backup (the check) runs off the message thread", rc.backingUp());
            TEST("a11y: while a verify runs, every disabled button says why", silentDisabled(rc).isEmpty());
            waitBackup(rc);
            TEST("Verify Backup: a good backup verifies", rc.kstText().startsWith("Backup verified: all 1 files"));
            std::ofstream(b1p / "STYLE/BANK01.STY") << "tampered";
            rc.startVerify(b1);
            waitBackup(rc);
            TEST("Verify Backup: a changed file is reported, nothing is changed", rc.kstText().startsWith("Backup NOT verified") &&
                                                                                 rc.kstText().contains("changed: STYLE/BANK01.STY"));
            std::ofstream(b1p / "STYLE/BANK01.STY") << "x";
            rc.startVerify(juce::File(kst.string()));
            waitBackup(rc);
            TEST("Verify Backup: a folder without a manifest is not a backup", rc.kstText().contains("no manifest"));
            rc.startBackup(juce::File(kst.string()), b1);
            waitBackup(rc);
            TEST("Backup KST never reuses an existing folder", rc.kstText().contains("already exists") && rc.kstText().contains("No backup was made") &&
                                                                media::verifyBackup(b1p).empty());
            rc.startBackup(juce::File(kst.string()), juce::File("/Volumes/AIARR-NO-SUCH/kst backup"));
            waitBackup(rc);
            TEST("Backup KST refuses a USB stick (mounted volume)", rc.kstText().contains("mounted volume"));
            fs::create_directories(root / "bigkst/PCM");   // a large source so that cancel and close land mid-copy
            { std::ofstream big(root / "bigkst/PCM/RAM01.PCM", std::ios::binary); std::string mb(1 << 20, 'p'); for (int i = 0; i < 256; ++i) big << mb; }
            const fs::path b2 = bdir / "cancelled";
            rc.startBackup(juce::File((root / "bigkst").string()), juce::File(b2.string()));
            rc.cancelBackup();
            waitBackup(rc);
            // Cancelled before the copy started (during the source scan): nothing exists. Later: the partial copy stays, marked INCOMPLETE.
            // Either way nothing is published and nothing carries a manifest.
            auto notPublished = [&](const fs::path& d) {
                return !fs::exists(d) && !fs::exists(media::backupManifestPath(d)) &&
                       std::all_of(fs::directory_iterator(d.parent_path()), fs::directory_iterator(), [&](const fs::directory_entry& e) {
                           const auto n = e.path().filename().string();
                           return n.rfind(d.filename().string(), 0) != 0 || n == d.filename().string() + ".INCOMPLETE";
                       });
            };
            TEST("Backup KST cancel: reported, not published, any partial copy marked INCOMPLETE, buttons back",
                 rc.kstText().contains("cancelled") && notPublished(b2) && !rc.backingUp());
            {
                auto c = std::make_unique<app::ResourcesComponent>();
                const fs::path b3 = bdir / "closed";
                c->startBackup(juce::File((root / "bigkst").string()), juce::File(b3.string()));
                pump(20);
                const auto t0 = std::chrono::steady_clock::now();
                c.reset();
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                std::printf("  info: closing during a backup took %.0f ms\n", ms);
                TEST("closing the window during a backup stops it promptly; nothing published, any partial copy marked INCOMPLETE", ms < 1000 && notPublished(b3));
            }
            {   // closing the window during Verify Backup: the check stops, its result is dropped, nothing is changed
                auto c = std::make_unique<app::ResourcesComponent>();
                c->startVerify(b1);
                c.reset();
                pump(100);
                TEST("closing the window during Verify Backup is safe; the backup is unchanged", media::verifyBackup(b1p).empty());
            }
            fs::remove_all(root / "bigkst");
        }
        rc.memoryBefore().setText("aiarranger-memory-info\t1\nsamples\t3\n");
        rc.memoryAfter().setText("aiarranger-memory-info\t1\nsamples\t50\n");
        rc.compareMemory();
        TEST("Memory Check: compares with the open packages (47 samples)", rc.memoryText().contains("predicted +47  MATCH") &&
             rc.memoryText().contains("does not validate"));

        phase("resources: convert sound");
        // ── Convert Sound: WAV folder -> preview -> package -> opens in Resource Graph; UI stays responsive ──
        {
            // Message-loop watchdog: the longest gap between 20 ms timer ticks while work runs.
            struct Watch : juce::Timer {
                std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now();
                double worstMs = 0;
                void timerCallback() override {
                    const auto now = std::chrono::steady_clock::now();
                    worstMs = std::max(worstMs, std::chrono::duration<double, std::milli>(now - last).count());
                    last = now;
                }
            } watch;
            // 2 layers x 32 keys, stereo, 2.5 s each: ~30 MB of PCM (original synthetic sines).
            fs::create_directories(root / "big");
            for (const char* layer : {"Soft", "Hard"})
                for (int k = 48; k < 80; ++k) {
                    media::sound::Sample sm;
                    sm.root = uint8_t(k); sm.rate = 48000; sm.channels = 2;
                    const double f = 440 * std::pow(2.0, (k - 69) / 12.0);
                    for (int i = 0; i < 120000; ++i) { const auto v = int16_t(8000 * std::sin(2 * M_PI * f * i / 48000)); sm.pcm.push_back(v); sm.pcm.push_back(v); }
                    sm.looped = true; sm.loopStart = 60000; sm.loopEnd = 120000;
                    const auto b = media::sound::writeWav(sm);
                    std::ofstream(root / "big" / (std::string(layer) + "_" + std::to_string(k) + "_" + std::to_string(k) + "_" + std::to_string(k) + ".wav"),
                                  std::ios::binary).write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size()));
                }
            rc.model().clear();
            auto& cv = rc.converter();
            {   // KRONOS Save Sampling Data folder (Korg-format KMP/KSF from the documented layout, synthetic audio)
                using namespace korgfix;
                const auto k = root / "kronos";
                put(k / "EPIAN000.KMP", kmp("E.Piano -L", {{48, 59, 0, 0, "EPL00000.KSF"}, {72, 127, 5, 0, "EPL00001.KSF"}}));
                put(k / "EPIAN001.KMP", kmp("E.Piano -R", {{48, 59, 0, 0, "EPR00000.KSF"}, {72, 127, 5, 0, "EPR00001.KSF"}}));
                for (const char* f : {"EPL00000.KSF", "EPR00000.KSF", "EPL00001.KSF", "EPR00001.KSF"})
                    put(k / f, ksf({tone(48000, 262, 7000, f[2]), 48000, 0, 24000, 47999}));
                TEST("Convert Sound: a KRONOS folder is recognised; the -L/-R pair is one layer",
                     cv.inspectFolder(juce::File(k.string())) && cv.model().korg() && cv.orderField().getText() == "E.Piano");
                cv.nameField().setText("Kronos EP");
                pump(50);
                cv.buildPreview();
                TEST("a11y: while a preview reads samples, every disabled button says why", silentDisabled(cv).isEmpty());
                for (int i = 0; i < 1500 && cv.busy(); ++i) pump(20);
                TEST("Convert Sound: KRONOS preview shows the stereo zones, root and loop",
                     cv.model().built() && cv.previewText().contains("C-1 -B3    C3") && cv.previewText().contains("C4  -G9    C5") && cv.previewText().contains("24000-48000") &&
                     cv.model().instrument().samples.size() == 2 && cv.model().instrument().samples[0].channels == 2);
            }
            {   // KSF samples without a KMP: roots measured, zones proposed into the editable mapping field
                using namespace korgfix;
                const auto k = root / "ksfonly";
                put(k / "MS000000.KSF", ksf({tone(48000, 130.81, 7000, 1), 48000, 0, 24000, 47999, 0x20}, nullptr, "VLN48"));
                put(k / "MS000001.KSF", ksf({tone(48000, 261.63, 7000, 2), 48000, 0, 24000, 47999, 0x20}, nullptr, "VLN60"));
                TEST("Convert Sound: a KSF-only folder is accepted, the mapping editor appears empty",
                     cv.inspectFolder(juce::File(k.string())) && cv.model().ksf() && cv.mappingField().isVisible() && cv.mappingField().isEmpty() &&
                     cv.orderField().getText() == "ksfonly" && cv.splitsField().isEmpty());
                cv.nameField().setText("KSF Strings");
                pump(50);
                cv.buildPreview();
                for (int i = 0; i < 1500 && cv.busy(); ++i) pump(20);
                TEST("Convert Sound: Preview fills the proposed mapping and builds it",
                     cv.model().built() && cv.mappingField().getText().contains("MS000001.KSF     C4    F#3   G9") &&
                     cv.previewText().contains("C-1 -F3    C3") && cv.model().instrument().samples.size() == 2);
                TEST("Convert Sound: the KSF explanation (exact / measured / estimated / missing, quality) shows before Generate",
                     cv.recipeText().contains("EXACT (copied from the KSF files") && cv.recipeText().contains("MISSING (needs the original KMP") &&
                     cv.recipeText().contains("QUALITY (measured") && cv.recipeText().contains("root as measured"));
                cv.mappingField().setText("MS000000.KSF C3 C-1 B3\nMS000001.KSF C4 C4 G9 +7\n");   // the musician edits
                pump(50);
                TEST("Convert Sound: editing the mapping invalidates the preview", !cv.model().built());
                cv.buildPreview();
                for (int i = 0; i < 1500 && cv.busy(); ++i) pump(20);
                TEST("Convert Sound: the edited mapping is what is built", cv.model().built() && cv.previewText().contains("C-1 -B3    C3") &&
                     cv.model().instrument().layers[0].zones[1].tuneCents == 7);
                TEST("Convert Sound: the mapping editor hides for other folders",
                     cv.inspectFolder(juce::File(root.string() + "/kronos")) && !cv.mappingField().isVisible());
            }
            TEST("Convert Sound: a folder of wrongly named files gets a clear message", !cv.inspectFolder(juce::File(root.string() + "/kst")));
            TEST("Convert Sound: inspect lists layers and proposes order and splits",
                 cv.inspectFolder(juce::File(root.string() + "/big")) && cv.orderField().getText() == "Soft,Hard" && cv.splitsField().getText() == "64");
            cv.nameField().setText("Big Sine");
            cv.orderField().setText("Soft,Hard");
            pump(50);   // typed edits notify asynchronously
            watch.last = std::chrono::steady_clock::now(); watch.worstMs = 0; watch.startTimer(20);
            cv.buildPreview();
            TEST("preview decodes off the message thread", cv.busy());
            for (int i = 0; i < 1500 && cv.busy(); ++i) pump(20);
            const double previewGap = watch.worstMs;
            TEST("preview ready: map, checks, exact bytes, recipe", cv.model().built() && cv.previewText().contains("Layer 'Soft'  velocity 0-63") &&
                 cv.previewText().contains("30720000 bytes uncompressed PCM (exact") && cv.recipeText().contains("POST-IMPORT CONFIGURATION"));
            {   // key map: a one-key zone shows the zone colour, the root is only a tick (snapshot defect 2026-11-09)
                app::KeyMapView v;
                v.setBounds(0, 0, 128 * 8 + 128, 100);
                v.setInstrument(&cv.model().instrument());
                const auto img = v.createComponentSnapshot(v.getLocalBounds(), true, 1.0f);
                const auto px = img.getPixelAt(4 + 120 + 60 * 8 + 4, 4 + 10);   // key C4, upper part of the top row
                TEST("key map: one-key zone keeps its zone colour (root drawn as a tick)", px.getBlue() > px.getRed());
            }
            TEST("checks name the limited key range", cv.previewText().contains("plays only C3-G5"));
            {   // Codex review of bfe83b5: replaced texts are not kept as undo history
                app::TextView tv;
                tv.setText("first"); tv.setText("second");
                TEST("text view keeps no undo history of replaced texts", !tv.canUndo() && tv.shownText() == "second");
            }
            {   // #44: report panes (TextView, no wrap) take a large report without a stall and show exactly its text
                std::string big;
                for (int i = 0; big.size() < 440 * 1024; ++i)
                    big += "STYLE/BANK" + std::to_string(i % 97) + "/style" + std::to_string(i) + ".stg  3f9a0c2e5b7d4a1f8e6c0b9d2a7e5f3c1b8d6a4e2f0c9b7a5d3e1f8c6b4a2d0e  12345\n";
                const juce::String report(big);
                const auto since = [](auto t0) { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); };
                app::TextView pane;
                pane.setBounds(0, 0, 900, 500);
                auto t0 = std::chrono::steady_clock::now();
                pane.setText(report, false);
                const double setMs = since(t0);
                app::JobsView jobs;
                jobs.setBounds(0, 0, 900, 600);
                jobs.setReport(report);
                t0 = std::chrono::steady_clock::now();
                for (int tick = 0; tick < 100; ++tick) { jobs.setList("#1  KST backup  running " + juce::String(tick) + "%\n"); jobs.setReport(report); }
                const double tickMs = since(t0) / 100;
                std::printf("  info: 440 KB report set in %.1f ms; job list tick with the report open %.2f ms\n", setMs, tickMs);
                TEST("report pane: a 440 KB report is set in under 50 ms and shown exactly as given (no wrap)",
                     setMs < 50 && pane.shownText() == report && pane.getText() == report);
                TEST("job list: a progress tick re-sets only the list, not the open report (under 2 ms per tick)",
                     tickMs < 2 && jobs.getText() == "#1  KST backup  running 99%\n" + report);
                {   // #44 / owner step 4: what a user does with a report pane. No system clipboard is touched.
                    auto& ed = pane.editor();
                    ed.selectAll();
                    juce::ApplicationCommandInfo copyInfo(juce::StandardApplicationCommandIDs::copy);
                    ed.getCommandInfo(juce::StandardApplicationCommandIDs::copy, copyInfo);
                    TEST("report pane: select-all selects exactly the report text and Copy is enabled while read-only",
                         ed.isReadOnly() && ed.getTextInRange(ed.getHighlightedRegion()) == report && (copyInfo.flags & juce::ApplicationCommandInfo::isDisabled) == 0);
                    ed.scrollToLine(4000);
                    TEST("report pane: scrolling reaches a line deep in a 5 000-line report", ed.getFirstLineOnScreen() == 4000);
                    // JUCE gives a handler only to a component on a native window, which the smoke has none; a read-only
                    // CodeEditorComponent is created as AccessibilityRole::staticText (juce_CodeEditorComponent.cpp).
                    pane.setTitle("Test report");
                    TEST("report pane: it is accessible (not ignored), read-only, and its title is the editor's", ed.isAccessible() && ed.isReadOnly() &&
                         ed.getTitle() == "Test report");
                }
            }
            {   // recipe prose wraps to the pane instead of scrolling sideways (GUI validation 2026-11-09)
                cv.setSize(1000, 700);
                const auto shown = cv.recipeShownText();
                int longest = 0;
                for (const auto& l : juce::StringArray::fromLines(shown)) longest = std::max(longest, l.length());
                TEST("recipe wraps to the pane width, mapping table does not", shown.contains("POST-IMPORT") && longest < 60 &&
                     cv.recipeText().removeCharacters(" \n") == shown.removeCharacters(" \n"));
            }
            watch.last = std::chrono::steady_clock::now(); watch.worstMs = 0;
            cv.generate(juce::File(root.string() + "/out/Big Sine"));
            if (auto* g = find<juce::Button>(cv, "Generate Package..."))
                TEST("a11y: while the package is written, Generate says so (not 'after Preview')",
                     !g->isEnabled() && g->getTooltip().containsIgnoreCase("writ") && !g->getTooltip().startsWith("Available after Preview"));
            else TEST("a11y: Convert Sound has a Generate Package... button", false);
            TEST("a11y: while the package is written, every disabled button says why", silentDisabled(cv).isEmpty());
            for (int i = 0; i < 3000 && cv.busy(); ++i) pump(20);
            const double generateGap = watch.worstMs;
            TEST("generate: package written, summary with budget", cv.statusText().startsWith("Package written") && cv.previewText().contains("verdict: fits") &&
                 fs::exists(root / "out/Big Sine/RESOURCES.tsv"));
            TEST("Generate: the package was written on a worker thread, not the message thread", cv.lastJob().writerThread != 0 &&
                 cv.lastJob().writerThread != jobs::thisThread());
            TEST("Generate runs as an export job: report beside the package, no work folder left", fs::is_regular_file(root / "out/Big Sine.export.md") &&
                 !fs::exists(root / "out/Big Sine.INCOMPLETE") && !cv.previewText().contains(".INCOMPLETE"));
            watch.last = std::chrono::steady_clock::now(); watch.worstMs = 0;
            for (int i = 0; i < 1500 && rc.loading(); ++i) pump(20);
            const double loadGap = watch.worstMs;
            watch.stopTimer();
            TEST("the new package opens in Resource Graph", rc.tabs().getCurrentTabIndex() == 0 && rc.model().packages().size() == 1 &&
                 rc.summaryText().contains("unique sample resources  64 (0 mono, 64 stereo)"));
            {   // Verify Package... (read-only): the generated package, then a damaged copy as a stick copy might be
                rc.verifyPackage(juce::File(root.string() + "/out/Big Sine"));
                for (int i = 0; i < 1500 && rc.loading(); ++i) pump(20);
                TEST("Verify Package: the generated package verifies", rc.detailsText().startsWith("Package verified: all ") && rc.detailsText().contains("loads back"));
                fs::copy(root / "out/Big Sine", root / "stick-copy", fs::copy_options::recursive);
                fs::remove(root / "stick-copy/RESOURCES.tsv");
                rc.verifyPackage(juce::File(root.string() + "/stick-copy"));
                for (int i = 0; i < 1500 && rc.loading(); ++i) pump(20);
                TEST("Verify Package: a copy missing a file is NOT verified and names it", rc.detailsText().startsWith("NOT verified") &&
                     rc.detailsText().contains("missing: RESOURCES.tsv") && rc.detailsText().contains("Do not import this copy"));
            }
            std::printf("  info: longest UI stall: preview %.0f ms, generate %.0f ms, load %.0f ms\n", previewGap, generateGap, loadGap);
            TEST("UI stays responsive (no stall over 500 ms) while a 30 MB Sound is decoded, written and loaded",
                 previewGap < 500 && generateGap < 500 && loadGap < 500);
            {   // Codex round 1 (conversion): edits invalidate the preview; a stale Generate result does not take over
                cv.splitsField().setText("100");
                pump(50);
                TEST("editing a setting after Preview disables writing the old mapping", !cv.model().built());
                cv.generate(juce::File(root.string() + "/out/Stale"));
                for (int i = 0; i < 50 && cv.busy(); ++i) pump(20);
                TEST("Generate with a stale preview writes nothing", !fs::exists(root / "out/Stale"));
                cv.splitsField().setText("64");
                pump(50);
                cv.buildPreview();
                for (int i = 0; i < 1500 && cv.busy(); ++i) pump(20);
                cv.generate(juce::File(root.string() + "/big/Inside"));
                for (int i = 0; i < 1500 && cv.busy(); ++i) pump(20);
                TEST("Generate into a folder inside the source WAV folder is refused, nothing created there (D18)",
                     cv.statusText().contains("overlaps the job's source") && !fs::exists(root / "big/Inside") && !fs::exists(root / "big/Inside.INCOMPLETE"));
                cv.splitsField().setText("64");
                pump(50);
                cv.buildPreview();
                for (int i = 0; i < 1500 && cv.busy(); ++i) pump(20);
                rc.tabs().setCurrentTabIndex(3);
                cv.generate(juce::File(root.string() + "/out/Older"));
                cv.inspectFolder(juce::File(root.string() + "/big"));   // the user moves on while it writes
                if (auto* g = find<juce::Button>(cv, "Generate Package..."))   // Codex r2: it will not come back when this write lands
                    TEST("a11y: settings changed while writing: Generate asks for Preview, not for the write to finish",
                         !g->isEnabled() && g->getTooltip().contains("Preview") && !g->getTooltip().contains("when it is written"));
                for (int i = 0; i < 3000 && cv.busy(); ++i) pump(20);
                TEST("an older Generate finishing does not replace newer state or switch tabs",
                     fs::exists(root / "out/Older/RESOURCES.tsv") && !cv.statusText().startsWith("Package written") && rc.tabs().getCurrentTabIndex() == 3);
                cv.buildPreview();
                for (int i = 0; i < 1500 && cv.busy(); ++i) pump(20);
            }
            {   // Codex L2 P1: two overlapping Generates (the button is enabled again by a preview) each count once and land once
                cv.generate(juce::File(root.string() + "/out/Twice A"));
                cv.generate(juce::File(root.string() + "/out/Twice B"));
                for (int i = 0; i < 3000 && cv.busy(); ++i) pump(20);
                TEST("two overlapping Generates both land and leave the page idle (busy() false)", !cv.busy() &&
                     fs::exists(root / "out/Twice A/RESOURCES.tsv") && fs::exists(root / "out/Twice B/RESOURCES.tsv"));
            }
            {   // closing Convert Sound while Generate writes: its job is cancelled, its result dropped, nothing published
                const int workers = jobs::JobQueue::workers();
                auto c = std::make_unique<app::SoundConversionComponent>();
                c->inspectFolder(juce::File(root.string() + "/big"));
                c->buildPreview();
                for (int i = 0; i < 1500 && c->busy(); ++i) pump(20);
                c->generate(juce::File(root.string() + "/out/Closed"));
                c.reset();
                for (int i = 0; i < 500 && jobs::JobQueue::workers() > workers; ++i) pump(20);
                TEST("closing Convert Sound during Generate: no crash, nothing published, its worker exits", !fs::exists(root / "out/Closed") &&
                     jobs::JobQueue::workers() == workers);
            }
            TEST("generate refuses an existing folder", [&] { cv.generate(juce::File(root.string() + "/out/Big Sine"));
                 for (int i = 0; i < 500 && cv.busy(); ++i) pump(20); return cv.statusText().contains("already exists"); }());
            {   // P1: one editable zone map for every source; edits apply at the next Preview
                TEST("Convert Sound: Preview proposes the zone map", cv.zoneMapField().getText().contains("layer 0 63 Soft") &&
                     cv.zoneMapField().getText().contains("layer 64 127 Hard") && cv.zoneMapField().getText().contains("zone "));
                const auto z = cv.zoneMapField().getText().replace("layer 0 63 Soft", "layer 0 79 Soft").replace("layer 64 127 Hard", "layer 80 127 Hard");
                {   // #41: a juce::TextEditor took 0.3 s to show this 6 KB map on the message thread, 3.6 s with no width yet
                    app::EditView fresh;
                    const auto t0 = std::chrono::steady_clock::now();
                    fresh.setText(z, false);
                    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                    std::printf("  info: zone map (%d chars) set in %.1f ms\n", z.length(), ms);
                    TEST("the zone map editor takes the whole map without a re-layout stall (under 50 ms, no width yet)",
                         ms < 50 && fresh.getText() == z && !fresh.isEmpty());
                }
                cv.zoneMapField().setText(z);
                pump(50);
                TEST("Convert Sound: editing the zone map invalidates the preview", !cv.model().built());
                cv.buildPreview();
                for (int i = 0; i < 1500 && cv.busy(); ++i) pump(20);
                TEST("Convert Sound: Preview applies the edited zone map (velocity split moved), the text is kept",
                     cv.model().built() && cv.previewText().contains("Layer 'Soft'  velocity 0-79") && cv.zoneMapField().getText() == z);
                cv.splitsField().setText("70");
                pump(50);
                TEST("Convert Sound: changing the splits clears the zone map (proposed again at Preview)", cv.zoneMapField().isEmpty());
            }
        }

        phase("resources: sample plugin");
        // ── Sample Plugin: AU/VST -> offline render in a separate process -> preview -> package ──
        {
            auto& ps = rc.sampler();
            TEST("five tabs, the last is Sample Plugin", rc.tabs().getNumTabs() == 5 && rc.tabs().getTabNames()[4] == "Sample Plugin");
            TEST("not ready until an instrument is chosen", ps.estimateText().startsWith("Not ready: choose an instrument"));
            TEST("the empty key map tells this tab's next step, not the WAV tab's", ps.keyMap().emptyText().startsWith("Render Samples to see"));
            auto waitIdle = [&](int ms) { for (int i = 0; i < ms / 20 && ps.busy(); ++i) pump(20); };
            const std::string lister = "if [ \"$1\" = list ]; then printf 'AudioUnit\\tFake Synth\\tTest\\tfake-id\\n'; exit 0; fi\n"
                                       "if [ \"$1\" = programs ]; then printf 'program\\t0\\tSoft Pad\\nprogram\\t1\\tBright Lead\\n'; exit 0; fi\n"
                                       "while [ $# -gt 0 ]; do [ \"$1\" = --out ] && OUT=\"$2\"; shift; done\n";
            auto fake = [&](const char* name, const std::string& body) {
                const auto p = root / name;
                std::ofstream(p) << "#!/bin/sh\n" << lister << body;
                fs::permissions(p, fs::perms::owner_all);
                return juce::File(p.string());
            };
            auto form = [&](app::PluginSamplerComponent& c, const juce::File& exe, const juce::String& instrument, const juce::String& name) {
                c.setSamplerExecutable(exe);
                c.findInstruments();
                if (!silentDisabled(c).isEmpty()) TEST("a11y: while instruments are searched, every disabled button says why", false);
                for (int i = 0; i < 1500 && c.instrumentNames().isEmpty(); ++i) pump(20);
                const bool found = c.selectInstrument(instrument);
                for (auto [k, v] : {std::pair<const char*, const char*>{"Lowest note", "C3"}, {"Highest note", "c5"}, {"Every (semitones)", "12"},
                                    {"Velocities, softest first", "60,110"}, {"Hold (s)", "1.0"}, {"Release (s)", "0.5"}})
                    c.field(k).setText(v);
                c.field("Sound name").setText(name);
                pump(50);
                return found;
            };
            auto run = [&](const juce::File& exe) {
                form(ps, exe, "Fake Synth", "Fake");
                ps.startRender();
                const auto staging = ps.stagingFolder();
                waitIdle(10000);
                return staging;
            };
            {   // program names from the plugin fill the Program field with the index the sampler renders
                form(ps, fake("progs.sh", "exit 1\n"), "Fake Synth", "Fake");
                auto& pc = ps.programChoice();
                for (int i = 0; i < 250 && pc.getNumItems() == 0; ++i) pump(20);
                const bool listed = pc.getNumItems() == 3 && pc.getItemText(2) == "1: Bright Lead" && pc.isEnabled() && ps.field("Program").getText().isEmpty();
                pc.setSelectedId(3, juce::sendNotificationSync);
                const bool picked = ps.field("Program").getText() == "1";
                pc.setSelectedId(1, juce::sendNotificationSync);
                TEST("program list: names shown, choosing one sets its index, 'current sound' clears it",
                     listed && picked && ps.field("Program").getText().isEmpty());
                pc.setSelectedId(3, juce::sendNotificationSync);
                ps.findInstruments();   // a new scan clears the instrument; the old program must not stay selected
                for (int i = 0; i < 250 && ps.instrumentNames().isEmpty(); ++i) pump(20);
                TEST("program choice is cleared when the instrument changes", ps.field("Program").getText().isEmpty());
            }
            juce::File st = run(fake("fail.sh", "echo 'JUCE v8.0.4'\necho 'cannot load Fake Synth: the plugin refused to open' >&2\nexit 1\n"));
            TEST("plugin load failure: the tool's message is shown, nothing kept",
                 ps.statusText().contains("Render failed: cannot load Fake Synth: the plugin refused to open") && !st.exists() && !ps.rendered());
            st = run(fake("nopkg.sh", "printf 'progress\\t1\\t1\\n' >&2\nexit 0\n"));
            TEST("tool exits 0 without a package: reported as a failure", ps.statusText().contains("ended without a package") && !st.exists());
            st = run(fake("badwav.sh", "mkdir -p \"$OUT/wav\"\necho junk > \"$OUT/wav/Fake_060_000_127.wav\"\n"
                                       "printf 'layers\\tFake\\nsplits\\t\\npackage\\t%s\\n' \"$OUT\"\nexit 0\n"));
            TEST("invalid plugin output (unreadable WAV) rejected, nothing kept",
                 ps.statusText().contains("not a valid package") && !ps.rendered() && !st.exists());

            const auto pidFile = root / "hang.pid";
            const auto hang = fake("hang.sh", "echo $$ > '" + pidFile.string() + "'\nprintf 'progress\\t1\\t10\\n' >&2\nexec sleep 60\n");
            auto pidAlive = [&] { std::ifstream f(pidFile); int pid = 0; f >> pid; return pid > 0 && ::kill(pid, 0) == 0; };
            form(ps, hang, "Fake Synth", "Fake");
            ps.startRender();
            st = ps.stagingFolder();
            for (int i = 0; i < 250 && ps.progress() <= 0; ++i) pump(20);
            TEST("progress arrives while the tool runs", ps.progress() > 0.05 && ps.statusText().contains("note 1 of 10") && pidAlive());
            ps.cancelRender();
            waitIdle(5000);
            TEST("cancel: the process is killed, staging removed, UI idle", ps.statusText().startsWith("Cancelled") && !pidAlive() && !st.exists() && !ps.busy());
            fs::remove(pidFile);
            {   // app shutdown during sampling
                auto c = std::make_unique<app::PluginSamplerComponent>(nullptr);
                form(*c, hang, "Fake Synth", "Fake");
                c->startRender();
                const auto cst = c->stagingFolder();
                for (int i = 0; i < 250 && c->progress() <= 0; ++i) pump(20);
                const bool wasRunning = pidAlive();
                const auto t0 = std::chrono::steady_clock::now();
                c.reset();
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                pump(100);
                std::printf("  info: close mid-render took %.0f ms (component teardown included)\n", ms);
                TEST("closing the window mid-render kills the tool quickly and removes staging", wasRunning && !pidAlive() && ms < 2000 && !cst.exists());
            }
            {   // Codex r5 P1: a render inside the Studio counts for its quit guard, and Cancel Jobs and Quit stops it
                using W = app::StudioComponent::WorkChoice;
                app::StudioComponent s([] {});
                auto& sp = s.resources().sampler();
                form(sp, hang, "Fake Synth", "Fake");
                sp.startRender();
                const auto sst = sp.stagingFolder();
                for (int i = 0; i < 250 && sp.progress() <= 0; ++i) pump(20);
                int q = 0;
                const bool deferred = !s.requestQuit([&q] { ++q; });
                const auto* still = find<juce::Label>(s.page(app::StudioComponent::Domain::ImportExport), "Still running:");
                TEST("Codex r5 P1: a Sample Plugin render in the Studio makes busy() true; quit is deferred and the prompt names it",
                     pidAlive() && s.busy() && deferred && q == 0 && s.workPromptShown() && still && still->getText().contains("Sample Plugin"));
                s.resolveRunningWork(W::CancelJobsAndQuit);
                for (int i = 0; i < 250 && q == 0; ++i) pump(20);
                pump(200);
                TEST("Codex r5 P1: Cancel Jobs and Quit stops the render (tool killed, staging removed), then quits once",
                     q == 1 && !pidAlive() && !sst.exists() && !sp.busy() && !s.busy());
                fs::remove(pidFile);
            }

            {   // a helper started by the plugin keeps the output pipe open after the sampler is killed
                const auto orphanPid = root / "orphan.pid";
                const auto orphan = fake("orphan.sh", "sleep 60 &\necho $! > '" + orphanPid.string() + "'\necho $$ > '" + pidFile.string() +
                                                          "'\nprintf 'progress\\t1\\t10\\n' >&2\nexec sleep 60\n");
                auto killOrphan = [&] { std::ifstream f(orphanPid); int pid = 0; f >> pid; if (pid > 0) ::kill(pid, SIGKILL); fs::remove(orphanPid); };
                form(ps, orphan, "Fake Synth", "Fake");
                ps.startRender();
                st = ps.stagingFolder();
                for (int i = 0; i < 250 && ps.progress() <= 0; ++i) pump(20);
                ps.cancelRender();
                const auto t0 = std::chrono::steady_clock::now();
                waitIdle(6000);
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                TEST("cancel finishes even when a helper holds the output pipe open", ps.statusText().startsWith("Cancelled") && !ps.busy() &&
                                                                                        !pidAlive() && !st.exists() && ms < 4000);
                killOrphan();
                fs::remove(pidFile);
                auto c = std::make_unique<app::PluginSamplerComponent>(nullptr);
                form(*c, orphan, "Fake Synth", "Fake");
                c->startRender();
                for (int i = 0; i < 250 && c->progress() <= 0; ++i) pump(20);
                const auto t1 = std::chrono::steady_clock::now();
                c.reset();
                const double closeMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count();
                const bool alive = pidAlive();
                std::printf("  info: close with a held pipe took %.0f ms, sampler alive %d\n", closeMs, int(alive));
                TEST("closing the window is bounded even when a helper holds the output pipe open", closeMs < 1500 && !alive);
                killOrphan();
                fs::remove(pidFile);
                {   // the same close, process wrapper only: separates the 500 ms reader wait from the rest of the teardown
                    auto p = std::make_unique<app::SamplerProcess>();
                    bool progressed = false;
                    p->start(orphan, {"render", "--out", (root / "orphan-out").string()}, [&](const std::string& l) { progressed |= l.rfind("progress", 0) == 0; },
                             [](int, bool) {});
                    for (int i = 0; i < 250 && !progressed; ++i) pump(20);
                    const auto t2 = std::chrono::steady_clock::now();
                    p.reset();
                    const double waitMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t2).count();
                    std::printf("  info: held pipe, two separate closes: SamplerProcess alone %.0f ms (deadline %d ms), whole component %.0f ms\n", waitMs,
                                app::SamplerProcess::kCloseGraceMs, closeMs);
                    TEST("held pipe: the process wrapper waits the 500 ms bound (under 600 ms, not the 2 s cancel grace)", progressed && waitMs >= 500 && waitMs < 600 && !pidAlive());
                    killOrphan();
                    fs::remove(pidFile);
                }
            }
            {   // a finished process is never signalled again: its PID may already belong to another program
                app::SamplerProcess p;
                bool done = false;
                p.start(juce::File("/bin/echo"), {"hi"}, [](const std::string&) {}, [&](int, bool) { done = true; });
                for (int i = 0; i < 250 && !done; ++i) pump(20);
                TEST("cancel after the tool exited sends no signal", done && !p.running() && !p.cancel());
            }

            phase("resources: sample plugin real render");
            // Real offline render with an instrument that ships with macOS (Apple DLSMusicDevice).
            const auto real = app::PluginSamplerComponent::locateSampler();
            if (const char* req = std::getenv("AIARR_REQUIRE_REAL_PLUGIN"); req && *req == '1') {   // CI: the exact build-tree tool, not a search
                const char* given = std::getenv("AIARR_PLUGIN_SAMPLER");
                TEST("CTest passes the sampler's exact path (AIARR_PLUGIN_SAMPLER)", given && *given && real == juce::File(given) && real.existsAsFile());
            }
            if (!real.existsAsFile() || !form(ps, real, "DLSMusicDevice", "DLS Piano")) {
                std::printf("  SKIP: real plugin render (%s)\n", real.existsAsFile() ? "DLSMusicDevice not installed" : "sampler tool not built");
                // CI sets AIARR_REQUIRE_REAL_PLUGIN=1: there a skipped real render is a failure, not silent partial coverage.
                if (const char* req = std::getenv("AIARR_REQUIRE_REAL_PLUGIN"); req && *req == '1')
                    TEST("real plugin render ran (required by AIARR_REQUIRE_REAL_PLUGIN)", false);
            } else {
                struct Watch : juce::Timer {
                    std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now();
                    double worstMs = 0;
                    void timerCallback() override {
                        const auto now = std::chrono::steady_clock::now();
                        worstMs = std::max(worstMs, std::chrono::duration<double, std::milli>(now - last).count());
                        last = now;
                    }
                } watch;
                ps.loopToggle().setToggleState(true, juce::sendNotificationSync);
                TEST("estimate before rendering", ps.estimateText().startsWith("6 samples (3 notes x 2 layers), 9 s of audio"));
                TEST("the form takes note names and shows the key and velocity map before rendering",
                     ps.estimateText().contains("Samples at C3, C4, C5; every key C-1 to G9 plays") && ps.estimateText().contains("velocity 0-85, 86-127."));
                {   // layout: the estimate and the map fit their label at the window's default size (no squashing, no "...")
                    rc.setSize(980, 640);
                    rc.tabs().setCurrentTabIndex(4);
                    pump(50);
                    const auto& L = ps.estimateLabel();
                    const auto area = L.getBorderSize().subtractedFrom(L.getLocalBounds());
                    juce::AttributedString as(L.getText());
                    as.setFont(L.getFont());
                    juce::TextLayout tl;
                    tl.createLayout(as, float(area.getWidth()));
                    const int maxLines = std::max(1, int(float(area.getHeight()) / L.getFont().getHeight()));
                    std::printf("  info: estimate label %dx%d, text needs %d lines, label shows %d\n", area.getWidth(), area.getHeight(), tl.getNumLines(), maxLines);
                    TEST("estimate and key/velocity map fit their label at 980x640 (nothing squashed or cut)", tl.getNumLines() <= maxLines);
                    {   // the longest status line (a loop shortfall in a big render) fits the one-line status label
                        const auto& St = ps.statusLabel();
                        const auto sa = St.getBorderSize().subtractedFrom(St.getLocalBounds());
                        const juce::String longest = "Rendered 9999 samples; 9999 could not be looped. See the preview.";
                        const float w = juce::GlyphArrangement::getStringWidth(St.getFont(), longest);
                        std::printf("  info: status label %dx%d, loop-shortfall line needs %.0f px\n", sa.getWidth(), sa.getHeight(), w);
                        TEST("the loop-shortfall status line fits its label at 980x640", w <= float(sa.getWidth()) && sa.getHeight() >= int(St.getFont().getHeight()));
                    }
                    {   // the longest map: 24 layers and a highest note off the sampling step
                        ps.field("Velocities, softest first").setText("5,10,15,20,25,30,35,40,45,50,55,60,65,70,75,80,85,90,95,100,105,110,115,120");
                        ps.field("Highest note").setText("C#5");
                        pump(50);
                        juce::AttributedString worst(L.getText());
                        worst.setFont(L.getFont());
                        juce::TextLayout wl;
                        wl.createLayout(worst, float(area.getWidth()));
                        std::printf("  info: longest map (24 layers, off-step top): %d lines, label shows %d\n", wl.getNumLines(), maxLines);
                        TEST("the longest map (24 layers, off-step top note) still fits its label", L.getText().contains("(24 layers) 0-7") && wl.getNumLines() <= maxLines);
                        ps.field("Velocities, softest first").setText("60,110");
                        ps.field("Highest note").setText("c5");
                        pump(50);
                    }
                    if (const char* dir = std::getenv("AIARR_SNAPSHOT_DIR"); dir && *dir) {   // offscreen render for a later look; not a hands-on check
                        const auto img = ps.createComponentSnapshot(ps.getLocalBounds(), true, 2.0f);
                        juce::File out = juce::File(dir).getChildFile("sample-plugin-tab.png");
                        out.deleteFile();
                        juce::FileOutputStream os(out);
                        juce::PNGImageFormat().writeImageToStream(img, os);
                        std::printf("  info: offscreen snapshot written to %s\n", out.getFullPathName().toRawUTF8());
                    }
                }
                watch.last = std::chrono::steady_clock::now();   // measure the render only, not the checks above
                watch.startTimer(20);
                ps.startRender();
                waitIdle(120000);
                watch.stopTimer();
                const auto* in = ps.instrument();
                TEST("DLSMusicDevice rendered: 2 layers x 3 notes, previewed with the WAV engine",
                     ps.rendered() && in && in->layers.size() == 2 && in->samples.size() == 6 && ps.progress() == 1.0 &&
                     ps.previewText().contains("Layer 'DLS Piano Lo'") && ps.reportText().contains("Source: DLSMusicDevice"));
                std::printf("  info: longest UI stall while sampling: %.0f ms\n", watch.worstMs);
                TEST("UI stays responsive while the plugin renders (no stall over 500 ms)", watch.worstMs < 500);
                ps.generate(juce::File("/Volumes/AIARR-NO-SUCH/DLS Piano"));
                TEST("generate refuses a mounted volume", ps.statusText().contains("mounted volume"));
                fs::create_directories(root / "plug-out");
                ps.generate(juce::File((root / "plug-out").string()));
                TEST("generate refuses an existing folder", ps.statusText().contains("already exists"));
                const fs::path stagedPkg = ps.stagingFolder().getChildFile("pkg").getFullPathName().toStdString();
                fs::copy(stagedPkg, root / "staged-before", fs::copy_options::recursive);
                ps.generate(juce::File((root / "plug-out" / "DLS Piano").string()));
                waitIdle(10000);
                TEST("Generate leaves the rendered package (its source) byte-identical, and the copy equals it",
                     ai_arranger::media::diff(root / "staged-before", stagedPkg).same() &&
                     ai_arranger::media::diff(stagedPkg, root / "plug-out/DLS Piano").same());
                for (int i = 0; i < 200 && rc.loading(); ++i) pump(20);
                TEST("generate copies the package and opens it in Resource Graph",
                     fs::exists(root / "plug-out/DLS Piano/RESOURCES.tsv") && fs::exists(root / "plug-out/DLS Piano/REPORT.txt") &&
                     rc.tabs().getCurrentTabIndex() == 0 && ps.statusText().startsWith("Package written"));
                TEST("Sample Plugin Generate: the copy ran on a worker thread, not the message thread", ps.lastJob().writerThread != 0 &&
                     ps.lastJob().writerThread != jobs::thisThread());
                TEST("Sample Plugin Generate runs as an export job: report beside the package", fs::is_regular_file(root / "plug-out/DLS Piano.export.md"));
                ps.generate(ps.stagingFolder().getChildFile("pkg/copy"));
                waitIdle(10000);
                TEST("Sample Plugin Generate into the render's own staging folder is refused (D18)", ps.statusText().contains("overlaps the job's source") &&
                     !ps.stagingFolder().getChildFile("pkg/copy").exists() && !ps.stagingFolder().getChildFile("pkg/copy.INCOMPLETE").exists());
                {   // a copy that fails part way is never left under the package's name (only NAME.INCOMPLETE)
                    fs::path wav;
                    for (const auto& e : fs::directory_iterator(ps.stagingFolder().getChildFile("pkg/wav").getFullPathName().toStdString())) { wav = e.path(); break; }
                    fs::permissions(wav, fs::perms::none);
                    ps.generate(juce::File((root / "plug-out" / "DLS Piano bad").string()));
                    waitIdle(10000);
                    fs::permissions(wav, fs::perms::owner_read | fs::perms::owner_write);
                    TEST("a failed Generate copy stays NAME.INCOMPLETE, never a package under its name",
                         !wav.empty() && ps.statusText().contains("copy failed") && ps.statusText().contains("INCOMPLETE") &&
                         !fs::exists(root / "plug-out/DLS Piano bad") && fs::is_directory(root / "plug-out/DLS Piano bad.INCOMPLETE"));
                }
                {   // closing the window while Generate copies: the copy completes before staging is deleted
                    auto c = std::make_unique<app::PluginSamplerComponent>(nullptr);
                    form(*c, real, "DLSMusicDevice", "DLS Piano");
                    c->startRender();
                    for (int i = 0; i < 6000 && c->busy(); ++i) pump(20);
                    c->generate(juce::File((root / "plug-out" / "DLS Piano 2").string()));
                    c.reset();
                    auto count = [](const fs::path& d) { size_t n = 0; for (auto& e : fs::recursive_directory_iterator(d)) n += e.is_regular_file(); return n; };
                    TEST("closing the window during Generate leaves a complete package",
                         fs::exists(root / "plug-out/DLS Piano 2/RESOURCES.tsv") && count(root / "plug-out/DLS Piano 2") == count(root / "plug-out/DLS Piano"));
                }
                {   // a program the plugin does not have is refused instead of being passed to it unchecked
                    juce::ChildProcess cp;
                    const auto out = root / "noprog";
                    cp.start(juce::StringArray{real.getFullPathName(), "render", "--plugin", "DLSMusicDevice", "--name", "X", "--out",
                                               juce::String(out.string()), "--low", "60", "--high", "60", "--program", "9999"});
                    const auto text = cp.readAllProcessOutput();
                    cp.waitForProcessToFinish(10000);   // JUCE reports exit code 0 for a child it has not reaped yet
                    TEST("sampler refuses a program number the plugin does not have",
                         cp.getExitCode() == 1 && text.contains("program 9999 does not exist") && !fs::exists(out));
                }
                {   // a loop that cannot be found: refused before any render, as the form does
                    juce::ChildProcess cp;
                    const auto out = root / "noloop";
                    cp.start(juce::StringArray{real.getFullPathName(), "render", "--plugin", "DLSMusicDevice", "--name", "X", "--out",
                                               juce::String(out.string()), "--low", "60", "--high", "60", "--loop", "on", "--hold", "0.5"});
                    const auto text = cp.readAllProcessOutput();
                    cp.waitForProcessToFinish(10000);
                    TEST("sampler refuses --loop on with a hold too short to loop", cp.getExitCode() == 1 && text.contains("--loop on needs --hold 0.61") && !fs::exists(out));
                    ps.field("Hold (s)").setText("0.5");
                    pump(50);
                    TEST("the form refuses Loop with a hold too short to loop", ps.estimateText().startsWith("Not ready: a loop needs a hold of at least 0.61 s"));
                }
                ps.field("Hold (s)").setText("1.5");
                pump(50);
                TEST("editing the form after a render asks for a new render", ps.statusText().contains("Settings changed since the render"));
                // Memory soak (opt-in, not in CI): AIARR_SMOKE_SOAK=N repeats the real render N times.
                if (const char* n = std::getenv("AIARR_SMOKE_SOAK")) {
                    auto rss = [] { mach_task_basic_info i{}; mach_msg_type_number_t c = MACH_TASK_BASIC_INFO_COUNT;
                                    task_info(mach_task_self(), MACH_TASK_BASIC_INFO, (task_info_t)&i, &c); return double(i.resident_size) / 1e6; };
                    std::vector<double> m;
                    for (int k = 0; k < std::atoi(n); ++k) {
                        ps.startRender();
                        waitIdle(120000);
                        pump(200);
                        m.push_back(rss());
                        std::printf("  info: soak render %d: rendered %d, app RSS %.1f MB\n", k + 1, int(ps.rendered()), m.back());
                    }
                    TEST("soak: app memory does not grow across renders (last vs second, < 20 MB)",
                         m.size() < 3 || m.back() - m[1] < 20);
                }
            }
        }
        fs::remove_all(root);
    }

    // ── AI Music Studio window (E2): sidebar | content | inspector over the same tools; nothing written to a source ──
    phase("studio: setup + library workspace");
    {
        namespace fs = std::filesystem;
        using namespace ai_arranger;
        using D = app::StudioComponent::Domain;
        auto host = std::make_unique<app::LiveHostComponent>();
        TEST("studio: button present: Studio...", find<juce::Button>(*host, "Studio...") != nullptr);
        TEST("studio: the existing Sound Tools... window stays reachable", find<juce::Button>(*host, "Sound Tools...") != nullptr);
        host.reset();
        const fs::path root = fs::temp_directory_path() / ("aia-smoke-studio-" + std::to_string(::getpid()));
        fs::remove_all(root);
        bool hostShown = false;
        app::StudioComponent st([&] { hostShown = true; });
        pump(100);
        TEST("studio: spec default size 1440x900", st.getWidth() == 1440 && st.getHeight() == 900);
        auto waitIdle = [&](int ms) { for (int i = 0; i < ms / 20 && (st.busy() || st.resources().loading()); ++i) pump(20); };
        auto visibleIn = [](juce::Component* c, juce::Component* top) {
            for (; c && c != top; c = c->getParentComponent()) if (!c->isVisible()) return false;
            return c == top;
        };
        // Spec rule: every unavailable control on screen shows its reason inline (a visible label with the tooltip text).
        auto reasonsShown = [&]() {
            std::vector<juce::Component*> all, labels;
            std::function<void(juce::Component*)> walk = [&](juce::Component* c) {
                if (c == &st.resources()) return;   // the existing tabs keep their own conventions
                all.push_back(c);
                for (auto* ch : c->getChildren()) walk(ch);
            };
            walk(&st);
            for (auto* c : all) if (auto* l = dynamic_cast<juce::Label*>(c); l && visibleIn(l, &st) && l->getText().isNotEmpty()) labels.push_back(l);
            bool ok = true;
            for (auto* c : all)
                if (auto* b = dynamic_cast<juce::Button*>(c); b && !b->isEnabled() && visibleIn(b, &st)) {
                    const bool shown = b->getTooltip().isNotEmpty() && std::any_of(labels.begin(), labels.end(), [&](juce::Component* l) {
                        return static_cast<juce::Label*>(l)->getText() == b->getTooltip(); });
                    if (!shown) { std::printf("  info: no inline reason for '%s'\n", b->getButtonText().toRawUTF8()); ok = false; }
                }
            return ok;
        };
        for (const char* name : {"Library Workspace", "Sample Lab", "Style Studio", "Import / Export Center", "Validation & Reports", "Live Arranger"})
            TEST((juce::String("studio sidebar entry: ") + name).toRawUTF8(), find<juce::Button>(st.sidebar(), name) != nullptr);
        bool domainsOk = true, reasonsOk = true;
        for (const char* name : {"Library Workspace", "Sample Lab", "Style Studio", "Import / Export Center", "Validation & Reports"}) {
            click(st.sidebar(), name);
            pump(20);
            domainsOk &= juce::String(app::StudioComponent::domainName(st.domain())) == name && st.segment() == 0;
            for (int i = 0; i < st.segmentNames(st.domain()).size(); ++i) { st.showDomain(st.domain(), i); reasonsOk &= reasonsShown(); }
        }
        TEST("studio: each sidebar entry opens its domain", domainsOk);
        TEST("studio: every unavailable control in every domain view shows its reason inline", reasonsOk);
        click(st.sidebar(), "Live Arranger");
        TEST("studio: Live Arranger entry brings the live host forward", hostShown);
        st.keyPressed(juce::KeyPress('2', juce::ModifierKeys::commandModifier, 0));
        TEST("studio: Cmd-2 jumps to the second sidebar domain", st.domain() == D::SampleLab);

        // Library Workspace: the existing pages are segments of the shared Sounds & Resources view
        TEST("studio: Library segments wrap Resource Graph, KST Library, Memory Check",
             st.segmentNames(D::Library).joinIntoString("|") == "Sources|Resource Graph|KST Library|Memory Check|Library Manager");
        st.showDomain(D::Library, 2);
        TEST("studio: KST Library segment shows the existing tab", st.resources().isVisible() && st.resources().tabs().getCurrentTabIndex() == 1);
        st.showDomain(D::SampleLab, 1);
        TEST("studio: Sample Lab > Sample Plugin shows the existing tab", st.resources().isVisible() && st.resources().tabs().getCurrentTabIndex() == 4);
        st.showDomain(D::SampleLab, 3);
        juce::Button* writerSeg = nullptr;
        std::function<void(juce::Component&)> deep = [&](juce::Component& c) {
            for (auto* ch : c.getChildren()) {
                if (auto* b = dynamic_cast<juce::Button*>(ch); b && b->getButtonText() == "KMP / KSF Writer") writerSeg = b;
                deep(*ch);
            }
        };
        deep(st);
        TEST("studio: Sample Lab segments add KMP / KSF Writer and Tools",
             st.segmentNames(D::SampleLab).joinIntoString("|") == "Convert Sound|Sample Plugin|Quality Report|KMP / KSF Writer|Tools");
        auto* kmpBtn = st.currentPage() ? find<juce::Button>(*st.currentPage(), "Write KMP/KSF folder (EXPERIMENTAL, L1)...") : nullptr;
        TEST("studio: the KMP/KSF writer segment is enabled (E1 wired in)", st.segment() == 3 && writerSeg && writerSeg->isEnabled());
        TEST("studio: Write KMP/KSF folder waits for a previewed Sound and says so", kmpBtn && !kmpBtn->isEnabled() &&
             kmpBtn->getTooltip().startsWith("Needs: a previewed Sound"));
        st.resources().tabs().setCurrentTabIndex(0);   // what Convert Sound does when a package is written
        pump(60);                                      // the tab bar announces the change asynchronously
        TEST("studio: a Resource Graph hand-off moves the studio to Library > Resource Graph", st.domain() == D::Library && st.segment() == 1);
        st.showDomain(D::Library, 2);                  // our own tab switch, announced later, must not move the studio
        st.showDomain(D::StyleStudio);
        pump(60);
        TEST("studio: a stale tab announcement of its own switch is ignored", st.domain() == D::StyleStudio);
        st.showDomain(D::SampleLab, 2);
        TEST("studio: Quality Report says what to do when nothing is built", st.qualityText().startsWith("Nothing built yet"));

        // Sources: recognition + read-only library view; nothing in the source changes
        auto put = [](const fs::path& p, const std::string& b) { fs::create_directories(p.parent_path()); std::ofstream(p, std::ios::binary) << b; };
        put(root / "Mine.KST/STYLE/USER01/Ballad.STG", "s");
        put(root / "Mine.KST/PAD/USER01/Hit.PDC", "pp");
        const auto stamp = fs::last_write_time(root / "Mine.KST/STYLE/USER01/Ballad.STG");
        st.showDomain(D::Library, 0);
        st.openSource(juce::File((root / "Mine.KST").string()));
        TEST("studio: a source is read off the message thread", st.busy());
        waitIdle(5000);
        TEST("studio: KST folder recognised by layout, content not claimed, zero rows visible",
             st.libraryText().contains("Pa5X user data (folder layout)") && st.libraryText().contains(juce::String::fromUTF8("content \xE2\x97\x87")) &&
             st.libraryText().contains("Keyboard Sets     none in this source") && st.libraryText().contains("STYLE/USER01: 1"));
        TEST("studio: the inspector shows the open source as read-only", st.inspectorText().contains("Mine.KST") && st.inspectorText().contains("Read-only source"));
        TEST("studio: the source is unchanged", fs::last_write_time(root / "Mine.KST/STYLE/USER01/Ballad.STG") == stamp);
        auto* toLab = find<juce::Button>(st.page(D::Library), "Send to Sample Lab");
        TEST("studio: Send to Sample Lab unavailable for a KST, with its reason", toLab && !toLab->isEnabled() && toLab->getTooltip().startsWith("Needs:"));
        auto* paInspect = find<juce::Button>(st.page(D::Library), "Inspect Pa-native (read-only)");
        TEST("studio: Pa-native inspect unavailable for a Pa5X KST (container UNKNOWN), says why", paInspect && !paInspect->isEnabled() &&
             paInspect->getTooltip().contains("UNKNOWN"));
        {   // E5: a SET without a .SET suffix is recognised by its Pa700 markers; its Pa-native items are listed read-only
            put(root / "Pa700copy/GLOBAL/LIMITER.AUD", "x");
            put(root / "Pa700copy/SOUND/USERDK01.PCG", std::string("\x01\x00\x01\x14\x00\x00", 6));   // magic only: invalid
            const auto setStamp = fs::last_write_time(root / "Pa700copy/SOUND/USERDK01.PCG");
            st.openSource(juce::File((root / "Pa700copy").string()));
            waitIdle(5000);
            TEST("studio: SET recognised by its Pa700 layout", st.libraryText().contains("Pa-family SET") && st.libraryText().contains("Pa700"));
            TEST("studio: Inspect Pa-native available for a SET", paInspect && paInspect->isEnabled());
            st.inspectPaNative();
            TEST("studio: Pa-native inspect runs off the message thread", st.busy());
            waitIdle(5000);
            TEST("studio: Pa-native inspect: READ-ONLY, every file listed, invalid container flagged", st.libraryText().contains("READ-ONLY, EXPERIMENTAL") &&
                 st.libraryText().contains("Files: 2") && st.libraryText().contains("INVALID Pa-native container") &&
                 st.libraryText().contains("no Pa-native wrapper"));
            TEST("studio: the SET source is unchanged", fs::last_write_time(root / "Pa700copy/SOUND/USERDK01.PCG") == setStamp);
        }
        {   // #44: every converted report pane keeps an accessibility title (VoiceOver reads the editor's title)
            std::set<juce::String> titles;
            std::function<void(juce::Component&)> walk = [&](juce::Component& c) {
                if (auto* ed = dynamic_cast<juce::CodeEditorComponent*>(&c)) titles.insert(ed->getTitle());
                for (auto* k : c.getChildren()) walk(*k);
            };
            walk(st);
            const std::set<juce::String> expected{"Source", "Export jobs", "Opened job report", "Quality report", "KMP writer report",
                                                  "Sample Lab report", "Style report", "Report", "Library report", "KST tools report"};
            bool all = true;
            for (const auto& t : expected) all &= titles.count(t) == 1;
            TEST("studio: all ten converted report panes carry their accessibility title", all);
        }
        phase("studio: library manager");
        {   // E7 Library Manager: two read-only libraries, search, compare, duplicates, an EXPORT-ONLY plan
            using A = app::LibraryManagerComponent::Action;
            using V = app::LibraryManagerComponent::View;
            auto& lm = st.manager();
            lm.setPlanStoreDir(juce::File((root / "plan-store").string()));   // row 56: never the user's own application data
            auto waitLm = [&](int ms) { for (int i = 0; i < ms / 20 && (lm.busy() || lm.computing()); ++i) pump(20); };
            st.showDomain(D::Library, 4);
            TEST("library manager: a Library segment, shown", st.currentPage() == &lm && lm.isVisible());
            TEST("library manager: Compare and Copy say what they need", lm.unavailable(A::Compare) == "Needs: a library open on both sides" &&
                 lm.unavailable(A::Copy) == "Needs: an item selected in a list" && lm.unavailable(A::Export).startsWith("Needs: a plan step") &&
                 lm.unavailable(A::Compat) == "Needs: an item selected in a list");
            TEST("library history: Undo and Where Used say what they need", lm.unavailable(A::Undo) == "Needs: a plan edit to undo" &&
                 lm.unavailable(A::WhereUsed) == "Needs: an item selected in a list");
            TEST("library manager: unavailable actions show their reason inline", reasonsShown());
            {   // D34 F3: Compatibility's own reason is laid out next to it (Where Used's identical text sits in another row)
                auto* kcb = find<juce::Button>(lm, "Compatibility");
                bool shown = false;
                std::function<void(juce::Component*)> walkLm = [&](juce::Component* c) {
                    if (auto* l = dynamic_cast<juce::Label*>(c); l && kcb && visibleIn(l, &st) && l->getText() == "Needs: an item selected in a list" &&
                        l->getWidth() > 0 && l->getParentComponent() == kcb->getParentComponent() && l->getY() >= kcb->getBottom() && l->getY() < kcb->getBottom() + 34)
                        shown = true;
                    for (auto* ch : c->getChildren()) walkLm(ch);
                };
                walkLm(&lm);
                TEST("D34 F3 library manager: Compatibility's unavailable reason is shown beside it", kcb && !kcb->isEnabled() && shown);
            }
            put(root / "Other.KST/STYLE/USER01/Ballad.STG", "s");       // same bytes as Mine.KST's
            put(root / "Other.KST/STYLE/USER02/Ballad.STG", "other");   // same name, other bank
            put(root / "Other.KST/PAD/USER09/Kick.PDC", "k");
            lm.openLibrary('A', juce::File((root / "Mine.KST").string()));
            TEST("library manager: a library is read off the message thread", lm.busy());
            waitLm(5000);
            lm.openLibrary('B', juce::File((root / "Other.KST").string()));
            waitLm(5000);
            TEST("library manager: both headers read-only with format and item count", lm.headerText('A').contains("Pa5X KST") &&
                 lm.headerText('A').contains("2 items") && lm.headerText('B').contains("3 items") && lm.headerText('B').contains("Read-only source"));
            TEST("library manager: details show sizes, sample disk size (not RAM) and banks", lm.reportText().contains("not keyboard sample RAM") &&
                 lm.reportText().contains("STYLE/USER02  Style"));
            lm.search().setText("ball", true);
            pump(60);   // TextEditor announces a change asynchronously
            TEST("library manager: the search box filters both panes", lm.paneText('A') == "Style        STYLE/USER01  Ballad" &&
                 lm.paneText('B').contains("STYLE/USER02  Ballad") && !lm.paneText('B').contains("Kick"));
            lm.search().setText("", true);
            pump(60);
            lm.showView(V::Compare);
            waitLm(5000);
            TEST("library manager: compare view (file level)", lm.reportText().contains("same 1, different 0, only in A 1, only in B 2") &&
                 lm.reportText().contains("only in A   PAD/USER01/Hit.PDC"));
            lm.showView(V::Duplicates);
            waitLm(5000);
            const auto requests = lm.reportRequests();
            lm.value().setText("unrelated", true);
            pump(60);   // the edit is announced asynchronously and reaches refresh()
            TEST("library manager: a value-field edit does not restart the Duplicates report (Codex re-check)",
                 lm.reportRequests() == requests && !lm.computing());
            lm.value().setText("", true);
            pump(60);
            TEST("library manager: duplicates view: names flagged as name-only", lm.reportText().contains("NAME ONLY") &&
                 lm.reportText().contains("Style \"Ballad\": STYLE/USER01 STYLE/USER02"));
            {   // D34 F1: a real mouse click on a row that is still selected makes its pane active again
                std::vector<juce::ListBox*> lists;
                std::function<void(juce::Component*)> walkLb = [&](juce::Component* c) {
                    if (auto* l = dynamic_cast<juce::ListBox*>(c)) lists.push_back(l);
                    for (auto* ch : c->getChildren()) walkLb(ch);
                };
                walkLb(&lm);
                auto listOf = [&](int rows) -> juce::ListBox* { for (auto* l : lists) if (l->getListBoxModel() && l->getListBoxModel()->getNumRows() == rows) return l; return nullptr; };
                auto* la = listOf(2);   // Mine.KST
                auto* lb = listOf(3);   // Other.KST
                auto clickRow = [&](juce::ListBox* l, int row) {
                    juce::Component* c = nullptr;   // JUCE's own row component (it receives the mouse events of a real click)
                    std::function<void(juce::Component*)> findRow = [&](juce::Component* x) {
                        for (auto* ch : x->getChildren()) { if (!c && l->getRowNumberOfComponent(ch) == row) c = ch; findRow(ch); }
                    };
                    if (l) findRow(l);
                    if (!c) { std::fprintf(stderr, "  FAIL: no row component %d\n", row); ++failures; return; }
                    const auto now = juce::Time::getCurrentTime();
                    const juce::MouseEvent e(juce::Desktop::getInstance().getMainMouseSource(), {4.0f, 4.0f}, {}, juce::MouseInputSource::defaultPressure,
                                             0.0f, 0.0f, 0.0f, 0.0f, c, c, now, {4.0f, 4.0f}, now, 1, false);
                    c->mouseDown(e);
                    c->mouseUp(e);
                    pump(60);
                };
                clickRow(la, 1);   // Ballad in A
                waitLm(5000);
                const bool a1 = lm.reportText().contains("Library A: Ballad");
                lm.selectRow('A', 0);   // D34 F2: the old item's report is not shown while the new one is computed
                const bool cleared = !lm.reportText().contains("Ballad");
                waitLm(5000);
                TEST("D34 F2 library manager: after a new selection the previous item's report is not shown before delivery", a1 && cleared &&
                     lm.reportText().contains("Library A: Hit"));
                clickRow(la, 1);
                waitLm(5000);
                clickRow(lb, 1);   // Ballad (STYLE/USER01) in B
                waitLm(5000);
                const bool b1 = lm.reportText().contains("Library B: Ballad");
                clickRow(la, 1);   // A's row is still selected: no selectedRowsChanged, only the click
                waitLm(5000);
                TEST("D34 F1 library manager: clicking A's still-selected row makes A active again (report from A)", la && lb && b1 &&
                     lm.reportText().contains("Library A: Ballad") && !lm.reportText().contains("Library B:"));
                lb->deselectAllRows();   // back to the state the next tests expect: nothing selected in B, A active on Ballad
                clickRow(la, 1);
                waitLm(5000);
            }
            lm.selectRow('A', 1);   // Ballad (rows sorted by bank: PAD/USER01 Hit, STYLE/USER01 Ballad)
            waitLm(5000);
            TEST("library manager: selecting an item shows its details and evidenced dependencies only", lm.reportText().contains("Library A: Ballad") &&
                 lm.reportText().contains("UNKNOWN") && lm.unavailable(A::Copy).isEmpty());
            TEST("library manager: Rename needs a name and says so", lm.unavailable(A::Rename) == "Needs: the new name in the value field");
            lm.addStep(A::Copy);
            TEST("library manager: the plan is evaluated off the message thread (Codex C5)", lm.computing() && !lm.reportText().contains("1. copy"));
            waitLm(5000);
            TEST("library manager: Copy is staged in the plan view, nothing written", lm.plan().size() == 1 && lm.reportText().contains("READY TO EXPORT") &&
                 lm.reportText().contains("same bytes: nothing to do") && lm.reportText().contains("EXPORT-ONLY"));
            TEST("D34 F1 library manager: the Copy staged after re-clicking A's row starts from A", lm.plan().size() == 1 && lm.plan()[0].side == 'A');
            {   // row 56: the staged plan survives reopening the same libraries (a restart), and is read back exactly
                const auto staged = lm.plan();
                lm.openLibrary('A', juce::File((root / "Mine.KST").string()));
                waitLm(5000);
                TEST("row 56 library manager: the saved plan is restored and says so", lm.plan().size() == 1 && lm.plan()[0].op == staged[0].op &&
                     lm.plan()[0].item == staged[0].item && lm.plan()[0].bank == staged[0].bank && lm.progressText().startsWith("Restored 1 staged step"));
                lm.selectRow('A', 0);
                waitLm(5000);
            }
            lm.selectRow('A', 0);   // Hit.PDC into B's selected bank: none selected there, so the same bank id
            lm.value().setText("STYLE/USER01", true);
            lm.addStep(A::SwapBanks);
            waitLm(5000);
            TEST("library manager: a conflicting step is shown as a conflict", lm.plan().size() == 2 && lm.reportText().contains("CONFLICT") &&
                 lm.reportText().contains("BLOCKED"));
            for (const auto& lib : {"Mine.KST", "Other.KST"}) {   // D18 through the job: both libraries are the plan job's sources
                lm.exportPlan(juce::File((root / lib / "plans/p").string()));
                waitLm(5000);
                TEST((std::string("library manager: plan export into a folder inside library ") + (lib[0] == 'M' ? "A" : "B") + " is refused").c_str(),
                     lm.reportText().contains("Plan NOT written") && lm.reportText().contains("overlaps the job's source") && !fs::exists(root / lib / "plans"));
            }
            lm.exportPlan(juce::File("/Volumes/AIA-NO-SUCH-STICK/plan"));
            waitLm(5000);
            TEST("library manager: export onto a mounted volume refused", lm.reportText().contains("Plan NOT written") && lm.reportText().contains("mounted volume"));
            lm.exportPlan(juce::File((root / "My Plan").string()));
            const bool busyAfterExport = lm.busy();   // read before the message loop runs again
            TEST("library manager: export runs off the message thread", busyAfterExport);
            waitLm(5000);
            {
                const auto all = st.jobList();
                const auto pj = all.empty() ? jobs::JobState{} : all.back();
                std::printf("  info: plan export job #%llu: writer thread %zx, message thread %zx, busy right after exportPlan %d, landed after the loop ran\n",
                            (unsigned long long)pj.id, pj.writerThread, jobs::thisThread(), int(busyAfterExport));
                TEST("library manager: the plan was written on a worker thread (thread id), never the message thread",
                     pj.type == "Library plan (EXPORT-ONLY)" && pj.writerThread != 0 && pj.writerThread != jobs::thisThread());
            }
            TEST("library manager: plan folder written at L1 only, EXPORT-ONLY", fs::is_regular_file(root / "My Plan/plan.json") &&
                 fs::is_regular_file(root / "My Plan/PACKAGE.sha256") && lm.reportText().contains(juce::String::fromUTF8("\xE2\x97\x86 L1  \xE2\x97\x87 L2  \xE2\x97\x87 L3")) &&
                 lm.reportText().contains("EXPORT-ONLY"));
            {
                const auto all = st.jobList();
                TEST("library manager: the plan export ran as an export job (E6 queue, report beside it)",
                     std::any_of(all.begin(), all.end(), [&](const jobs::JobState& j) {
                         return j.type == "Library plan (EXPORT-ONLY)" && j.phase == jobs::Phase::Done && j.dest == (root / "My Plan").string(); }) &&
                     fs::is_regular_file(root / "My Plan.export.md") && !fs::exists(root / "My Plan.INCOMPLETE"));
            }
            lm.exportPlan(juce::File((root / "My Plan").string()));
            waitLm(5000);
            TEST("library manager: an existing plan folder is never overwritten", lm.reportText().contains("already exists"));
            TEST("library manager: the libraries are unchanged", fs::last_write_time(root / "Mine.KST/STYLE/USER01/Ballad.STG") == stamp);
            TEST("library manager: reasons still inline with libraries open", reasonsShown());
            // E8: the validator view, and a plan executed at file level into a NEW library (a copy of the target)
            lm.showView(V::Plan);
            waitLm(5000);
            TEST("library manager E8: a blocked plan says why Execute is refused", lm.reportText().contains("Execute Plan: refused: the plan has 1 conflict(s)"));
            TEST("library manager E8: Reveal needs an executed plan", lm.unavailable(A::Reveal) == "Needs: an executed plan");
            lm.clearPlan();
            TEST("library history: Clear Plan is undoable", lm.plan().empty() && lm.unavailable(A::Undo).isEmpty() &&
                 lm.unavailable(A::Redo) == "Needs: an undone plan edit");
            lm.undo();
            waitLm(5000);
            TEST("library history: Undo restores the cleared steps; history and per-step effects shown", lm.plan().size() == 2 &&
                 lm.reportText().contains("(next: clear 2 step(s))") && lm.reportText().contains("effect    no file change") &&
                 lm.reportText().contains("effect    none: blocked by its conflicts"));
            lm.undo();
            waitLm(5000);
            TEST("library history: multi-step undo", lm.plan().size() == 1 && lm.plan()[0].op == library::Op::Copy && lm.reportText().contains("2 to redo"));
            {   // BL-A7: on the Library Manager page Cmd-Z / Shift-Cmd-Z step the plan history (staged edits only, nothing on disk)
                const juce::KeyPress cmdZ('z', juce::ModifierKeys::commandModifier, 0),
                    cmdShiftZ('z', juce::ModifierKeys::commandModifier | juce::ModifierKeys::shiftModifier, 0);
                st.showDomain(D::Library, 4);
                const bool redone = st.keyPressed(cmdShiftZ);
                waitLm(5000);
                TEST("BL-A7 library manager: Shift-Cmd-Z redoes a plan edit", redone && lm.plan().size() == 2);
                const bool undone = st.keyPressed(cmdZ);
                waitLm(5000);
                TEST("BL-A7 library manager: Cmd-Z undoes it", undone && lm.plan().size() == 1 && lm.reportText().contains("2 to redo"));
                st.showDomain(D::Library, 0);
                TEST("BL-A7 library manager: Cmd-Z on another page leaves the plan alone", !st.keyPressed(cmdZ) && lm.plan().size() == 1);
            }
            lm.redo();
            lm.redo();
            waitLm(5000);
            TEST("library history: redo re-applies both edits, sources untouched", lm.plan().empty() && !lm.history().canRedo() &&
                 fs::last_write_time(root / "Mine.KST/STYLE/USER01/Ballad.STG") == stamp);
            lm.selectRow('A', 1);   // Ballad
            lm.showView(V::WhereUsed);
            waitLm(5000);
            TEST("where used: a Style's referrers are not modelled: UNKNOWN, none inferred", lm.reportText().contains("Where used: Style \"Ballad\"") &&
                 lm.reportText().contains("references UNKNOWN") && lm.reportText().contains("Known references: none") &&
                 lm.reportText().contains("what refers to a Style is not modelled"));
            lm.selectRow('A', 0);   // Hit.PDC
            waitLm(5000);
            TEST("where used follows the selection", lm.reportText().contains("Where used: Pad \"Hit\""));
            lm.showView(V::Validation);
            waitLm(5000);
            TEST("library manager E8: Validation view runs the structural validator on both sides", lm.reportText().contains("Library A: Structural validation") &&
                 lm.reportText().contains("Rule table: Pa5X KST") && lm.reportText().contains("not verified on a keyboard"));
            // P0 Keyboard Compatibility card: the selected item, per target keyboard, sourced rule tables only (C15, C16)
            lm.selectRow('A', 1);   // Ballad
            lm.showView(V::Compat);
            waitLm(5000);
            TEST("library manager: Compatibility card per keyboard, Pa5X first, every line sourced, never verified",
                 lm.reportText().contains("Keyboard Compatibility card") && lm.reportText().contains("STYLE/USER01/Ballad.STG") &&
                 lm.reportText().indexOf("hardware: not verified on a Pa5X") < lm.reportText().indexOf("hardware: not verified on a Pa4X family keyboard") &&
                 lm.reportText().contains("DOCUMENTED = a documented rule, applied by software") &&
                 lm.reportText().contains("DOCUMENTED  R-04  STYLE/.STG") && lm.reportText().contains("[MAN5 p.721") &&
                 lm.reportText().contains("L3  measured on hardware: not measured"));
            lm.selectRow('A', 0);   // Hit: the card follows the selection
            waitLm(5000);
            TEST("library manager: the Compatibility card follows the selection", lm.reportText().contains("PAD/USER01/Hit.PDC") && !lm.reportText().contains("Ballad") &&
                 lm.reportText().contains("Keyboard Compatibility card"));
            {   // integ/p1-studio-plus merge #55 + #57: both selection-following views and every new button run their own handler
                click(lm, "Where Used");
                waitLm(5000);
                const bool wu = lm.reportText().contains("Where used: Pad \"Hit\"") && !lm.reportText().contains("Keyboard Compatibility card");
                lm.selectRow('A', 1);   // Ballad
                waitLm(5000);
                TEST("merge #55+#57: the Where Used button shows Where Used; it stays and follows a new selection",
                     wu && lm.reportText().contains("Where used: Style \"Ballad\"") && !lm.reportText().contains("Keyboard Compatibility card"));
                click(lm, "Compatibility");
                waitLm(5000);
                const bool kc = lm.reportText().contains("Keyboard Compatibility card") && lm.reportText().contains("STYLE/USER01/Ballad.STG") &&
                                !lm.reportText().contains("Where used:");
                lm.selectRow('A', 0);   // Hit
                waitLm(5000);
                TEST("merge #55+#57: the Compatibility button shows the card; it stays and follows a new selection",
                     kc && lm.reportText().contains("PAD/USER01/Hit.PDC") && !lm.reportText().contains("Ballad") && !lm.reportText().contains("Where used:") &&
                     lm.reportText().contains("Keyboard Compatibility card"));
                const auto before = lm.plan().size();   // empty: the cleared plan, redone above
                click(lm, "Undo Step");
                waitLm(5000);
                const bool undone = lm.plan().size() == 2 && lm.history().canRedo();
                click(lm, "Redo Step");
                waitLm(5000);
                TEST("merge #55+#57: the Undo Step / Redo Step buttons undo and redo the plan edit (no other action)",
                     before == 0 && undone && lm.plan().empty() && !lm.history().canRedo());
            }
            lm.showView(V::Details);
            const auto bytesOf = [](const fs::path& d) {
                std::map<std::string, std::string> m;
                for (const auto& e : fs::recursive_directory_iterator(d))
                    if (e.is_regular_file()) { std::ifstream f(e.path(), std::ios::binary); m[e.path().string()] = std::string(std::istreambuf_iterator<char>(f), {}); }
                return m;
            };
            const auto mineBefore = bytesOf(root / "Mine.KST"), otherBefore = bytesOf(root / "Other.KST");
            lm.selectRow('A', 0);   // Hit.PDC: B has no PAD/USER01, so the copy makes that bank in B's copy
            lm.addStep(A::Copy);
            lm.selectRow('B', 0);   // Kick.PDC: a rename staged, then undone; Execute must not run it (#55)
            lm.value().setText("Kick2", true);
            lm.addStep(A::Rename);
            lm.value().setText("", true);
            TEST("library history #55: the rename is staged, then undone before Execute", lm.plan().size() == 2 && (lm.undo(), lm.plan().size() == 1));
            waitLm(5000);
            TEST("library manager E8: a conflict-free plan is ready to execute", lm.plan().size() == 1 && lm.reportText().contains("Execute Plan: ready") &&
                 lm.unavailable(A::Execute).isEmpty());
            fs::create_directories(root / "exec");
            lm.executePlan(juce::File((root / "exec").string()));
            TEST("library manager E8: execution queued as an export job, progress shown", lm.busy() && lm.progressText().contains("export job #"));
            waitLm(10000);
            const fs::path outLib = lm.lastOutput().getFullPathName().toStdString();
            TEST("library manager E8: a NEW library named after the target, with the copied file",
                 outLib.parent_path() == root / "exec" && outLib.filename().string().rfind("Other edited ", 0) == 0 && outLib.extension() == ".KST" &&
                 fs::is_regular_file(outLib / "PAD/USER01/Hit.PDC") && fs::is_regular_file(outLib / "PAD/USER09/Kick.PDC") &&
                 fs::is_regular_file(outLib.string() + ".manifest.sha256") && fs::is_regular_file(outLib.string() + ".export.md"));
            TEST("library manager E8: result shown with its label and checks; Reveal available",
                 lm.reportText().contains("Plan executed into a NEW library") && lm.reportText().contains("file-level operation; not verified on a keyboard") &&
                 lm.reportText().contains("PASS  plan re-check") && lm.progressText().startsWith("Executed: ") && lm.unavailable(A::Reveal).isEmpty());
            TEST("library history #55: the executed library is the plan shown after the undo (the undone rename is not in it)",
                 !fs::exists(outLib / "PAD/USER09/Kick2.PDC") && lm.reportText().contains("1. copy A:PAD/USER01") && !lm.reportText().contains("2. rename"));
            TEST("library manager E8: both sources byte-identical after the execution", bytesOf(root / "Mine.KST") == mineBefore &&
                 bytesOf(root / "Other.KST") == otherBefore);
            lm.clearPlan();
            {   // D54 B1: Convert SET to KST (resources only), an export job; the CONVERSION report is shown
                TEST("set->kst: the action needs a SET on the active side", lm.unavailable(A::ConvertSet) == "Needs: a SET open on the active side" &&
                     find<juce::Button>(lm, "Convert SET to KST (resources only)...") != nullptr);
                const fs::path set = root / "Demo.SET";
                put(set / "PCM/RAM01.PCM", build({{0x12020010, 6, 1, 0, "Sample", std::string(16, '\x11')}}, 1));
                put(set / "SOUND/USER01.PCG", build({{0x10000038, 4, 9, 0, "Piano", "OC31sound"}}, 1));
                put(set / "STYLE/USER01.STY", build({{0x08000030, 1, 0, 0, "Style", "OC31style"}}, 1));
                put(set / "GLOBAL/GLOBAL.GBL", "g");
                const auto setBefore = bytesOf(set);
                lm.openLibrary('A', juce::File(set.string()));
                waitLm(5000);
                lm.selectRow('A', 0);
                TEST("set->kst: available with a SET open", lm.headerText('A').contains("Pa-family SET") && lm.unavailable(A::ConvertSet).isEmpty());
                fs::create_directories(root / "conv");
                lm.convertSet(juce::File((root / "conv").string()));
                TEST("set->kst: queued as an export job", lm.busy() && lm.reportText().contains("export job #"));
                waitLm(10000);
                const fs::path kst = root / "conv/Demo.KST";
                TEST("set->kst: a NEW Demo.KST with the carried files byte-identical at lower-cased paths, nothing for the Style",
                     slurp(kst / "PCM/ram01.pcm") == slurp(set / "PCM/RAM01.PCM") && slurp(kst / "SOUND/user01.pcg") == slurp(set / "SOUND/USER01.PCG") &&
                     !fs::exists(kst / "STYLE") && !fs::exists(kst / "GLOBAL") && fs::is_regular_file(kst.string() + ".export.md"));
                TEST("set->kst: the report lists blocked and dropped members with the label",
                     lm.reportText().contains("KST written (resources only)") && lm.reportText().contains("BLOCKED  STYLE/USER01.STY") &&
                     lm.reportText().contains("DROPPED  GLOBAL/GLOBAL.GBL") && lm.reportText().contains("NOT VERIFIED ON A PA5X"));
                lm.convertSet(juce::File((root / "conv").string()));
                waitLm(10000);
                TEST("set->kst: a second conversion to the same path is refused", lm.reportText().contains("KST NOT written") && lm.reportText().contains("already exists"));
                TEST("set->kst: the SET is byte-identical after the conversion", bytesOf(set) == setBefore);
            }
        }
        phase("studio: reports viewer");
        {   // Validation & Reports > Reports (P1, C17/C18): read-only viewer, reads off the message thread, HTML + CSV as an export job
            namespace rp = jobs::report;
            st.showDomain(D::Validation, 1);
            TEST("reports: Validation & Reports has a Reports segment", st.segmentNames(D::Validation).joinIntoString("|") == "Checks|Reports" && st.segment() == 1);
            TEST("reports: export needs an open report and says so", st.reportUnavailable().startsWith("Needs: a report open") && reasonsShown());
            st.openReport(app::StudioComponent::ReportSource::Inventory, juce::File((root / "Mine.KST").string()));
            TEST("reports: the inventory is read off the message thread (busy, not shown yet)", st.busy() && !st.reportViewText().contains("Library inventory"));
            waitIdle(5000);
            TEST("reports: inventory shown from the Library struct", st.reportViewText().contains("Library inventory: Mine.KST") &&
                 st.reportViewText().contains("Ballad") && st.reportViewText().contains("Not verified on a Pa5X") && st.reportStatus().startsWith("Showing (read-only)"));
            const auto out = root / "Inventory Report";
            const auto id = st.exportReport(juce::File(out.string()));
            const bool busyAfter = st.busy();
            waitIdle(10000);
            const auto all = st.jobList();
            const auto job = std::find_if(all.begin(), all.end(), [&](const jobs::JobState& j) { return j.id == id; });
            TEST("reports: export runs as an export job on a worker thread", id != 0 && busyAfter && job != all.end() && job->type == "Report (HTML + CSV)" &&
                 job->phase == jobs::Phase::Done && job->writerThread != 0 && job->writerThread != jobs::thisThread());
            std::vector<std::vector<std::string>> rows;
            TEST("reports: report.html + CSVs published with PACKAGE.sha256 and the job report, nothing staged left",
                 fs::is_regular_file(out / "report.html") && fs::is_regular_file(out / "banks.csv") && fs::is_regular_file(out / "PACKAGE.sha256") &&
                 fs::is_regular_file(root / "Inventory Report.export.json") && !fs::exists(root / "Inventory Report.INCOMPLETE"));
            TEST("reports: the written HTML is self-contained and items.csv parses", rp::htmlRefusal(slurp(out / "report.html")).empty() &&
                 rp::parseCsv(slurp(out / "items.csv"), &rows).empty() && rows.size() == 3 && rows[0][3] == "name");
            TEST("reports: status shows the published folder at L1 only", st.reportStatus().startsWith("Exported: ") &&
                 st.reportStatus().contains(juce::String::fromUTF8("\xE2\x97\x86 L1  \xE2\x97\x87 L2  \xE2\x97\x87 L3")));
            st.exportReport(juce::File((root / "Mine.KST/reports").string()));
            waitIdle(5000);
            TEST("reports: an export inside the library it reports on is refused (D18)", st.reportStatus().startsWith("Report NOT written") &&
                 st.reportStatus().contains("overlaps") && !fs::exists(root / "Mine.KST/reports") && !fs::exists(root / "Mine.KST/reports.INCOMPLETE"));
            st.openReport(app::StudioComponent::ReportSource::Validation, juce::File((root / "Mine.KST").string()));
            waitIdle(5000);
            TEST("reports: validation findings shown with their sources", st.reportViewText().contains("Structural validation: Mine.KST") &&
                 st.reportViewText().contains("== Findings ("));
            st.openReport(app::StudioComponent::ReportSource::JsonFile, juce::File((root / "My Plan/plan.json").string()));
            waitIdle(5000);
            TEST("reports: plan.json shown as the plan's steps", st.reportViewText().contains("Library Manager plan (EXPORT-ONLY)") &&
                 st.reportViewText().contains("== Steps (2) ==") && st.reportViewText().contains("1 | copy | A |") &&
                 st.reportViewText().contains("2 | bank-swap |"));
            st.openReport(app::StudioComponent::ReportSource::JsonFile, juce::File((root / "Inventory Report.export.json").string()));
            waitIdle(5000);
            TEST("reports: NAME.export.json shown as an export report", st.reportViewText().contains("Export report: Report (HTML + CSV)") &&
                 st.reportViewText().contains("Verification L1: passed"));
            {   // Codex r1 #1: a hostile many-keys report, superseded at once by a plan: the plan is shown, nothing stays busy
                std::string many = "{";
                for (int i = 0; i < 500000; ++i) many += (i ? ",\"" : "\"") + std::to_string(i) + "\":0";
                put(root / "many.export.json", many + "}");
                st.openReport(app::StudioComponent::ReportSource::JsonFile, juce::File((root / "many.export.json").string()));
                st.openReport(app::StudioComponent::ReportSource::JsonFile, juce::File((root / "My Plan/plan.json").string()));
                waitIdle(10000);
                TEST("reports r1#1: a superseded hostile read does not hold the viewer; the newest report is shown", !st.busy() &&
                     st.reportViewText().contains("Library Manager plan (EXPORT-ONLY)") && st.reportUnavailable().isEmpty());
            }
            {   // Codex r2 #1: 4 MB of scalar plan steps is refused with the reason, nothing built, the viewer free again
                std::string j = "{\"format\":\"aiarranger-library-plan\",\"steps\":[0";
                for (int i = 1; i < 1999997; ++i) j += ",0";
                put(root / "scalar.plan.json", j + "]}");
                st.openReport(app::StudioComponent::ReportSource::JsonFile, juce::File((root / "scalar.plan.json").string()));
                waitIdle(10000);
                TEST("reports r2#1: a plan of scalar steps is refused with the reason", !st.busy() &&
                     st.reportStatus().startsWith("Not shown: plan refused") && st.reportStatus().contains("not an object"));
            }
            put(root / "other.json", "{\"a\": 1}");
            st.openReport(app::StudioComponent::ReportSource::JsonFile, juce::File((root / "other.json").string()));
            waitIdle(5000);
            TEST("reports: another JSON is refused with the reason; export unavailable again", st.reportStatus().startsWith("Not shown: not an AIArranger") &&
                 st.reportUnavailable().startsWith("Needs: a report open"));
            TEST("reports: the library is unchanged", fs::last_write_time(root / "Mine.KST/STYLE/USER01/Ballad.STG") == stamp);
        }
        phase("studio: sample lab");
        {
            media::sound::Sample sm;
            sm.root = 60; sm.rate = 44100; sm.channels = 1;
            for (int i = 0; i < 44100; ++i) sm.pcm.push_back(int16_t(6000 * std::sin(2 * M_PI * 261.63 * i / 44100)));
            const auto b = media::sound::writeWav(sm);
            fs::create_directories(root / "wavs");
            std::ofstream(root / "wavs/Soft_60_60_60.wav", std::ios::binary).write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size()));
        }
        st.openSource(juce::File((root / "wavs").string()));
        waitIdle(5000);
        TEST("studio: a WAV folder is offered to Sample Lab", toLab && toLab->isEnabled());
        if (toLab) toLab->triggerClick();
        pump(60);
        TEST("studio: Send to Sample Lab opens Convert Sound on that folder", st.domain() == D::SampleLab && st.segment() == 0 &&
             st.resources().converter().orderField().getText() == "Soft");
        const auto l1only = juce::String::fromUTF8("\xE2\x97\x86 L1  \xE2\x97\x87 L2  \xE2\x97\x87 L3");
        {   // E1: the previewed Sound written as an EXPERIMENTAL KMP/KSF folder through writeKorgFolder, at its real level L1
            auto& cv = st.resources().converter();
            cv.buildPreview();
            for (int i = 0; i < 1500 && cv.busy(); ++i) pump(20);
            TEST("studio: Convert Sound preview built for the KMP writer", cv.model().built() && st.kmpUnavailable().isEmpty());
            st.showDomain(D::SampleLab, 3);
            const fs::path kmp = root / "Soft KMP";
            st.writeKmp(juce::File(kmp.string()));
            TEST("studio: KMP/KSF folder written off the message thread", st.busy());
            waitIdle(20000);
            TEST("studio: KMP/KSF folder written via writeKorgFolder, EXPERIMENTAL, level L1", fs::is_regular_file(kmp / "PACKAGE.sha256") &&
                 st.kmpText().contains("EXPERIMENTAL") && st.kmpText().contains("level L1"));
            TEST("studio: the new KMP folder is the verification target at L1 only (no L2 claimed, no L3)", st.badgeText() == l1only &&
                 st.verification().l2.detail.find("L1 only") != std::string::npos && st.jobsText().contains("KMP/KSF folder (EXPERIMENTAL)  done"));
            st.writeKmp(juce::File(kmp.string()));
            waitIdle(20000);
            TEST("studio: an existing KMP folder is never overwritten", st.kmpText().contains("already exists"));
            st.writeKmp(juce::File("/Volumes/AIA-SMOKE-" + juce::String(::getpid()) + "/x"));
            waitIdle(20000);
            TEST("studio: KMP onto a mounted volume refused", st.kmpText().contains("mounted volume"));
            st.setValidationTarget(juce::File(kmp.string()));
            st.runValidator(app::StudioComponent::Validator::VerifyPackage);
            waitIdle(20000);
            TEST("studio: Verify Package on a KMP folder -> L1 only (not a package L2 failure)", st.badgeText() == l1only);
        }
        {   // E4: Sample Lab tools; previews write nothing, every write is a new folder at L1
            media::sound::Sample lp;
            lp.rate = 44100;
            lp.pcm.assign(11025 + 4 * 22050 + 11025, 0);
            for (size_t b = 0; b < 4; ++b)
                for (size_t i = 0; i < 8000; ++i)
                    lp.pcm[11025 + b * 22050 + i] = int16_t(12000 * std::exp(-double(i) / 2000) * std::sin(2 * M_PI * 440 * double(i) / 44100));
            const auto wb = media::sound::writeWav(lp);
            for (const char* n : {"labin/Loop.wav", "labin/Copy.wav"}) {
                fs::create_directories(root / "labin");
                std::ofstream(root / n, std::ios::binary).write(reinterpret_cast<const char*>(wb.data()), std::streamsize(wb.size()));
            }
            using T = app::StudioComponent::LabTool;
            st.showDomain(D::SampleLab, 4);
            TEST("studio: Sample Lab tools need an input and say so", st.labUnavailable(T::Analyze).startsWith("Needs: a WAV file") &&
                 st.labUnavailable(T::Batch).startsWith("Needs: a folder"));
            st.setLabInput(juce::File((root / "labin/Loop.wav").string()));
            st.runLabTool(T::Analyze);
            waitIdle(10000);
            TEST("studio: Analyze previews levels, onsets, normalize and trim; writes nothing", st.labText().contains("Onsets (4)") &&
                 st.labText().contains("Normalize preview") && st.labText().contains("Trim preview") && !fs::exists(root / "labin/Loop slices"));
            TEST("studio: Analyze draws the waveform (read on a worker, no playback)", st.labWave().data() && st.labWave().data()->frames == lp.frames() &&
                 st.labWave().data()->all.size() == 600 && !st.labWave().data()->looped);
            st.runLabTool(T::Slice, juce::File((root / "Loop slices").string()));
            waitIdle(10000);
            TEST("studio: Time Slice writes a new folder at L1", fs::is_regular_file(root / "Loop slices/SLICES.tsv") && st.badgeText() == l1only &&
                 st.labText().contains("Slices: 5"));
            st.labStart().setText("11025");
            st.labEnd().setText("99225");
            st.runLabTool(T::Loop, juce::File((root / "Loop loop").string()));
            waitIdle(10000);
            TEST("studio: Loop helper writes a new folder at L1", fs::exists(root / "Loop loop/wav/Loop.wav") && st.badgeText() == l1only);
            st.setLabInput(juce::File((root / "labin").string()));
            st.labTrim().setToggleState(true, juce::dontSendNotification);
            st.labNormalize().setToggleState(true, juce::dontSendNotification);
            st.runLabTool(T::BatchPreview);
            waitIdle(10000);
            TEST("studio: Batch Preview reports duplicates, writes nothing", st.labText().contains("Batch preview") && st.labText().contains("EXACT"));
            st.runLabTool(T::Batch, juce::File((root / "labin batch").string()));
            waitIdle(10000);
            TEST("studio: Batch writes a new folder at L1", fs::is_regular_file(root / "labin batch/PACKAGE.sha256") && st.badgeText() == l1only);
            st.runLabTool(T::Batch, juce::File((root / "labin/out").string()));
            waitIdle(10000);
            TEST("studio: Batch into its own input refused", st.labText().startsWith("Batch refused"));
            // P1: rate/bit-depth conversion and the Drum Kit builder
            st.labConvert().setToggleState(true, juce::dontSendNotification);
            st.runLabTool(T::BatchPreview);
            waitIdle(10000);
            TEST("studio: Batch Preview with Convert shows the before/after format", st.labText().contains("format: 44100 Hz 16-bit 1 ch"));
            st.labConvert().setToggleState(false, juce::dontSendNotification);
            st.labDrumMap().setText({});
            pump(50);
            TEST("studio: Drum Kit needs a drum map and says so", st.labUnavailable(T::DrumKitTx).startsWith("Needs: a drum map"));
            st.runLabTool(T::DrumMap);
            waitIdle(10000);
            TEST("studio: Propose Drum Map lists one key per WAV", st.labDrumMap().getText().contains("C2 Copy.wav group=Copy") &&
                 st.labDrumMap().getText().contains("C#2 Loop.wav group=Loop"));
            st.labDrumMap().setText("C2 Copy.wav group=Kick level=-3\nD2 Loop.wav group=Snare pan=20 family=S\n");
            pump(50);
            st.runLabTool(T::DrumKitTx, juce::File((root / "labin kit").string()));
            waitIdle(20000);
            TEST("studio: Drum Kit (TXPERF) job: new package, conversion report beside it", fs::is_regular_file(root / "labin kit/PACKAGE.sha256") &&
                 st.badgeText() == juce::String::fromUTF8("\xE2\x97\x86 L1  \xE2\x97\x86\xE2\x97\x86 L2  \xE2\x97\x87 L3") &&
                 slurp(root / "labin kit.export.md").find("structurally valid, not verified on a Pa5X") != std::string::npos);
            st.runLabTool(T::DrumKitKmp, juce::File((root / "labin kit KMP").string()));
            waitIdle(20000);
            TEST("studio: Drum Kit (KMP/KSF) job: L1 only, pan listed MISSING", fs::is_regular_file(root / "labin kit KMP/PACKAGE.sha256") &&
                 st.badgeText() == l1only && slurp(root / "labin kit KMP.export.md").find("**MISSING** pan (1 key(s) panned)") != std::string::npos);
        }
        std::string err;
        media::sound::writePackage(media::sound::buildDemoOrgan(), root / "organ", "", &err);
        st.openSource(juce::File((root / "organ").string()));
        waitIdle(10000);
        TEST("studio: a package source also opens in Resource Graph", st.resources().model().packages().size() == 1 &&
             st.libraryText().contains("AIArranger Sound / Drum Kit package"));

        phase("studio: import/export jobs");
        // Import / Export Center: routes into the existing flows; unbuilt exports say why
        st.showDomain(D::ImportExport);
        click(st.page(D::ImportExport), "AU / VST3 instrument");
        TEST("studio: import route AU / VST3 -> Sample Lab > Sample Plugin", st.domain() == D::SampleLab && st.segment() == 1);
        st.showDomain(D::ImportExport);
        click(st.page(D::ImportExport), "Verified KST backup");
        TEST("studio: export route KST backup -> Library > KST Library", st.domain() == D::Library && st.segment() == 2 &&
             st.resources().tabs().getCurrentTabIndex() == 1);
        auto* kstExport = find<juce::Button>(st.page(D::ImportExport), "Pa5X KST export");
        auto* kmpExport = find<juce::Button>(st.page(D::ImportExport), "KMP / KSF export");
        TEST("studio: Pa5X KST export unavailable: no writer, no L1 validator", kstExport && !kstExport->isEnabled() && kstExport->getTooltip().contains("KST writer"));
        TEST("studio: KMP/KSF export is a route to the EXPERIMENTAL writer", kmpExport == nullptr &&
             find<juce::Button>(st.page(D::ImportExport), "KMP / KSF folder (EXPERIMENTAL)") != nullptr);
        click(st.page(D::ImportExport), "KMP / KSF folder (EXPERIMENTAL)");
        TEST("studio: export route KMP/KSF -> Sample Lab > KMP / KSF Writer", st.domain() == D::SampleLab && st.segment() == 3);
        st.showDomain(D::ImportExport);
        click(st.page(D::ImportExport), "Style as Pa5X SMF (EXPERIMENTAL)");
        TEST("studio: export route Style SMF -> Style Studio", st.domain() == D::StyleStudio);
        st.showDomain(D::ImportExport);
        TEST("studio: staged change set and write rules stated", find<juce::Label>(st.page(D::ImportExport), "STAGED CHANGES: 0") != nullptr &&
             find<juce::Label>(st.page(D::ImportExport), "WRITE RULES: every write goes to NAME.INCOMPLETE") != nullptr);
        {   // E6: every export runs as a queued job (Import / Export Center job list); the page buttons enqueue jobs too
            using EJ = app::StudioComponent::ExportJob;
            using P = jobs::Phase;
            auto& io = st.page(D::ImportExport);
            auto job = [&](uint64_t id) { for (const auto& j : st.jobList()) if (j.id == id) return j; return jobs::JobState{}; };
            const auto all = st.jobList();
            TEST("jobs: the KMP writer and the Sample Lab writes ran as export jobs", std::any_of(all.begin(), all.end(), [](const jobs::JobState& j) {
                     return j.type == "KMP/KSF folder (EXPERIMENTAL)" && j.phase == P::Done; }) &&
                 std::any_of(all.begin(), all.end(), [](const jobs::JobState& j) { return j.type == "Sample Lab batch" && j.phase == P::Done; }) &&
                 std::any_of(all.begin(), all.end(), [](const jobs::JobState& j) {
                     return j.type == "Sample Lab batch" && j.phase == P::Failed && j.stoppedAt == P::Validate && j.reason.rfind("Batch refused", 0) == 0; }));
            auto* pkgJob = find<juce::Button>(io, "Package job...");
            auto* smfJob = find<juce::Button>(io, "SMF job...");
            TEST("jobs: export routes carry job buttons; unavailable ones say why", pkgJob && pkgJob->isEnabled() && smfJob && !smfJob->isEnabled() &&
                 smfJob->getTooltip().startsWith("Needs: a Style") && find<juce::Label>(io, "Needs: a Style opened for editing") != nullptr);
            const auto pkgDest = root / "pkg-job";
            const auto id = st.exportJob(EJ::SoundPackage, juce::File(pkgDest.string()));
            TEST("jobs: a Sound package job is queued and runs off the message thread", id > 0 && st.busy());
            waitIdle(30000);
            const auto pj = job(id);
            TEST("jobs: the studio's package job was written on a worker thread", pj.writerThread != 0 && pj.writerThread != jobs::thisThread());
            TEST("jobs: the package job is done: published, report beside, L1 + L2, never L3", pj.phase == P::Done &&
                 fs::is_regular_file(pkgDest / "PACKAGE.sha256") && fs::is_regular_file(root / "pkg-job.export.md") &&
                 fs::is_regular_file(root / "pkg-job.export.json") && !fs::exists(root / "pkg-job.INCOMPLETE") &&
                 pj.level.l1.state == ui::studio::Check::Passed && pj.level.l2.state == ui::studio::Check::Passed && pj.level.l3.state == ui::studio::Check::NotRun);
            {   // E9: the Pa5X Import Kit from a folder of outputs, as an export job
                fs::create_directories(root / "kit-src");
                fs::copy(pkgDest, root / "kit-src" / "pkg-job", fs::copy_options::recursive);
                TEST("kit: the Pa5X Import Kit route is offered", find<juce::Button>(io, "Pa5X Import Kit (EXPERIMENTAL)...") != nullptr &&
                     find<juce::Label>(io, "Sound/Drum Kit packages, KMP folders and Style SMFs in one USB folder") != nullptr);
                const auto kid = st.importKitJob(juce::File((root / "kit-src").string()), juce::File((root / "kit-job").string()));
                waitIdle(30000);
                const auto kj = job(kid);
                std::ifstream md(root / "kit-job/KIT.md");
                const std::string kitMd{std::istreambuf_iterator<char>(md), {}};
                TEST("kit: done off the message thread, member in SOUNDS, KIT.md labelled, L1 passed, never L3", kid > 0 && kj.phase == P::Done &&
                     kj.writerThread != jobs::thisThread() && fs::is_directory(root / "kit-job/SOUNDS/pkg-job") &&
                     jobs::kit::lastListingThread.load() == kj.writerThread &&   // the outputs folder was listed by the job's worker, not the UI
                     kitMd.find("STRUCTURALLY VALID — NOT VERIFIED ON A PA5X") != std::string::npos && kj.level.l1.state == ui::studio::Check::Passed &&
                     kj.level.l3.state == ui::studio::Check::NotRun && !fs::exists(root / "kit-job.INCOMPLETE"));
            }
            {   // BL-E1 S4: the guided sheet over the Import Kit. Review and destination check write nothing; only Create kit does.
                auto& ks = st.kitSheet();
                const fs::path src = root / "sheet-src", par = root / "sheet-dest";
                fs::create_directories(src);
                fs::create_directories(par);
                fs::copy(pkgDest, src / "pkg-job", fs::copy_options::recursive);
                const auto tree = [](const fs::path& d) {   // every file and folder below d: path -> SHA-256 (folders: "dir")
                    std::map<std::string, std::string> r;
                    for (const auto& e : fs::recursive_directory_iterator(d)) {
                        bool c = false;
                        std::string er;
                        r[fs::relative(e.path(), d).string()] = e.is_directory() ? "dir" : media::detail::sha256File(e.path(), [](size_t) { return true; }, &c, &er);
                    }
                    return r;
                };
                const auto sheetWait = [&] { for (int i = 0; i < 1500 && st.busy(); ++i) pump(20); };
                const auto srcBefore = tree(src);
                click(io, "Pa5X Import Kit (EXPERIMENTAL)...");
                TEST("sheet: the Import Kit button opens the sheet page", st.currentPage() == &ks);
                TEST("sheet: before a review Create kit is off with the reason, and the text is labelled",
                     !ks.createEnabled() && ks.createReason().startsWith("Step 1") && ks.text().contains("NOT VERIFIED ON A PA5X") &&
                     !ks.text().containsIgnoreCase("compatible") && !ks.text().contains("KST export") && ks.text().contains("1 Contents") &&
                     ks.text().contains("7 Create kit") && !ks.text().contains("8 Result"));
                ks.review(juce::File(src.string()));
                TEST("sheet: the review is running (busy, no plan yet)", ks.busy() && !ks.plan());
                sheetWait();
                TEST("sheet: the review ran on a worker, not the UI thread", jobs::kit::lastListingThread.load() != 0 && ai_arranger::app::KitSheet::lastWorker.load() != 0 &&
                     ai_arranger::app::KitSheet::lastWorker.load() != jobs::thisThread());
                TEST("sheet: steps 1-4 show the member, its status, memory not estimated, nothing missing",
                     ks.plan() && ks.plan()->blocking.empty() && ks.plan()->items.size() == 1 && ks.text().contains("SOUNDS/pkg-job") &&
                     ks.text().contains("STRUCTURALLY VALID: SOUNDS/pkg-job") && ks.text().contains("not estimated for a kit") && ks.text().contains("4 Missing       none"));
                TEST("sheet: the review wrote nothing (sources byte-identical, no new entry)", tree(src) == srcBefore && fs::is_empty(par));
                TEST("sheet: without a destination Create kit is off: step 5", !ks.createEnabled() && ks.createReason().startsWith("Step 5"));
                ks.chooseDestination(juce::File("/Volumes/AIARR-NO-SUCH"), "K");
                sheetWait();
                TEST("sheet: a /Volumes destination is refused at step 5, before any job",
                     !ks.createEnabled() && ks.destination() && !ks.destination()->ok && ks.text().contains("REFUSED") && !st.busy());
                fs::create_directories(par / "Existing");
                ks.chooseDestination(juce::File(par.string()), "Existing");
                sheetWait();
                TEST("sheet: an existing destination is refused, never overwritten", !ks.createEnabled() && ks.text().contains("already exists") &&
                     fs::is_directory(par / "Existing") && fs::is_empty(par / "Existing"));
                fs::create_directories(par / "Half.INCOMPLETE");
                ks.chooseDestination(juce::File(par.string()), "Half");
                sheetWait();
                TEST("sheet: a leftover NAME.INCOMPLETE is refused and flagged", !ks.createEnabled() && ks.destination() && ks.destination()->leftover &&
                     ks.text().contains("INCOMPLETE"));
                ks.chooseDestination(juce::File(par.string()), "bad:name");
                sheetWait();
                TEST("sheet: a FAT-unsafe kit name is refused", !ks.createEnabled() && ks.text().contains("FAT"));
                fs::remove_all(par / "Existing");
                fs::remove_all(par / "Half.INCOMPLETE");
                ks.chooseDestination(juce::File(par.string()), "Sheet Kit");
                sheetWait();
                TEST("sheet: an explicit, new, local destination with enough space enables Create kit",
                     ks.createEnabled() && ks.createReason().isEmpty() && ks.destination() && ks.destination()->ok && ks.text().contains("free space") &&
                     ks.text().contains("6 Review") && ks.text().contains("Will NOT happen") && fs::is_empty(par));
                // TOCTOU: a source changes after the review; the job's own Validate refuses and nothing is published
                fs::last_write_time(src / "pkg-job" / "PACKAGE.sha256", fs::file_time_type::clock::now() + std::chrono::hours(1));
                TEST("sheet: Create kit starts the job", ks.createKit());
                sheetWait();
                TEST("sheet: a source changed after the review: refused at Validate, nothing published, the sheet says to review again",
                     ks.stale() && !ks.createEnabled() && ks.createReason().contains("changed since the review") && ks.text().contains("FAILED at validate") &&
                     !fs::exists(par / "Sheet Kit") && !fs::exists(par / "Sheet Kit.INCOMPLETE"));
                ks.review(juce::File(src.string()));
                sheetWait();
                TEST("sheet: after a new review the stale state is gone and the destination is re-checked", !ks.stale() && ks.destination() && ks.destination()->ok && ks.createEnabled());
                TEST("sheet: Create kit again", ks.createKit());
                sheetWait();
                std::ifstream sheetMd(par / "Sheet Kit/KIT.md");
                const std::string sheetKit{std::istreambuf_iterator<char>(sheetMd), {}};
                TEST("sheet: the kit is made through the job: published, labelled, L1 passed, L3 not recorded, report in the sheet",
                     fs::is_directory(par / "Sheet Kit/SOUNDS/pkg-job") && !fs::exists(par / "Sheet Kit.INCOMPLETE") &&
                     sheetKit.find("STRUCTURALLY VALID — NOT VERIFIED ON A PA5X") != std::string::npos && ks.text().contains("DONE:") &&
                     ks.text().contains("L3 (the Pa5X itself): not recorded") && !ks.text().containsIgnoreCase("compatible"));
                {   // content of the sources is unchanged (only the mtime test touched PACKAGE.sha256's time)
                    auto now = tree(src);
                    TEST("sheet: the sources' content is unchanged after the kit", now == srcBefore);
                }
                // a tampered member blocks, named; and a superseded review is dropped
                const fs::path bad = root / "sheet-bad";
                fs::create_directories(bad);
                fs::copy(pkgDest, bad / "pkg-job", fs::copy_options::recursive);
                for (const auto& e : fs::recursive_directory_iterator(bad))
                    if (e.path().extension() == ".sf2") {
                        std::fstream f(e.path(), std::ios::in | std::ios::out | std::ios::binary);
                        f.seekg(40);
                        const char c = char(f.get());
                        f.seekp(40);
                        f.put(char(c ^ 0x5a));
                        break;
                    }
                ks.review(juce::File(src.string()));   // superseded at once by the next one
                ks.review(juce::File(bad.string()));
                sheetWait();
                TEST("sheet: a superseded review is dropped; the tampered member blocks Create kit, named",
                     ks.plan() && !ks.plan()->blocking.empty() && !ks.createEnabled() && ks.createReason().startsWith("Step 4") &&
                     ks.text().contains("BLOCKING") && ks.text().contains("FAILED: SOUNDS/pkg-job"));
                {   // the kit name the user sees is the kit name that was checked and is made
                    ks.review(juce::File(src.string()));
                    sheetWait();
                    ks.chooseDestination(juce::File(par.string()), "Other Kit");
                    sheetWait();
                    TEST("sheet: (setup) a clean source and an accepted destination", ks.createEnabled());
                    ks.nameField().setText("Typed But Unchecked", juce::dontSendNotification);
                    ks.refresh();
                    TEST("sheet: a kit name edited but not yet checked turns Create kit off, with the reason",
                         !ks.createEnabled() && ks.createReason().contains("kit name changed"));
                    ks.nameField().setText("Other Kit", juce::dontSendNotification);
                    ks.refresh();
                    TEST("sheet: back to the checked name, Create kit is available again", ks.createEnabled());
                }
                {   // destination chosen BEFORE the outputs: the default name comes from the outputs folder once it is known
                    ks.reset();
                    ks.chooseDestination(juce::File(par.string()));
                    sheetWait();
                    TEST("sheet: a destination chosen first waits for the review (no name invented from nothing)",
                         !ks.createEnabled() && ks.createReason().startsWith("Step 1") && !ks.text().contains(" Pa5X Kit  ") && ks.kitName().isEmpty());
                    ks.review(juce::File(src.string()));
                    sheetWait();
                    TEST("sheet: after the review the default name is the outputs folder's name + ' Pa5X Kit', checked",
                         ks.kitName() == "sheet-src Pa5X Kit" && ks.destination() && ks.destination()->ok && ks.createEnabled());
                }
                {   // B: Esc dismisses a review / destination step without writing; it never cancels a running job
                    const auto esc = juce::KeyPress(juce::KeyPress::escapeKey);
                    const auto srcNow = tree(src), parNow = tree(par);
                    ks.reset();
                    TEST("sheet: Esc with nothing to dismiss is not consumed (it can never quit or do anything)", !ks.keyPressed(esc));
                    ks.review(juce::File(src.string()));
                    TEST("sheet: Esc during a running review dismisses it", ks.busy() && ks.keyPressed(esc) && !ks.plan());
                    sheetWait();
                    TEST("sheet: the dismissed review never lands (no plan, Create kit off at step 1)", !ks.plan() && !ks.createEnabled() && ks.createReason().startsWith("Step 1"));
                    ks.review(juce::File(src.string()));
                    sheetWait();
                    ks.chooseDestination(juce::File(par.string()), "Esc Kit");
                    TEST("sheet: Esc during a running destination check dismisses it", ks.busy() && ks.keyPressed(esc) && !ks.destination());
                    sheetWait();
                    TEST("sheet: the dismissed check never lands; the review is kept", !ks.destination() && ks.plan() && ks.createReason().startsWith("Step 5"));
                    ks.chooseDestination(juce::File(par.string()), "Esc Kit");
                    sheetWait();
                    TEST("sheet: (setup) review and destination accepted", ks.createEnabled());
                    TEST("sheet: first Esc dismisses the destination step, keeps the review", ks.keyPressed(esc) && ks.plan() && !ks.destination() && !ks.createEnabled() &&
                         ks.createReason().startsWith("Step 5") && ks.kitName().isEmpty());
                    TEST("sheet: second Esc dismisses the review", ks.keyPressed(esc) && !ks.plan() && ks.createReason().startsWith("Step 1"));
                    TEST("sheet: Esc in the kit name field dismisses too", [&] {
                        ks.review(juce::File(src.string()));
                        sheetWait();
                        ks.chooseDestination(juce::File(par.string()), "Esc Kit");
                        sheetWait();
                        ks.nameField().onEscapeKey();
                        return !ks.destination() && ks.plan();
                    }());
                    TEST("sheet: Esc never wrote anything (sources and destination parent unchanged, no kit, no INCOMPLETE)",
                         tree(src) == srcNow && tree(par) == parNow && !fs::exists(par / "Esc Kit") && !fs::exists(par / "Esc Kit.INCOMPLETE"));
                    // a running job is NOT cancelled by Esc: it finishes as the runner would have finished it
                    ks.reset();
                    ks.review(juce::File(src.string()));
                    sheetWait();
                    ks.chooseDestination(juce::File(par.string()), "Esc Job Kit");
                    sheetWait();
                    const bool started = ks.createKit();
                    const bool consumed = ks.keyPressed(esc);
                    sheetWait();
                    TEST("sheet: Esc while a kit job runs says so and does not cancel it: the kit is published as usual",
                         started && consumed && fs::is_directory(par / "Esc Job Kit/SOUNDS/pkg-job") && !fs::exists(par / "Esc Job Kit.INCOMPLETE") &&
                         ks.text().contains("DONE:"));
                    fs::remove_all(par / "Esc Job Kit");
                }
                if (const char* realOut = std::getenv("AIARR_KIT_REAL_OUTPUTS")) {   // BL-E1 real data: an authorized folder of generated packages, read-only
                    const fs::path real = realOut, rpar = root / "real-dest";
                    fs::create_directories(rpar);
                    const auto realBefore = tree(real);
                    ks.reset();
                    ks.review(juce::File(real.string()));
                    sheetWait();
                    const auto rp = ks.plan();
                    std::printf("  info: real data: %zu member(s), %llu bytes, %zu blocking\n", rp ? rp->items.size() : size_t(0),
                                (unsigned long long)(rp ? rp->bytes : 0), rp ? rp->blocking.size() : size_t(0));
                    TEST("real: the review reads the authorized folder, every member STRUCTURALLY VALID, nothing blocking",
                         rp && !rp->items.empty() && rp->blocking.empty() &&
                         std::all_of(rp->items.begin(), rp->items.end(), [](const jobs::kit::Item& i) { return i.status == jobs::kit::kValid; }));
                    TEST("real: the review wrote nothing and the inputs are byte-identical", tree(real) == realBefore && fs::is_empty(rpar));
                    ks.chooseDestination(juce::File(rpar.string()), "Real Kit");
                    sheetWait();
                    TEST("real: destination accepted, Create kit available", ks.createEnabled());
                    TEST("real: Create kit starts the job", ks.createKit());
                    sheetWait();
                    const fs::path rk = rpar / "Real Kit";
                    TEST("real: the kit is published, labelled, L1 passed, L3 not recorded", fs::is_directory(rk) && !fs::exists(rpar / "Real Kit.INCOMPLETE") &&
                         ks.text().contains("DONE:") && ks.text().contains("L3 (the Pa5X itself): not recorded") && fs::is_regular_file(rk / "KIT.md") &&
                         fs::is_regular_file(rk / "manifest.json") && fs::is_regular_file(rk / "PACKAGE.sha256"));
                    // independent re-check of the kit: every PACKAGE.sha256 line against the bytes, and nothing extra
                    {
                        std::ifstream f(rk / "PACKAGE.sha256");
                        std::string line;
                        size_t lines = 0, bad = 0;
                        std::set<std::string> listed;
                        while (std::getline(f, line)) {
                            if (line.empty() || line[0] == '#') continue;
                            const auto at = line.find("  ");
                            if (at == std::string::npos) { ++bad; continue; }
                            const auto want = line.substr(0, at), rel = line.substr(at + 2);
                            bool c = false;
                            std::string er;
                            listed.insert(rel);
                            ++lines;
                            if (media::detail::sha256File(rk / rel, [](size_t) { return true; }, &c, &er) != want) ++bad;
                        }
                        size_t onDisk = 0;
                        for (const auto& e : fs::recursive_directory_iterator(rk)) onDisk += e.is_regular_file() && fs::relative(e.path(), rk) != "PACKAGE.sha256";   // the members' own PACKAGE.sha256 files are listed
                        std::printf("  info: real data: PACKAGE.sha256 lists %zu files, %zu bad, %zu on disk\n", lines, bad, onDisk);
                        TEST("real: PACKAGE.sha256 matches every byte of the kit and lists every file", lines > 0 && bad == 0 && lines == onDisk);
                    }
                    {   // every member is a byte copy of its source
                        bool same = true;
                        for (const auto& it : rp->items) {
                            bool c = false;
                            std::string er;
                            const auto a = rk / it.kitPath(), b = real / it.name;
                            same &= fs::is_directory(b) ? tree(a) == tree(b)
                                                        : media::detail::sha256File(a, [](size_t) { return true; }, &c, &er) == media::detail::sha256File(b, [](size_t) { return true; }, &c, &er);
                        }
                        TEST("real: every member is a byte copy of its source", same);
                    }
                    {   // manifest.json parses and names every member at its kit path
                        std::ifstream f(rk / "manifest.json");
                        const std::string text{std::istreambuf_iterator<char>(f), {}};
                        jobs::kit::Json j;
                        const auto pe = jobs::kit::parseJson(text, &j);
                        bool all = pe.empty();
                        for (const auto& it : rp->items) all &= text.find(it.kitPath()) != std::string::npos;
                        TEST("real: manifest.json parses and names every member", all);
                    }
                    {   // the kit's own verifier, and a tamper test on a scratch copy of the kit
                        std::string vt;
                        TEST("real: the kit verifier accepts the kit", jobs::kit::verifyKit(rk, &rp->items, &vt).empty());
                        const fs::path tk = rpar / "Tampered Kit";
                        fs::copy(rk, tk, fs::copy_options::recursive);
                        for (const auto& e : fs::recursive_directory_iterator(tk))
                            if (e.is_regular_file() && e.path().filename() != "PACKAGE.sha256" && e.path().filename() != "KIT.md" && e.path().filename() != "manifest.json" && fs::file_size(e.path()) > 8) {
                                std::fstream f(e.path(), std::ios::in | std::ios::out | std::ios::binary);
                                f.seekg(4);
                                const char c = char(f.get());
                                f.seekp(4);
                                f.put(char(c ^ 0x5a));
                                break;
                            }
                        TEST("real: a flipped byte in a copy of the kit is caught by the verifier", !jobs::kit::verifyKit(tk, &rp->items, &vt).empty());
                        fs::remove_all(tk);
                    }
                    TEST("real: the inputs are byte-identical after the whole workflow", tree(real) == realBefore);
                    // re-running onto the same name is refused, never overwritten
                    const auto kitHash = tree(rk);
                    ks.chooseDestination(juce::File(rpar.string()), "Real Kit");
                    sheetWait();
                    TEST("real: a second kit with the same name is refused at step 5 and the first is untouched", !ks.createEnabled() && ks.text().contains("already exists") && tree(rk) == kitHash);
                    if (const char* neg = std::getenv("AIARR_KIT_REAL_NEG")) {   // real KMP files without their KSF samples: refused, named, nothing written
                        const fs::path negp = neg;
                        const auto negBefore = tree(negp);
                        ks.reset();
                        ks.review(juce::File(negp.string()));
                        sheetWait();
                        std::printf("  info: real KMP negative: %zu blocking line(s)\n", ks.plan() ? ks.plan()->blocking.size() : size_t(0));
                        TEST("real KMP without KSF: the review blocks Create kit, naming what is wrong", ks.plan() && !ks.plan()->blocking.empty() && !ks.createEnabled() &&
                             ks.text().contains("BLOCKING"));
                        TEST("real KMP without KSF: nothing was written and the inputs are byte-identical", tree(negp) == negBefore);
                    }
                    fs::remove_all(rpar);
                }
                {   // C: reviewed and executed destination are the same path; a destination or source that changes after the check invalidates the run
                    fs::create_directories(par / "sub");
                    fs::create_directory_symlink(par, root / "par-link");
                    ks.reset();
                    ks.review(juce::File(src.string()));
                    sheetWait();
                    ks.chooseDestination(juce::File((root / "par-link").string()), "Link Kit");
                    sheetWait();
                    TEST("sheet: a destination folder that is itself a link is refused", !ks.createEnabled() && ks.text().contains("is a link"));
                    ks.chooseDestination(juce::File((root / "par-link" / "sub").string()), "Link Kit");
                    sheetWait();
                    const auto resolved = ks.destination() ? ks.destination()->dest : fs::path();
                    TEST("sheet: a destination reached through a link is resolved once: the checked, shown and written path is the real one",
                         ks.createEnabled() && resolved == fs::weakly_canonical(par / "sub") / "Link Kit" && !ks.text().contains("par-link") &&
                         ks.text().contains(juce::String(resolved.string())));
                    TEST("sheet: Create kit through the linked ancestor starts", ks.createKit());
                    sheetWait();
                    TEST("sheet: the kit is where the review said (the resolved destination), nothing under the link's own name",
                         fs::is_directory(resolved / "SOUNDS/pkg-job") && ks.text().contains("DONE: " + juce::String(resolved.string())) && fs::is_directory(par / "sub/Link Kit"));
                    fs::remove_all(par / "sub");
                    fs::remove(root / "par-link");
                    // the destination appears after it was checked: the job refuses at its own Destination phase, the newcomer is untouched
                    ks.reset();
                    ks.review(juce::File(src.string()));
                    sheetWait();
                    ks.chooseDestination(juce::File(par.string()), "Race Kit");
                    sheetWait();
                    TEST("sheet: (setup) Race Kit accepted", ks.createEnabled());
                    put(par / "Race Kit/keep.txt", "someone else's file");
                    TEST("sheet: Create kit starts (the sheet cannot know)", ks.createKit());
                    sheetWait();
                    std::ifstream keep(par / "Race Kit/keep.txt");
                    const std::string keepText{std::istreambuf_iterator<char>(keep), {}};
                    TEST("sheet: a destination created after the check is refused by the job; nothing overwritten, no INCOMPLETE, the sheet says FAILED",
                         keepText == "someone else's file" && !fs::exists(par / "Race Kit/KIT.md") && !fs::exists(par / "Race Kit.INCOMPLETE") &&
                         ks.text().contains("FAILED at") && !ks.createEnabled());
                    fs::remove_all(par / "Race Kit");
                    // a source file removed after the review: refused as changed, and the page asks for a new review
                    ks.reset();
                    ks.review(juce::File(src.string()));
                    sheetWait();
                    ks.chooseDestination(juce::File(par.string()), "Gone Kit");
                    sheetWait();
                    std::string savedSha;
                    {
                        std::ifstream f(src / "pkg-job/PACKAGE.sha256");
                        savedSha.assign(std::istreambuf_iterator<char>(f), {});
                    }
                    fs::remove(src / "pkg-job/PACKAGE.sha256");
                    TEST("sheet: Create kit after a source file was removed starts", ks.createKit());
                    sheetWait();
                    TEST("sheet: a removed source file invalidates the review: refused as changed, stale, nothing published",
                         ks.stale() && !ks.createEnabled() && ks.text().contains("changed since") && !fs::exists(par / "Gone Kit") && !fs::exists(par / "Gone Kit.INCOMPLETE"));
                    put(src / "pkg-job/PACKAGE.sha256", savedSha);
                }
                {   // Codex r3 P2: the review carries the content hashes; the sheet treats the job's "differs from the review" refusal as a stale review
                    ks.reset();
                    ks.review(juce::File(src.string()));
                    sheetWait();
                    TEST("sheet: the review holds a SHA-256 for every planned file", ks.plan() && !ks.plan()->sha.empty() && ks.plan()->sha.size() == ks.plan()->files.size());
                    ks.chooseDestination(juce::File(par.string()), "Hash Kit");
                    sheetWait();
                    const auto realEnqueue = ks.enqueueJob;
                    ks.enqueueJob = [&](jobs::ExportSpec, std::function<void(const jobs::JobState&)> done) -> uint64_t {   // a queue whose job always refuses the content
                        juce::MessageManager::callAsync([done] {
                            jobs::JobState j;
                            j.phase = jobs::Phase::Failed;
                            j.stoppedAt = jobs::Phase::Run;
                            j.reason = "a source file differs from the review (its content changed since): SOUNDS/pkg-job/x; review again; nothing was published";
                            done(j);
                        });
                        return 77;
                    };
                    TEST("sheet: Create kit starts (fake queue)", ks.createKit());
                    sheetWait();
                    ks.enqueueJob = realEnqueue;
                    TEST("sheet: a content-changed refusal marks the review stale: Create off, 'review again', nothing created",
                         ks.stale() && !ks.createEnabled() && ks.createReason().contains("changed since the review") && !fs::exists(par / "Hash Kit"));
                }
                TEST("sheet: accessible names on the controls and the review pane", ks.createButton().getTitle() == "Step 7: create the kit" &&
                     ks.view().editor().getTitle() == "Pa5X Import Kit review" && ks.view().editor().isReadOnly());
                fs::remove_all(bad);
            }
            TEST("jobs: the job list shows the job, its level and its report path", st.jobListText().contains("#" + juce::String(int(id)) + "  Sound package  done") &&
                 st.jobListText().contains("pkg-job.export.md") && st.jobsText().contains("Sound package  done"));
            st.selectJob(id);
            TEST("jobs: Open Report is offered for a finished job", find<juce::Button>(io, "Open Report") && find<juce::Button>(io, "Open Report")->isVisible() &&
                 !find<juce::Button>(io, "Cancel Job")->isVisible());
            st.openJobReport();
            TEST("jobs: Open Report shows the report under the list", st.jobListText().contains("REPORT, job #" + juce::String(int(id))) &&
                 st.jobListText().contains("# Export report: Sound package") && st.jobListText().contains("PACKAGE.sha256"));

            // A Pa5X KST source: the backup job; a queued job cancelled before it starts writes nothing. The first job copies
            // and hashes 256 MB, so the second is still queued while this (message-thread) code runs.
            put(root / "Big.KST/STYLE/USER01/Big.STG", "s");
            put(root / "Big.KST/PCM/big.PCM", std::string(256u << 20, 'p'));
            st.openSource(juce::File((root / "Big.KST").string()));
            waitIdle(5000);
            const auto slow = st.exportJob(EJ::KstBackup, juce::File((root / "big-backup").string()));
            st.selectJob(slow);
            st.openJobReport();   // Codex review of #44: a report opened while its job still runs must appear once it is written
            const bool emptyWhileRunning = !jobs::finished(job(slow).phase) && !st.jobListText().contains("# Export report");
            const auto queued = st.exportJob(EJ::KstBackup, juce::File((root / "kst-cancelled").string()));
            st.selectJob(queued);
            TEST("jobs: a queued job offers Cancel", job(queued).phase == P::Queued && find<juce::Button>(io, "Cancel Job")->isVisible());
            st.cancelJob();
            waitIdle(30000);
            TEST("jobs: cancelled while queued: cancelled, nothing written; the job before it finished", job(queued).phase == P::Cancelled &&
                 !fs::exists(root / "kst-cancelled") && !fs::exists(root / "kst-cancelled.INCOMPLETE") && job(slow).phase == P::Done &&
                 st.jobListText().contains("cancelled"));
            TEST("jobs: a report opened while its job ran is shown once the job has written it", emptyWhileRunning &&
                 st.jobListText().contains("REPORT, job #" + juce::String(int(slow))) && st.jobListText().contains("# Export report"));
            fs::remove_all(root / "Big.KST");
            fs::remove_all(root / "big-backup");
            st.openSource(juce::File((root / "Mine.KST").string()));
            waitIdle(5000);
            const auto bk = st.exportJob(EJ::KstBackup, juce::File((root / "kst-job").string()));
            waitIdle(30000);
            TEST("jobs: KST backup job: folder + manifest published, L1 from the manifest, no L2", job(bk).phase == P::Done &&
                 fs::is_regular_file(root / "kst-job/STYLE/USER01/Ballad.STG") && fs::is_regular_file(root / "kst-job.manifest.sha256") &&
                 st.badgeText() == l1only && !st.verification().l2.detail.empty());

            // Failure recovery: a leftover NAME.INCOMPLETE of an earlier job is refused; removed only with explicit consent
            put(root / "left.INCOMPLETE" / jobs::kJobMarker, "export job 7 Sound package -> " + (root / "left").string() + "\n");   // a crashed earlier run
            const auto lf = st.exportJob(EJ::SoundPackage, juce::File((root / "left").string()));
            waitIdle(30000);
            st.selectJob(lf);
            TEST("jobs: a leftover from an earlier job: failed with the reason, nothing published, re-run offered",
                 job(lf).phase == P::Failed && job(lf).reason.find("Re-run with consent") != std::string::npos && !fs::exists(root / "left") &&
                 find<juce::Button>(io, "Move Leftover Aside and Re-run")->isVisible() && st.jobListText().contains("FAILED at check destination"));
            const auto rr = st.rerunJobCleaning();
            waitIdle(30000);
            bool stale = false;
            for (const auto& e : fs::directory_iterator(root))
                stale |= e.path().filename().string().rfind("left.INCOMPLETE.stale-", 0) == 0 && fs::is_regular_file(e.path() / jobs::kJobMarker);
            TEST("jobs: re-run with consent moves the leftover aside (never deleted) and publishes", rr > lf && job(rr).phase == P::Done &&
                 fs::is_regular_file(root / "left/PACKAGE.sha256") && !fs::exists(root / "left.INCOMPLETE") && stale &&
                 job(rr).warnings.size() == 1 && job(rr).warnings[0].find("delete it by hand") != std::string::npos);
            TEST("jobs: nothing labelled compatible", !st.jobListText().containsIgnoreCase("compatible"));
        }

        phase("studio: style studio");
        // Style Studio: read-only report of an own synthetic style
        st.showDomain(D::StyleStudio);
        st.openStyle(juce::File(AIARR_REPO_TOOLS_DIR "/../fixtures/synthetic/SYNTH_WALTZ_68.sty"));
        TEST("studio: Style Studio reports the style's sections, read-only", st.styleText().contains("SYNTH_WALTZ_68.sty") &&
             st.styleText().contains("Parse: SUCCESS") && st.styleText().contains("Main A") && st.styleText().contains("nothing is written"));
        {   // E3: element/track browser, ops with undo/redo, SMF export (EXPERIMENTAL, L1) and import; the source is only read
            const fs::path sty = AIARR_REPO_TOOLS_DIR "/../fixtures/synthetic/SYNTH_WALTZ_68.sty";
            const auto styStamp = fs::last_write_time(sty);
            auto& pg = st.page(D::StyleStudio);
            TEST("studio: the Style opens for editing with an element/track browser", st.styleModel().loaded() &&
                 st.styleText().contains("    [0] ch ") && st.styleStatus().startsWith("Opened for editing"));
            TEST("studio: the Style inspector shows the open Style, not another page's output badges (Codex check)",
                 st.inspectorText().contains("STYLE\nSYNTH_WALTZ_68.sty") && st.inspectorText().contains("No output of this page checked yet") &&
                 !st.inspectorText().contains(l1only) && !st.inspectorText().contains("Level 1 structural"));
            const auto tempo = st.styleModel().style().tempo_bpm;
            st.styleOp().setSelectedId(6);   // Tempo
            st.styleValue().setText("97");
            click(pg, "Apply");
            TEST("studio: tempo edit applied and staged", st.styleModel().style().tempo_bpm == 97 && st.styleStatus().startsWith("Done") &&
                 st.inspectorText().contains("Style Studio edits not written yet") &&
                 find<juce::Label>(st.page(D::ImportExport), "STAGED CHANGES: Style Studio edits not written yet") != nullptr);
            TEST("studio: Undo names the op and restores", find<juce::Button>(pg, "Undo Tempo") != nullptr && st.styleUndo() &&
                 st.styleModel().style().tempo_bpm == tempo && find<juce::Button>(pg, "Redo Tempo") != nullptr);
            TEST("studio: Redo re-applies", st.styleRedo() && st.styleModel().style().tempo_bpm == 97);
            {   // BL-A7: Cmd-Z / Shift-Cmd-Z act on the page on screen (text fields keep their own undo: they take the key first)
                const juce::KeyPress cmdZ('z', juce::ModifierKeys::commandModifier, 0),
                    cmdShiftZ('z', juce::ModifierKeys::commandModifier | juce::ModifierKeys::shiftModifier, 0);
                st.showDomain(D::Validation);
                TEST("BL-A7 studio: Cmd-Z on another page leaves the Style alone", !st.keyPressed(cmdZ) && st.styleModel().style().tempo_bpm == 97);
                st.showDomain(D::StyleStudio);
                TEST("BL-A7 studio: Cmd-Z on Style Studio undoes the last Style edit", st.keyPressed(cmdZ) && st.styleModel().style().tempo_bpm == tempo);
                TEST("BL-A7 studio: Shift-Cmd-Z redoes it", st.keyPressed(cmdShiftZ) && st.styleModel().style().tempo_bpm == 97);
                TEST("BL-A7 studio: Shift-Cmd-Z with nothing to redo is not taken (Codex r2)", !st.keyPressed(cmdShiftZ) &&
                     st.styleModel().style().tempo_bpm == 97);
            }
            st.styleValue().setText("fast");
            click(pg, "Apply");
            TEST("studio: a bad value is refused, nothing changed", st.styleStatus().startsWith("Refused, nothing changed") && st.styleModel().style().tempo_bpm == 97);
            st.styleElement().setSelectedId(2, juce::sendNotificationSync);   // element [0]
            st.styleOp().setSelectedId(1);   // Quantize
            st.styleValue().setText("1/16 80");
            click(pg, "Apply");
            TEST("studio: quantize on one element", st.styleStatus().startsWith("Done: Quantize"));
            st.styleTrack().setSelectedId(2, juce::sendNotificationSync);     // track [0]
            st.styleOp().setSelectedId(2);   // Transpose
            st.styleValue().setText("2");
            click(pg, "Apply");
            TEST("studio: transpose on one track", st.styleStatus().startsWith("Done: Transpose"));
            st.styleOp().setSelectedId(5);   // Velocity scale
            st.styleValue().setText("90");
            click(pg, "Apply");
            TEST("studio: velocity scale", st.styleStatus().startsWith("Done: Velocity"));
            st.exportStyleSmf(juce::File((root / "waltz.mid").string()));
            waitIdle(10000);
            {
                const auto all = st.jobList();
                TEST("studio: the Style page's SMF export ran as an export job", !all.empty() && all.back().type == "Style as Pa5X SMF (EXPERIMENTAL)" &&
                     all.back().dest == (root / "waltz.mid").string());
                TEST("studio: the SMF was written on a worker thread, not the message thread", !all.empty() && all.back().writerThread != 0 &&
                     all.back().writerThread != jobs::thisThread());
            }
            TEST("studio: Pa5X SMF export writes a new file at L1 (validator), EXPERIMENTAL", fs::is_regular_file(root / "waltz.mid") &&
                 st.badgeText() == l1only && st.styleStatus().contains("EXPERIMENTAL") &&
                 st.inspectorText().contains("STAGED CHANGES\nStyle Studio edits not written yet. Save UASF... writes them all") &&   // r4 #1: SMF is lossy
                 st.inspectorText().contains("waltz.mid") && st.inspectorText().contains(l1only));
            st.exportStyleSmf(juce::File((root / "waltz.mid").string()));
            waitIdle(10000);
            TEST("studio: an existing SMF is never overwritten", st.styleStatus().contains("already exists"));
            st.exportStyleSmf(juce::File("/Volumes/AIA-SMOKE-" + juce::String(::getpid()) + "/w.mid"));
            waitIdle(10000);
            TEST("studio: SMF onto a mounted volume refused", st.styleStatus().contains("mounted volume"));
            st.importSmfTrack(juce::File((root / "waltz.mid").string()));
            TEST("studio: Import SMF Track replaces the chosen track (undoable)", st.styleStatus().startsWith("Imported") &&
                 find<juce::Button>(pg, "Undo Import SMF track") != nullptr);
            st.saveStyleUasf(juce::File((root / "waltz.uasf").string()));
            const bool dirtyWhileSaving = st.styleModel().dirty();   // D33 P2: only the job's result (message thread) clears it
            waitIdle(10000);
            pump(100);
            TEST("studio: Save UASF writes a new file", fs::is_regular_file(root / "waltz.uasf"));
            {
                const auto all = st.jobList();
                TEST("D33 P2 studio: Save UASF runs as an export job on a worker thread; dirty until the job is Done", dirtyWhileSaving &&
                     !st.styleModel().dirty() && !all.empty() && all.back().type == "Style as UASF" && all.back().phase == jobs::Phase::Done &&
                     all.back().dest == (root / "waltz.uasf").string() && all.back().writerThread != 0 && all.back().writerThread != jobs::thisThread());
                TEST("D33 P2 studio: the published UASF was read back, parsed and validated before it counted as saved", !all.empty() &&
                     all.back().verifyText.find("parsed by the UASF reader") != std::string::npos && !fs::exists(root / "waltz.uasf.INCOMPLETE"));
                st.styleOp().setSelectedId(6);   // Tempo
                st.styleValue().setText("101");
                click(pg, "Apply");
                st.saveStyleUasf(juce::File((root / "waltz-101.uasf").string()));
                st.styleValue().setText("102");
                click(pg, "Apply");   // an edit while the save job is pending
                waitIdle(10000);
                pump(100);
                uasf::UasfDeserializer des;
                const auto back = des.deserializeFromFile((root / "waltz-101.uasf").string());
                TEST("D33 P2 studio: an edit made during the save job keeps the Style dirty; the file holds the saved snapshot", back.success &&
                     back.style.tempo_bpm == 101 && st.styleModel().style().tempo_bpm == 102 && st.styleModel().dirty());
                st.styleUndo();
                TEST("D33 P2 studio: undo back to the saved snapshot: nothing unwritten", !st.styleModel().dirty());
            }
            {   // E6: Style exports as jobs from the Import / Export Center; once written the edits count as written
                using EJ = app::StudioComponent::ExportJob;
                st.styleOp().setSelectedId(6);   // Tempo
                st.styleValue().setText("93");
                click(pg, "Apply");
                const bool dirtyBefore = st.styleModel().dirty();
                const auto smf = st.exportJob(EJ::StyleSmf, juce::File((root / "waltz-job.mid").string()));
                const auto ua = st.exportJob(EJ::StyleUasf, juce::File((root / "waltz-job.uasf").string()));
                waitIdle(10000);
                jobs::JobState js, ju;
                for (const auto& j : st.jobList()) { if (j.id == smf) js = j; if (j.id == ua) ju = j; }
                TEST("jobs: Style SMF job: a new file at L1 with its report; UASF job: written, no Pa5X level", dirtyBefore &&
                     js.phase == jobs::Phase::Done && js.level.l1.state == ui::studio::Check::Passed && fs::is_regular_file(root / "waltz-job.mid") &&
                     fs::is_regular_file(root / "waltz-job.mid.export.md") && ju.phase == jobs::Phase::Done && fs::is_regular_file(root / "waltz-job.uasf") &&
                     ju.level.l1.state == ui::studio::Check::NotRun);
                TEST("jobs: after the Style jobs the edits count as written", !st.styleModel().dirty());
                TEST("P1 jobs: the Style SMF job report is the conversion report, not verified on a Pa5X", js.writerText.find("Section map") != std::string::npos &&
                     js.writerText.find("not verified on a Pa5X") != std::string::npos && js.verifyText.find("not verified on a Pa5X") != std::string::npos);
                st.styleValue().setText("94");
                click(pg, "Apply");
                const auto bad = st.exportJob(EJ::StyleUasf, juce::File((root / "waltz-job.uasf").string()));   // exists: the job fails
                waitIdle(10000);
                jobs::JobState jb;
                for (const auto& j : st.jobList()) if (j.id == bad) jb = j;
                TEST("D17 jobs: a failed Style job leaves the Style dirty (only Done marks edits written)", jb.phase == jobs::Phase::Failed &&
                     st.styleModel().dirty());
                const auto lossy = st.exportJob(EJ::StyleSmf, juce::File((root / "waltz-job2.mid").string()));
                waitIdle(10000);
                jobs::JobState jl;
                for (const auto& j : st.jobList()) if (j.id == lossy) jl = j;
                TEST("r4#1 jobs: a Done Style SMF job leaves the edits unwritten (SMF is lossy; only UASF clears them)",
                     jl.phase == jobs::Phase::Done && st.styleModel().dirty());
            }
            {   // P1: element op from the page, then the Korg Style SMF reopens for editing (no SFF1 report for a .mid)
                st.styleElement().setSelectedId(2, juce::sendNotificationSync);   // [0]
                st.styleOp().setSelectedId(8);   // Element: copy to
                st.styleValue().setText("Ending 3");
                click(pg, "Apply");
                TEST("P1 studio: Element copy applied from the page", st.styleStatus().startsWith("Done: Element: copy to") &&
                     find<juce::Button>(pg, "Undo Copy to Ending 3") != nullptr);
                const int n = int(st.styleModel().style().sections.size());
                TEST("r1#3 studio: every element, a new one included, is selectable with its current name",
                     st.styleElement().getNumItems() == n + 1 && st.styleElement().getItemText(n).contains(juce::String(st.styleModel().style().sections.back().name)) &&
                     st.styleElement().getSelectedId() == 2);
                st.styleOp().setSelectedId(10);   // Element: rename
                st.styleValue().setText("Groove X");
                click(pg, "Apply");
                TEST("r1#3 studio: a renamed element shows its new name", st.styleElement().getItemText(1).contains("Groove X"));
                st.styleUndo();
                st.styleUndo();
                TEST("r1#3 studio: undo removes the copied element from the choices", st.styleElement().getNumItems() == n &&
                     !st.styleElement().getItemText(1).contains("Groove X"));
                st.openStyle(juce::File((root / "waltz-job.mid").string()));
                if (st.unsavedPromptShown()) st.resolveUnsavedStyle(app::StudioComponent::UnsavedChoice::Discard);
                TEST("P1 studio: a Korg Style SMF opens for editing", st.styleStatus().startsWith("Opened for editing") &&
                     st.styleModel().loaded() && st.styleText().contains("Korg Style SMF") && !st.styleText().contains("Parse: SUCCESS"));
                st.openStyle(juce::File(sty.string()));
            }
            {   // Owner gate #53 (4-6): new Intro, Variation, Fill and Ending from the page, each selected and edited; save, reload, export
                const int base = int(st.styleModel().style().sections.size());   // SYNTH_WALTZ_68: 6 elements
                const char* kinds[] = {"Intro 2", "Variation 3", "Fill 3", "Ending 2"};
                for (int i = 0; i < 4; ++i) {
                    st.styleElement().setSelectedId(2, juce::sendNotificationSync);
                    st.styleOp().setSelectedId(8);   // Element: copy to
                    st.styleValue().setText(kinds[i]);
                    click(pg, "Apply");
                    const int id = base + i + 2;   // the new element's choice
                    const bool listed = st.styleElement().indexOfItemId(id) >= 0 && st.styleElement().getItemText(st.styleElement().indexOfItemId(id)).contains(kinds[i]);
                    st.styleElement().setSelectedId(id, juce::sendNotificationSync);
                    st.styleOp().setSelectedId(11);   // Element: length
                    st.styleValue().setText("6");
                    click(pg, "Apply");
                    const bool lengthened = st.styleStatus().startsWith("Done: Element: length") && st.styleModel().style().sections[size_t(base + i)].bars == 6;
                    st.styleTrack().setSelectedId(2, juce::sendNotificationSync);   // [0]
                    st.styleOp().setSelectedId(15);   // Element: Pa5X sound
                    st.styleValue().setText(juce::String(20 + i) + " 0 " + juce::String(i));
                    click(pg, "Apply");
                    TEST((juce::String("gate #53 studio: new ") + kinds[i] + " listed, selectable and editable (length, element sound)").toRawUTF8(),
                         listed && lengthened && st.styleStatus().startsWith("Done: Element: Pa5X sound") && st.styleElement().getSelectedId() == id);
                }
                TEST("gate #53 studio: Pa5X sound edits are unwritten edits with undo", st.styleModel().dirty() &&
                     find<juce::Button>(pg, "Undo Pa5X element sound") != nullptr);
                st.styleUndo();
                TEST("gate #53 studio: undo keeps a valid selection", st.styleElement().getSelectedId() == base + 5 && st.styleRedo());
                st.saveStyleUasf(juce::File((root / "gate53.uasf").string()));
                waitIdle(10000);
                pump(100);
                TEST("gate #53 studio: Save UASF writes every edit", fs::is_regular_file(root / "gate53.uasf") && !st.styleModel().dirty());
                st.openStyle(juce::File((root / "gate53.uasf").string()));
                TEST("gate #53 studio: reload lists the 4 new elements with their sounds", st.styleStatus().startsWith("Opened for editing") &&
                     st.styleElement().getNumItems() == base + 5 && st.styleElement().getItemText(base + 4).contains("Ending 2") &&
                     st.styleModel().style().korg_export.element_sounds.size() == 4 && st.styleText().contains("sound 23/0/3 (this element)"));
                using EJ = app::StudioComponent::ExportJob;
                const auto gid = st.exportJob(EJ::StyleSmf, juce::File((root / "gate53.mid").string()));
                waitIdle(10000);
                jobs::JobState gj;
                for (const auto& j : st.jobList()) if (j.id == gid) gj = j;
                TEST("gate #53 studio: export job after reload carries each element's sound", gj.phase == jobs::Phase::Done &&
                     gj.writerText.find("Element-specific Pa5X sounds") != std::string::npos && gj.writerText.find("e2cv1 ") != std::string::npos);
                // Gate 3: a Korg SMF whose bank/program cannot be kept exactly needs the explicit choice
                std::ifstream gin(root / "gate53.mid", std::ios::binary);
                auto k = exporters::korg::parse({std::istreambuf_iterator<char>(gin), std::istreambuf_iterator<char>()}).style;
                k.elements[0].events.insert(k.elements[0].events.begin(), {0, uint8_t(0xB0 | exporters::korg::kAcc1Ch), 0, 5});   // CC0 alone
                const auto w = exporters::korg::write(k);
                std::ofstream(root / "lossy.mid", std::ios::binary).write(reinterpret_cast<const char*>(w.bytes.data()), std::streamsize(w.bytes.size()));
                st.openStyle(juce::File((root / "lossy.mid").string()));
                TEST("gate #53 studio: lossy Korg SMF refused by default, naming the loss", w.ok && st.styleStatus().startsWith("Not editable") &&
                     st.styleStatus().contains("cannot be kept exactly") && fs::equivalent(st.styleModel().path(), root / "gate53.uasf"));
                st.styleKeepFirstSound().setToggleState(true, juce::dontSendNotification);
                st.openStyle(juce::File((root / "lossy.mid").string()));
                TEST("gate #53 studio: with keep-first chosen it opens and lists the loss", st.styleStatus().startsWith("Opened for editing") &&
                     st.styleText().contains("LOSS: "));
                st.styleKeepFirstSound().setToggleState(false, juce::dontSendNotification);
                st.openStyle(juce::File(sty.string()));
            }
            TEST("studio: the source Style is unchanged", fs::last_write_time(sty) == styStamp);
            st.setValidationTarget(juce::File((root / "waltz.mid").string()));
            st.runValidator(app::StudioComponent::Validator::StyleSmf);
            waitIdle(5000);
            TEST("studio: Style SMF Check -> L1 only", st.badgeText() == l1only && st.jobsText().contains("Style SMF Check"));
            st.showDomain(D::StyleStudio);
            TEST("studio: a Validation check is not shown as the Style page's badge", !st.inspectorText().contains(l1only));

            // P6-M4: Async Style Converter segment inside Style Studio (< 500 ms non-blocking dispatch + Phase 5 report!)
            {
                st.showDomain(D::StyleStudio, 1);
                auto* convPg = st.currentPage();
                TEST("P6-M4 studio: Style Studio exposes visible, non-zero-bounds Style Converter page",
                     st.segmentNames(D::StyleStudio).joinIntoString("|") == "Style Editor|Style Converter" &&
                     st.segment() == 1 &&
                     convPg != nullptr && convPg->isVisible() &&
                     convPg->getWidth() > 0 && convPg->getHeight() > 0);
                const fs::path convOut = root / "p6_gui_conv_out";
                const auto tDet0 = std::chrono::steady_clock::now();
                st.setConverterSource(juce::File(sty.string()));
                const auto detDispatchMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - tDet0).count();
                waitIdle(5000);
                pump(50);
                TEST("P6-M4 studio: setConverterSource scans off UI thread (< 50 ms dispatch) and lands source info",
                     detDispatchMs < 50 && st.converterSourceLabelText().contains("Yamaha"));
                st.setConverterOutputDir(juce::File(convOut.string()));
                st.setConverterMode(intelligence::ArrangementMode::ModeA_Faithful);
                st.setConverterTarget(intelligence::TargetPlatformId::KorgPa5X);
                const auto tConv0 = std::chrono::steady_clock::now();
                const bool convStarted = st.startStyleConversion(false);
                const auto convDispatchMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - tConv0).count();
                waitIdle(10000);
                pump(50);
                const auto snap = st.converterSnapshot();
                TEST("P7.1 studio: converter is a 5-step page; Advanced and Diagnostics start collapsed/OFF",
                     !st.converterAdvancedVisible() && !st.converterDiagnosticEnabled());
                const auto countEntries = [](const fs::path& d) { size_t n = 0; for (auto& e : fs::directory_iterator(d)) { (void)e; ++n; } return n; };
                TEST("P7.1 studio: Standard Export publishes exactly ONE <OriginalStem>.mid (directory count == 1), no sidecars",
                     convStarted && convDispatchMs < 50 && snap.finished && snap.ok &&
                     fs::is_regular_file(convOut / "SYNTH_WALTZ_68.mid") && countEntries(convOut) == 1 &&
                     !fs::exists(convOut / "converted.mid") && !fs::exists(convOut / "manifest.json") &&
                     !fs::exists(convOut / "fidelity_ledger.json") &&
                     !snap.diagnostic_requested &&
                     st.converterResultText().contains("SYNTH_WALTZ_68.mid") &&
                     st.converterReportText().contains("RESULT:"));
                // Overwrite is confirmed by the user, never silent: the hook answers "no" first, then "yes".
                int asked = 0; bool answer = false;
                st.confirmOverwrite = [&](const juce::String&, std::function<void(bool)> cb) { ++asked; cb(answer); };
                const auto stamp0 = fs::last_write_time(convOut / "SYNTH_WALTZ_68.mid");
                const bool declined = st.startStyleConversion(false);
                waitIdle(2000);
                TEST("P7.1 studio: existing <stem>.mid -> asks first; declining starts nothing and keeps the file",
                     !declined && asked == 1 && fs::last_write_time(convOut / "SYNTH_WALTZ_68.mid") == stamp0 && countEntries(convOut) == 1);
                answer = true;
                st.startStyleConversion(false);   // returns false: the confirmed run is started from the answer callback
                waitIdle(10000);
                pump(50);
                TEST("P7.1 studio: confirmed overwrite replaces it atomically, still one file",
                     asked == 2 && st.converterSnapshot().finished && st.converterSnapshot().ok && countEntries(convOut) == 1 &&
                     fs::last_write_time(convOut / "SYNTH_WALTZ_68.mid") != stamp0);
                // Mode 0 reference + opt-in diagnostics into an isolated folder
                const fs::path convOutRef = root / "p7_gui_conv_ref_out";
                const fs::path convDiag = root / "p7_gui_conv_ref_diag";
                st.setConverterOutputDir(juce::File(convOutRef.string()));
                st.setConverterMode(intelligence::ArrangementMode::Mode0_Reference);
                st.setConverterDiagnostic(true, juce::File(convDiag.string()));
                const bool refStarted = st.startStyleConversion(false);
                waitIdle(10000);
                pump(50);
                const auto refSnap = st.converterSnapshot();
                TEST("P7.1 studio: MODE_0_REFERENCE + Diagnostics ON -> one .mid in the output, evidence only in the diagnostic folder",
                     refStarted && refSnap.finished && refSnap.ok && refSnap.diagnostic_ok &&
                     fs::is_regular_file(convOutRef / "SYNTH_WALTZ_68.mid") && countEntries(convOutRef) == 1 &&
                     fs::is_regular_file(convDiag / "fidelity_ledger.json") &&
                     refSnap.effective_mode_label.find("Reference") != std::string::npos);
                st.setConverterDiagnostic(false);
                // NF-10 studio: Native Pa5X .stg export (single <OriginalStem>.stg, honest epistemic status, off UI thread)
                {
                    const fs::path convOutStg = root / "nf10_gui_stg_out";
                    st.setConverterOutputDir(juce::File(convOutStg.string()));
                    st.setConverterMode(intelligence::ArrangementMode::ModeA_Faithful);
                    st.setConverterTarget(intelligence::TargetPlatformId::KorgPa5X);
                    st.setConverterOutputFormat(ui::studio::ExportOutputFormat::NativePa5xStg);
                    const bool stgStarted = st.startStyleConversion(false);
                    waitIdle(10000);
                    pump(50);
                    const auto stgSnap = st.converterSnapshot();
                    const fs::path expectedStg = convOutStg / "SYNTH_WALTZ_68.stg";
                    std::string stgBytes;
                    if (fs::is_regular_file(expectedStg)) {
                        std::ifstream sf(expectedStg, std::ios::binary);
                        stgBytes.assign((std::istreambuf_iterator<char>(sf)), std::istreambuf_iterator<char>());
                    }
                    TEST("NF-10 studio: Native Pa5X .stg export writes ONE validated <OriginalStem>.stg with honest epistemic label",
                         stgStarted && stgSnap.finished && stgSnap.ok &&
                         stgSnap.output_format == ui::studio::ExportOutputFormat::NativePa5xStg &&
                         fs::is_regular_file(expectedStg) && countEntries(convOutStg) == 1 &&
                         ai_arranger::media::panative::validateStgBytes(stgBytes).ok() &&
                         !stgSnap.hardware_verified && stgSnap.l3_status == "NOT_TESTED" &&
                         stgSnap.epistemic_label == "STRUCTURALLY VALID - NOT VERIFIED ON A PA5X" &&
                         !stgSnap.unresolved_blockers.empty() &&
                         st.converterResultText().contains("SYNTH_WALTZ_68.stg") &&
                         st.converterResultText().contains("NOT VERIFIED ON A PA5X"));
                    // Round-4 P2-2: Result line / report heading precedence (rollback > cancelled > status).
                    using SC = app::StudioComponent;
                    ui::studio::StyleConvertSnapshot cs;   // cancelled single file: status None, no output
                    cs.finished = true;
                    cs.cancelled = true;
                    cs.output_format = ui::studio::ExportOutputFormat::NativePa5xStg;
                    cs.epistemic_label = "CANCELLED";
                    auto pb = cs;                          // cancelled batch after 1 published item
                    pb.batch_mode = true;
                    pb.batch_succeeded = 1;
                    pb.status = ui::studio::ExportStatus::ReviewRequired;
                    auto rb = pb;                          // rollback incomplete wins over cancellation
                    rb.rollback_incomplete = true;
                    rb.rollback_retained_paths = {"/x/Keep.stg.bak"};
                    const auto lineCs = SC::converterResultLine(cs), linePb = SC::converterResultLine(pb),
                               lineRb = SC::converterResultLine(rb);
                    TEST("R4 studio: cancelled single/partial batch show CANCELLED (no stale name, no REVIEW_REQUIRED); rollback first",
                         lineCs.startsWith("CANCELLED") && !lineCs.contains(".stg") && !lineCs.contains("STRUCTURALLY") &&
                             SC::converterResultHeading(cs) == "CANCELLED" &&
                             linePb.startsWith("CANCELLED") && linePb.contains("1 item(s) published") &&
                             !linePb.contains("REVIEW_REQUIRED") && SC::converterResultHeading(pb) == "CANCELLED" &&
                             lineRb.startsWith("FAILED / ROLLBACK_INCOMPLETE") && lineRb.contains("/x/Keep.stg.bak") &&
                             SC::converterResultHeading(rb) == "FAILED / ROLLBACK_INCOMPLETE");
                    st.setConverterOutputFormat(ui::studio::ExportOutputFormat::Pa5xSmfMidi);
                }
                st.showDomain(D::StyleStudio, 0);
                TEST("P6-M4 studio: switching back to Style Editor hides Style Converter page cleanly",
                     !convPg->isVisible() && st.currentPage() != nullptr && st.currentPage()->isVisible());
                {   // P7.1: the Live host loads the converted Korg Style .mid as well as .sty; a non-style file keeps the old style
                    auto live = std::make_unique<app::LiveHostComponent>();
                    const bool midOk = live->loadStyleFile(juce::File((convOut / "SYNTH_WALTZ_68.mid").string()));
                    const auto okLabel = live->styleLabelText();
                    const fs::path junk = root / "junk.mid";
                    { std::ofstream(junk, std::ios::binary) << "not a midi file"; }
                    const bool junkOk = live->loadStyleFile(juce::File(junk.string()));
                    TEST("P7.1 live host: a converted <stem>.mid loads as a Style; garbage is refused and says why",
                         midOk && okLabel.contains("SYNTH_WALTZ_68") && !junkOk && live->styleLabelText().startsWith("Load failed"));
                    // async: parse on a worker, publish on the message thread; garbage reports why; destroying with a load
                    // in flight joins cleanly and drops the stale result (no use-after-free)
                    live->loadStyleFileAsync(juce::File((convOut / "SYNTH_WALTZ_68.mid").string()));
                    for (int i = 0; i < 100 && live->loadPending(); ++i) pump(50);
                    const bool asyncOk = !live->loadPending() && live->styleLabelText().contains("SYNTH_WALTZ_68");
                    live->loadStyleFileAsync(juce::File(junk.string()));
                    for (int i = 0; i < 100 && live->loadPending(); ++i) pump(50);
                    const bool asyncBad = live->styleLabelText().startsWith("Load failed");
                    live->loadStyleFileAsync(juce::File((convOut / "SYNTH_WALTZ_68.mid").string()));
                    const bool syncBad = !live->loadStyleFile(juce::File(junk.string()));
                    pump(200);
                    TEST("P7.1 live host: synchronous load supersedes pending asynchronous load",
                         syncBad && !live->loadPending() && live->styleLabelText().startsWith("Load failed"));
                    for (int i = 0; i < 10; ++i) {
                        live->loadStyleFileAsync(juce::File(junk.string()));
                        for (int j = 0; j < 100 && live->loadPending(); ++j) pump(10);
                    }
                    pump(100);
                    TEST("P7.1 live host: completed loader threads are reaped", live->loaderThreadCount() == 0);
                    live->loadStyleFileAsync(juce::File((convOut / "SYNTH_WALTZ_68.mid").string()));
                    live.reset();
                    pump(200);
                    TEST("P7.1 live host: async Load Style publishes on the message thread; destruction mid-load is safe",
                         asyncOk && asyncBad);
                    {   // AIMT-M4: Original <-> MIDI preview wiring; default state is the unchanged MIDI-only host
                        auto lv = std::make_unique<app::LiveHostComponent>();
                        lv->setAutoAttachAudioBus(false);   // never open a real audio device in the smoke; the bus is marked active by hook
                        TEST("M4 preview: default is MIDI-only (balance 1.0, no reference, no peaks)",
                             lv->crossfade().balance() == 1.0f && !lv->crossfade().hasReference() && lv->referencePeakCount() == 0);
                        const fs::path wavp = root / "ref_m4.wav";
                        {   // 0.5 s mono 16-bit 48 kHz sine
                            std::vector<int16_t> pcm(24000);
                            for (size_t i = 0; i < pcm.size(); ++i) pcm[i] = int16_t(12000.0 * std::sin(0.03 * double(i)));
                            const uint32_t dbytes = uint32_t(pcm.size() * 2), rate = 48000, br = rate * 2, riff = 36 + dbytes;
                            const uint16_t one = 1, two = 2, bits = 16;
                            std::ofstream o(wavp, std::ios::binary);
                            o.write("RIFF", 4); o.write(reinterpret_cast<const char*>(&riff), 4); o.write("WAVEfmt ", 8);
                            const uint32_t fmtlen = 16; o.write(reinterpret_cast<const char*>(&fmtlen), 4);
                            o.write(reinterpret_cast<const char*>(&one), 2); o.write(reinterpret_cast<const char*>(&one), 2);
                            o.write(reinterpret_cast<const char*>(&rate), 4); o.write(reinterpret_cast<const char*>(&br), 4);
                            o.write(reinterpret_cast<const char*>(&two), 2); o.write(reinterpret_cast<const char*>(&bits), 2);
                            o.write("data", 4); o.write(reinterpret_cast<const char*>(&dbytes), 4);
                            o.write(reinterpret_cast<const char*>(pcm.data()), std::streamsize(dbytes));
                        }
                        lv->loadReferenceAudioAsync(juce::File(junk.string()));          // garbage: refused, no reference
                        for (int i = 0; i < 100 && lv->loaderThreadCount() > 0; ++i) pump(20);
                        pump(100);
                        TEST("M4 preview: a non-WAV reference is refused and says why",
                             lv->referenceLabelText().startsWith("Reference load failed") && !lv->crossfade().hasReference());
                        lv->loadReferenceAudioAsync(juce::File(wavp.string()));
                        for (int i = 0; i < 100 && !lv->crossfade().hasReference(); ++i) pump(20);
                        pump(100);
                        TEST("M4 preview: a valid WAV publishes the engine buffer + 512 precomputed peaks; balance stays 1.0",
                             lv->crossfade().hasReference() && lv->referencePeakCount() == 512 && lv->crossfade().balance() == 1.0f &&
                             lv->referenceLabelText().contains("ref_m4.wav"));
                        lv->balanceSlider().setValue(25.0, juce::sendNotificationSync);
                        const bool moved = std::fabs(lv->crossfade().balance() - 0.25f) < 1e-6f;
                        lv->balanceSlider().setValue(100.0, juce::sendNotificationSync);
                        TEST("M4 preview: the Original <-> MIDI slider drives the engine balance", moved && lv->crossfade().balance() == 1.0f);
                        TEST("M4 preview: completed reference loader threads are reaped", lv->loaderThreadCount() == 0 || (pump(100), lv->loaderThreadCount() == 0));
                        TEST("M4B bus: slider disabled + honest label while the audio bus is inactive, even with a reference loaded",
                             !lv->audioBusActive() && !lv->balanceSlider().isEnabled() && lv->balanceSlider().getTooltip().contains("Disabled until an audio output bus is active") &&
                             find<juce::Label>(*lv, "Audio output bus inactive (no audio output device)") != nullptr && !lv->isReferenceAudioGatedPlaying());
                        lv->setAudioBusActiveForTest(48000.0, true);
                        TEST("M4B bus: bus active AND reference loaded -> slider enabled", lv->audioBusActive() && lv->crossfade().hasReference() && lv->balanceSlider().isEnabled());
                        lv->setAudioBusActiveForTest(48000.0, false);
                        TEST("M4B bus: bus detached -> slider disabled again", !lv->balanceSlider().isEnabled());
                        lv->setAudioBusActiveForTest(48000.0, true);
                        lv->crossfade().clearReference();
                        lv->updateBalanceState();
                        TEST("M4B bus: bus active but no reference -> slider disabled, label says to load a WAV",
                             !lv->balanceSlider().isEnabled() && find<juce::Label>(*lv, "Audio output bus active - load a reference WAV") != nullptr);
                        lv->loadReferenceAudioAsync(juce::File(wavp.string()));
                        for (int i = 0; i < 100 && !lv->crossfade().hasReference(); ++i) pump(20);
                        pump(100);
                        TEST("M4B bus: reloading a reference with the bus active re-enables the slider", lv->balanceSlider().isEnabled());
                        lv->setAudioBusActiveForTest(44100.0, true);     // device rate changed: the 48 kHz WAV is re-decoded and resampled off-RT
                        for (int i = 0; i < 100 && lv->crossfade().referenceRate() != 44100; ++i) pump(20);
                        pump(100);
                        TEST("M4B bus: a device-rate change republishes the reference resampled to the new rate", lv->crossfade().referenceRate() == 44100 && lv->balanceSlider().isEnabled());
                        lv->setAudioBusActiveForTest(48000.0, true);
                        for (int i = 0; i < 100 && lv->crossfade().referenceRate() != 48000; ++i) pump(20);
                        pump(100);
                        TEST("M4B bus: and back to 48 kHz; loader threads reaped", lv->crossfade().referenceRate() == 48000 && lv->loaderThreadCount() == 0);
                        auto backTo48k = [&] {
                            lv->setAudioBusActiveForTest(48000.0, true);
                            for (int i = 0; i < 150 && lv->crossfade().referenceRate() != 48000; ++i) pump(20);
                            pump(100);
                        };
                        auto waitFor = [&](auto pred) { for (int i = 0; i < 500 && !pred(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1)); return pred(); };
                        auto chord = [&] {
                            for (uint8_t n : {uint8_t(48), uint8_t(52), uint8_t(55)}) {
                                ai_arranger::midi::MidiInputMessage m; m.type = ai_arranger::midi::MidiInMsgType::NoteOn; m.data1 = n; m.data2 = 100;
                                lv->injectMidiForTest(m);
                            }
                        };
                        std::vector<float> bl(480), br(480);
                        {   // Round-4 P2: a Start the engine rejects (command queue full) must never start the reference
                            auto* st = find<juce::Button>(*lv, "Start");
                            if (st) {
                                lv->failStartsForTest(1);
                                st->onClick();
                                std::this_thread::sleep_for(std::chrono::milliseconds(60));
                                TEST("M4B-R4 P2: Play whose Start is rejected leaves the reference stopped (no premature playing flag)",
                                     !lv->enginePlaying() && !lv->isReferenceAudioGatedPlaying());
                            } else TEST("M4B-R4 P2: Start button exists", false);
                        }
                        lv->loadStyleFile(juce::File((convOut / "SYNTH_WALTZ_68.mid").string()));
                        {   // Round-2 P1-1 (re-stated for round 4): the reference follows the ACTUAL engine transport, Stop -> Start restarts it at frame 0
                            auto* startB = find<juce::Button>(*lv, "Start");
                            auto* stopB = find<juce::Button>(*lv, "Stop");
                            if (startB && stopB) {
                                startB->onClick();
                                const bool up = waitFor([&] { return lv->enginePlaying() && lv->isReferenceAudioGatedPlaying(); });
                                lv->renderBusForTest(bl.data(), br.data(), 480);
                                stopB->onClick();
                                const bool down = waitFor([&] { return !lv->enginePlaying() && !lv->isReferenceAudioGatedPlaying(); });
                                startB->onClick();
                                waitFor([&] { return lv->enginePlaying() && lv->isReferenceAudioGatedPlaying(); });
                                lv->renderBusForTest(bl.data(), br.data(), 480);
                                const bool restarted = lv->crossfade().playheadFrame() == 480;
                                stopB->onClick();
                                waitFor([&] { return !lv->enginePlaying() && !lv->isReferenceAudioGatedPlaying(); });
                                TEST("M4B-R2 P1-1: Play/Stop/Play drive the reference from the engine's real state; every Play restarts it at frame 0",
                                     up && down && restarted);
                            } else TEST("M4B-R2 P1-1: Start/Stop buttons exist", false);
                            pump(200);
                            TEST("M4B-R2 P1-1: the timer reconciles with the engine (stopped transport -> reference stopped)", !lv->isReferenceAudioGatedPlaying());
                        }
                        {   // Round-3 P1-1: arming Sync Start keeps the reference stopped; the first chord starts it, no timer tick
                            auto* syncB = find<juce::Button>(*lv, "Sync Start");
                            if (syncB) {
                                syncB->onClick();
                                std::this_thread::sleep_for(std::chrono::milliseconds(30));
                                const bool armedStopped = !lv->isReferenceAudioGatedPlaying() && !lv->enginePlaying();
                                std::this_thread::sleep_for(std::chrono::milliseconds(30));        // delayed chord
                                chord();
                                const bool chordStarted = waitFor([&] { return lv->enginePlaying() && lv->isReferenceAudioGatedPlaying(); });
                                lv->renderBusForTest(bl.data(), br.data(), 480);
                                TEST("M4B-R3 P1-1: Sync Start arm keeps the reference stopped; a delayed chord (no timer tick) starts engine + reference from frame 0",
                                     armedStopped && chordStarted && lv->crossfade().playheadFrame() >= 480 && lv->crossfade().playheadFrame() < 480 + 48 * 4 * 50);
                                find<juce::Button>(*lv, "Stop")->onClick();
                                waitFor([&] { return !lv->enginePlaying() && !lv->isReferenceAudioGatedPlaying(); });
                                pump(100);
                            } else TEST("M4B-R3 P1-1: Sync Start button exists", false);
                        }
                        {   // Round-3 P1-2: a device restart mid-play stops MIDI too; the reference never restarts from 0 out of sync
                            auto* startB = find<juce::Button>(*lv, "Start");
                            auto* stopB = find<juce::Button>(*lv, "Stop");
                            lv->setAudioBusActiveForTest(48000.0, true);
                            if (startB && stopB) {
                                startB->onClick();
                                const bool playingBoth = waitFor([&] { return lv->enginePlaying() && lv->isReferenceAudioGatedPlaying(); });
                                lv->deviceStoppedForTest();
                                lv->setAudioBusActiveForTest(48000.0, true);                         // audioDeviceAboutToStart before the async cleanup
                                const bool heldAtRestart = !lv->isReferenceAudioGatedPlaying();
                                pump(150);
                                const bool bothStopped = waitFor([&] { return !lv->enginePlaying(); }) && !lv->isReferenceAudioGatedPlaying();
                                pump(100);
                                const bool stillStopped = !lv->enginePlaying() && !lv->isReferenceAudioGatedPlaying();
                                startB->onClick();
                                const bool resumed = waitFor([&] { return lv->enginePlaying() && lv->isReferenceAudioGatedPlaying(); });
                                lv->renderBusForTest(bl.data(), br.data(), 480);
                                TEST("M4B-R3 P1-2: device restart mid-play stops MIDI + reference together (reference never restarts alone); Play resumes both from 0",
                                     playingBoth && heldAtRestart && bothStopped && stillStopped && resumed &&
                                     lv->crossfade().playheadFrame() >= 480 && lv->crossfade().playheadFrame() < 480 + 48 * 4 * 50);
                                stopB->onClick();
                                waitFor([&] { return !lv->enginePlaying(); });
                                pump(100);
                            } else TEST("M4B-R3 P1-2: buttons exist", false);
                        }
                        {   // Round-4: device stop immediately after a Sync Start chord, before any snapshot refresh, must not leave MIDI playing alone
                            auto* syncB = find<juce::Button>(*lv, "Sync Start");
                            lv->setAudioBusActiveForTest(48000.0, true);
                            if (syncB) {
                                syncB->onClick();
                                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                                chord();
                                lv->deviceStoppedForTest();                                           // no wait: the engine may not even have seen the chord yet
                                lv->setAudioBusActiveForTest(48000.0, true);
                                pump(150);
                                std::this_thread::sleep_for(std::chrono::milliseconds(150));
                                pump(100);
                                TEST("M4B-R4: device restart right after a Sync Start chord ends with MIDI and reference both stopped (stop is unconditional)",
                                     !lv->enginePlaying() && !lv->isReferenceAudioGatedPlaying());
                            } else TEST("M4B-R4: Sync Start button exists", false);
                        }
                        {   // Round-4 P1-2/P1-3: single-word gate. A tick thread that read the gate before a device stop must NOT re-enable playback
                            auto* startB = find<juce::Button>(*lv, "Start");
                            auto* stopB = find<juce::Button>(*lv, "Stop");
                            lv->setAudioBusActiveForTest(48000.0, true);
                            startB->onClick();
                            waitFor([&] { return lv->enginePlaying() && lv->isReferenceAudioGatedPlaying(); });
                            const uint64_t g0 = lv->gateForTest();
                            lv->deviceStoppedForTest();
                            const uint64_t g1 = lv->gateForTest();
                            lv->syncStepForTest(g0, true);                                          // the paused tick thread resumes with its stale gate + 'playing' snapshot
                            const bool epochBumped = (g1 >> 2) == (g0 >> 2) + 1 && app::LiveHostComponent::phaseOf(g1) >= app::LiveHostComponent::kPhaseHoldNeedsStop;
                            TEST("M4B-R4 P1-2: a stale-gate CAS after a device stop fails; the reference stays held (epoch bumped, never re-enabled)",
                                 epochBumped && !lv->isReferenceAudioGatedPlaying());
                            waitFor([&] { return !lv->enginePlaying(); });
                            waitFor([&] { return app::LiveHostComponent::phaseOf(lv->gateForTest()) < app::LiveHostComponent::kPhaseHoldNeedsStop; });
                            lv->setAudioBusActiveForTest(48000.0, true);
                        }
                        {   // Round-4 P1-4: a rejected (queue-full) transportStop keeps the stop pending and the reference held until it is accepted
                            auto* startB = find<juce::Button>(*lv, "Start");
                            startB->onClick();
                            waitFor([&] { return lv->enginePlaying() && lv->isReferenceAudioGatedPlaying(); });
                            lv->failStopsForTest(1000000);
                            lv->deviceStoppedForTest();
                            std::this_thread::sleep_for(std::chrono::milliseconds(60));
                            const bool whileFull = lv->enginePlaying() && !lv->isReferenceAudioGatedPlaying() &&
                                                   app::LiveHostComponent::phaseOf(lv->gateForTest()) == app::LiveHostComponent::kPhaseHoldNeedsStop;
                            lv->failStopsForTest(0);                                                // the queue has room again
                            for (int i = 0; i < 20; ++i) pump(10);                                  // the tick thread never posts: the message-thread timer retries the stop
                            const bool recovered = waitFor([&] { return !lv->enginePlaying() && app::LiveHostComponent::phaseOf(lv->gateForTest()) < app::LiveHostComponent::kPhaseHoldNeedsStop; });
                            TEST("M4B-R4 P1-4: while transportStop() is rejected the stop stays pending and the reference held; once accepted both stop",
                                 whileFull && recovered && !lv->isReferenceAudioGatedPlaying());
                            startB->onClick();
                            const bool again = waitFor([&] { return lv->enginePlaying() && lv->isReferenceAudioGatedPlaying(); });
                            TEST("M4B-R4 P1-4: Play afterwards starts engine and reference together", again);
                            find<juce::Button>(*lv, "Stop")->onClick();
                            waitFor([&] { return !lv->enginePlaying(); });
                            pump(100);
                        }
                        {   // Round-5 P1-2: Stop + Start drained in the SAME engine tick (playing before and after) must still restart the reference at 0
                            auto* startB = find<juce::Button>(*lv, "Start");
                            auto* stopB = find<juce::Button>(*lv, "Stop");
                            lv->setAudioBusActiveForTest(48000.0, true);
                            startB->onClick();
                            waitFor([&] { return lv->enginePlaying() && lv->isReferenceAudioGatedPlaying(); });
                            std::this_thread::sleep_for(std::chrono::milliseconds(120));         // the transport position is well past 0
                            for (int k = 0; k < 4; ++k) lv->renderBusForTest(bl.data(), br.data(), 480);
                            const uint64_t advanced = lv->crossfade().playheadFrame();
                            lv->pauseEngineTickForTest(true);
                            stopB->onClick(); startB->onClick();                                   // both queued, nothing drained yet
                            lv->pauseEngineTickForTest(false);
                            std::this_thread::sleep_for(std::chrono::milliseconds(60));
                            const bool stillPlaying = lv->enginePlaying() && lv->isReferenceAudioGatedPlaying();
                            lv->renderBusForTest(bl.data(), br.data(), 480);
                            TEST("M4B-R5 P1-2: Stop+Start drained in one tick (playing never observed false) restarts the reference at frame 0",
                                 advanced >= 4 * 480 && stillPlaying && lv->crossfade().playheadFrame() == 480);
                            stopB->onClick();
                            waitFor([&] { return !lv->enginePlaying(); });
                            pump(100);
                        }
                        {   // Round-5 P1-1: the hold lives in the gate word's phase; it cannot be cleared before the stop is accepted AND a later snapshot shows stopped
                            using L = app::LiveHostComponent;
                            lv->pauseSyncForTest(true);                                             // drive the state machine by hand
                            lv->deviceStoppedForTest();
                            uint64_t g = lv->gateForTest();
                            bool ok = L::phaseOf(g) == L::kPhaseHoldNeedsStop;
                            lv->failStopsForTest(1000000);                                          // command queue full
                            for (int i = 0; i < 5; ++i) { lv->syncStepForTest(g, false); ok = ok && L::phaseOf(lv->gateForTest()) == L::kPhaseHoldNeedsStop; }
                            lv->failStopsForTest(0);
                            lv->stopSubmitBusyForTest(true);                                        // another thread is mid-submission
                            lv->syncStepForTest(g, false);
                            ok = ok && L::phaseOf(lv->gateForTest()) == L::kPhaseHoldNeedsStop;     // a stopped snapshot alone never clears the hold
                            lv->stopSubmitBusyForTest(false);
                            lv->syncStepForTest(g, false);                                          // stop accepted now; the same (stale) snapshot must not clear it
                            const uint64_t g2 = lv->gateForTest();
                            ok = ok && L::phaseOf(g2) == L::kPhaseHoldWaitStopped;
                            lv->syncStepForTest(g2, true);                                          // engine still reports playing
                            ok = ok && L::phaseOf(lv->gateForTest()) == L::kPhaseHoldWaitStopped;
                            waitFor([&] { return lv->drainedSeqForTest() >= lv->stopAckSeqForTest(); });   // the accepted Stop has been executed
                            lv->syncStepForTest(g2, false);                                         // a fresh snapshot shows stopped
                            ok = ok && L::phaseOf(lv->gateForTest()) == L::kPhaseIdle && !lv->isReferenceAudioGatedPlaying();
                            lv->pauseSyncForTest(false);
                            TEST("M4B-R5 P1-1: HoldNeedsStop -> HoldWaitStopped -> Idle only via accepted stop + a later stopped snapshot (busy submitter / full queue never clear it)", ok);
                            waitFor([&] { return !lv->enginePlaying(); });
                            pump(100);
                        }
                        {   // Round-5 P2: one producer at a time on the SPSC MIDI input sink
                            auto& tap = lv->inputTapForTest();
                            tap.disableTestInput();
                            ai_arranger::midi::MidiInputMessage m; m.type = ai_arranger::midi::MidiInMsgType::NoteOff; m.data1 = 60;
                            const bool refusedOff = !tap.injectForTest(m);
                            const bool enabled = tap.enableTestInput() && tap.testInputEnabled() && tap.selectedSource() == -1 && !tap.hasLiveSource();
                            const bool hwRefused = !tap.selectSource(0);
                            const bool injected = tap.injectForTest(m);
                            tap.disableTestInput();
                            const bool refusedAgain = !tap.injectForTest(m) && !tap.testInputEnabled();
                            TEST("M4B-R5 P2: test input is refused while hardware owns the sink; enabling it disconnects hardware and refuses a second producer",
                                 refusedOff && enabled && hwRefused && injected && refusedAgain);
                        }
                        {   // Round-6 P2: Stop+Start drained in one tick while positionTicks is 0 before AND after must still restart the reference
                            auto* startB = find<juce::Button>(*lv, "Start");
                            auto* stopB = find<juce::Button>(*lv, "Stop");
                            lv->setAudioBusActiveForTest(48000.0, true);
                            waitFor([&] { return !lv->enginePlaying(); });
                            lv->pauseEngineTickForTest(true);
                            startB->onClick();
                            lv->stepEngineTickForTest();                                           // Start drains: playing, position still 0 (48 samples < 1 tick)
                            const bool up = lv->enginePlaying() && lv->isReferenceAudioGatedPlaying();
                            for (int k = 0; k < 4; ++k) lv->renderBusForTest(bl.data(), br.data(), 480);
                            const uint64_t advanced = lv->crossfade().playheadFrame();
                            stopB->onClick(); startB->onClick();
                            lv->stepEngineTickForTest();                                           // Stop and Start drain in the SAME tick
                            const bool still = lv->enginePlaying() && lv->isReferenceAudioGatedPlaying();
                            lv->renderBusForTest(bl.data(), br.data(), 480);
                            const bool restarted = lv->crossfade().playheadFrame() == 480;
                            lv->pauseEngineTickForTest(false);
                            TEST("M4B-R6 P2: Stop+Start in one tick with positionTicks == 0 before and after restarts the reference at frame 0",
                                 up && advanced == 4 * 480 && still && restarted);
                            stopB->onClick();
                            waitFor([&] { return !lv->enginePlaying(); });
                            pump(100);
                        }
                        {   // Round-6 P1 (unified): ONE published word. Stop then Start run in the SAME tick -> the word shows playing, so the hold survives
                            using L = app::LiveHostComponent;
                            auto* startB = find<juce::Button>(*lv, "Start");
                            waitFor([&] { return !lv->enginePlaying() && L::phaseOf(lv->gateForTest()) < L::kPhaseHoldNeedsStop; });
                            lv->pauseEngineTickForTest(true);
                            lv->pauseSyncForTest(true);
                            startB->onClick();
                            lv->stepEngineTickForTest();                                            // playing
                            lv->deviceStoppedForTest();                                             // hold: NeedsStop
                            lv->pauseSyncForTest(false);
                            lv->syncNowForTest();                                                   // Stop accepted (seq S) -> WaitStopped
                            const bool waiting = L::phaseOf(lv->gateForTest()) == L::kPhaseHoldWaitStopped;
                            startB->onClick();                                                      // queued AFTER the Stop: both drain in one tick
                            lv->stepEngineTickForTest();                                            // Stop ran, then Start: stopped never observable
                            const uint64_t ts = lv->drainedSeqForTest();
                            lv->syncNowForTest();
                            const bool heldThroughRestart = ts >= lv->stopAckSeqForTest() && lv->enginePlaying() && L::phaseOf(lv->gateForTest()) == L::kPhaseHoldWaitStopped &&
                                                            !lv->isReferenceAudioGatedPlaying();
                            lv->pauseEngineTickForTest(false);
                            for (int i = 0; i < 40; ++i) pump(10);                                  // after 20 held ticks the engine is stopped again, then the hold clears
                            const bool cleared = waitFor([&] { return !lv->enginePlaying() && L::phaseOf(lv->gateForTest()) == L::kPhaseIdle; });
                            TEST("M4B-R6 P1: Stop+Start in one tick (drainedSeq >= stopAck, playing==true in the same word) never clears the hold; it clears after a genuine stop",
                                 waiting && heldThroughRestart && cleared);
                            pump(100);
                        }
                        {   // Round-6 P2-1: burst-post past the ring and past 256: backpressure, never overwritten, the Start is not lost
                            using L = app::LiveHostComponent;
                            auto* stopB = find<juce::Button>(*lv, "Stop");
                            waitFor([&] { return !lv->enginePlaying(); });
                            lv->pauseEngineTickForTest(true);
                            int accepted = 0, rejected = 0;
                            for (int i = 0; i < 600; ++i) (lv->pushVariationForTest(i % 4) ? accepted : rejected)++;
                            const bool startRejectedWhileFull = !lv->postStartForTest();            // ring is full: rejected, nothing overwritten
                            for (int t = 0; t < 8 && lv->drainedSeqForTest() < uint64_t(accepted); ++t) lv->stepEngineTickForTest();   // <=128 per tick
                            const bool startAccepted = lv->postStartForTest();
                            const uint32_t genBefore = lv->restartGenForTest();
                            lv->stepEngineTickForTest();
                            const bool startRan = lv->enginePlaying() && lv->restartGenForTest() != genBefore;
                            lv->pauseEngineTickForTest(false);
                            TEST("M4B-R6 P2-1: burst of 600 posts -> exactly 512 accepted, the rest rejected (no overwrite); a later Start is executed and bumps the restart generation",
                                 accepted == 512 && rejected == 88 && startRejectedWhileFull && lv->drainedSeqForTest() >= 512 && startAccepted && startRan);
                            stopB->onClick();
                            waitFor([&] { return !lv->enginePlaying(); });
                            pump(100);
                        }
                        {   // Round-6 P2-2: Stop + Sync Start arm + chord in ONE tick, positionTicks 0 before and after, playhead > 0
                            auto* startB = find<juce::Button>(*lv, "Start");
                            auto* stopB = find<juce::Button>(*lv, "Stop");
                            auto* syncB = find<juce::Button>(*lv, "Sync Start");
                            lv->setAudioBusActiveForTest(48000.0, true);
                            waitFor([&] { return !lv->enginePlaying(); });
                            lv->pauseEngineTickForTest(true);
                            startB->onClick();
                            lv->stepEngineTickForTest();                                            // playing, position 0
                            for (int k = 0; k < 4; ++k) lv->renderBusForTest(bl.data(), br.data(), 480);
                            const bool advanced = lv->crossfade().playheadFrame() == 4 * 480;
                            const uint32_t gen0 = lv->restartGenForTest();
                            stopB->onClick();
                            syncB->onClick();
                            chord();                                                                // chord is consumed AFTER the commands in the same tick
                            lv->stepEngineTickForTest();
                            const bool still = lv->enginePlaying() && lv->isReferenceAudioGatedPlaying();
                            const bool genBumped = lv->restartGenForTest() != gen0;
                            lv->renderBusForTest(bl.data(), br.data(), 480);
                            const bool reset = lv->crossfade().playheadFrame() == 480;
                            lv->pauseEngineTickForTest(false);
                            TEST("M4B-R6 P2-2: Stop + Sync-Start chord in one tick at position 0 bumps the restart generation and resets the playhead",
                                 advanced && still && genBumped && reset);
                            stopB->onClick();
                            waitFor([&] { return !lv->enginePlaying(); });
                            pump(100);
                        }
                        {   // Round-7 P1-1: style load / output switch must wait until their Stop / Panic has REALLY executed (backlog > 128)
                            using L = app::LiveHostComponent;
                            waitFor([&] { return !lv->enginePlaying() && L::phaseOf(lv->gateForTest()) < L::kPhaseHoldNeedsStop; });
                            auto backlog = [&] {
                                lv->pauseEngineTickForTest(true);
                                bool ok = lv->postStartForTest();
                                for (int i = 0; i < 500; ++i) ok = lv->pushVariationForTest(i % 4) && ok;
                                return ok;
                            };
                            const bool b1 = backlog();                                              // Start (#1) first, 500 variations behind it
                            const uint64_t before = lv->drainedSeqForTest();
                            lv->loadStyleFile(juce::File((convOut / "SYNTH_WALTZ_68.mid").string()));   // posts Stop #502 behind the backlog
                            const bool styleWaited = !lv->enginePlaying() && lv->drainedSeqForTest() >= before + 502;
                            lv->pauseEngineTickForTest(false);
                            pump(100);
                            const bool b2 = backlog();
                            const uint64_t before2 = lv->drainedSeqForTest();
                            lv->switchOutputForTest(-1);                                            // posts Panic behind the backlog
                            const bool outWaited = !lv->enginePlaying() && lv->drainedSeqForTest() >= before2 + 502;
                            lv->pauseEngineTickForTest(false);
                            pump(100);
                            TEST("M4B-R7 P1-1: Style load and output switch run only after their Stop / Panic executed behind a 500-command backlog",
                                 b1 && b2 && styleWaited && outWaited);
                        }
                        {   // Round-7 P1-2: Stop and Panic buttons are never dropped on a completely full ring
                            using L = app::LiveHostComponent;
                            auto* startB = find<juce::Button>(*lv, "Start");
                            auto* stopB = find<juce::Button>(*lv, "Stop");
                            auto* panicB = find<juce::Button>(*lv, "PANIC");
                            auto saturate = [&] { int n = 0; while (lv->pushVariationForTest(n % 4)) ++n; return n; };
                            bool ok = true;
                            for (int which = 0; which < 2; ++which) {
                                waitFor([&] { return !lv->enginePlaying() && L::phaseOf(lv->gateForTest()) < L::kPhaseHoldNeedsStop; });
                                startB->onClick();
                                ok = ok && waitFor([&] { return lv->enginePlaying(); });
                                lv->pauseEngineTickForTest(true);
                                ok = ok && saturate() > 0 && !lv->pushVariationForTest(0);          // ring completely full
                                (which == 0 ? stopB : panicB)->onClick();
                                lv->pauseEngineTickForTest(false);
                                ok = ok && waitFor([&] { return !lv->enginePlaying(); });
                                pump(100);
                            }
                            TEST("M4B-R7 P1-2: Stop and PANIC clicked on a 100%-full command ring still stop playback", ok);
                        }
                        {   // Round-7 P2: PANIC + Sync Start arm + chord in one tick at position 0 restarts the reference like Stop does
                            auto* startB = find<juce::Button>(*lv, "Start");
                            auto* panicB = find<juce::Button>(*lv, "PANIC");
                            auto* syncB = find<juce::Button>(*lv, "Sync Start");
                            lv->setAudioBusActiveForTest(48000.0, true);
                            waitFor([&] { return !lv->enginePlaying(); });
                            lv->pauseEngineTickForTest(true);
                            startB->onClick();
                            lv->stepEngineTickForTest();                                            // playing, position 0
                            for (int k = 0; k < 4; ++k) lv->renderBusForTest(bl.data(), br.data(), 480);
                            const bool advanced = lv->crossfade().playheadFrame() == 4 * 480;
                            const uint32_t gen0 = lv->restartGenForTest();
                            panicB->onClick();
                            syncB->onClick();
                            chord();
                            lv->stepEngineTickForTest();
                            const bool genBumped = lv->restartGenForTest() != gen0;
                            const bool still = lv->enginePlaying();
                            lv->renderBusForTest(bl.data(), br.data(), 480);
                            const bool reset = lv->crossfade().playheadFrame() == 480;
                            lv->pauseEngineTickForTest(false);
                            TEST("M4B-R7 P2: PANIC + Sync-Start chord in one tick at position 0 bumps the restart generation and resets the playhead",
                                 advanced && still && genBumped && reset);
                            find<juce::Button>(*lv, "Stop")->onClick();
                            waitFor([&] { return !lv->enginePlaying(); });
                            pump(100);
                        }
                        {   // Round-8 P1: an urgent Stop / PANIC runs AFTER every command queued before it, even a Start sitting behind >128 commands
                            using L = app::LiveHostComponent;
                            bool ok = true;
                            for (int which = 0; which < 2; ++which) {
                                waitFor([&] { return !lv->enginePlaying() && L::phaseOf(lv->gateForTest()) < L::kPhaseHoldNeedsStop; });
                                lv->pauseEngineTickForTest(true);
                                for (int i = 0; i < 150; ++i) ok = lv->pushVariationForTest(i % 4) && ok;
                                ok = lv->postStartForTest() && ok;                                  // queued Start at ring position 151
                                (which == 0 ? lv->requestUrgentStopForTest() : lv->requestUrgentPanicForTest());
                                for (int t = 0; t < 6; ++t) lv->stepEngineTickForTest();            // ring + urgent request fully drained
                                const bool stoppedAtEnd = !lv->enginePlaying();
                                for (int t = 0; t < 3; ++t) lv->stepEngineTickForTest();
                                ok = ok && stoppedAtEnd && !lv->enginePlaying();                    // and it never restarts afterwards
                                lv->pauseEngineTickForTest(false);
                                pump(100);
                            }
                            TEST("M4B-R8 P1: urgent Stop / PANIC behind a Start queued at position > 128 leaves playback STOPPED (no early stop, no restart)", ok);
                        }
                        {   // Round-8 P2: a later urgent request is never erased by the execution of an earlier one
                            using L = app::LiveHostComponent;
                            waitFor([&] { return !lv->enginePlaying() && L::phaseOf(lv->gateForTest()) < L::kPhaseHoldNeedsStop; });
                            lv->pauseEngineTickForTest(true);
                            bool ok = lv->postStartForTest();
                            lv->stepEngineTickForTest();                                            // playing
                            lv->requestUrgentStopForTest();                                         // #1
                            lv->stepEngineTickForTest();                                            // #1 executed
                            ok = ok && !lv->enginePlaying();
                            ok = lv->postStartForTest() && ok;
                            lv->stepEngineTickForTest();                                            // playing again
                            lv->requestUrgentStopForTest();                                         // #2 arrives after #1 was executed
                            lv->requestUrgentPanicForTest();                                        // and a PANIC alongside it
                            ok = ok && lv->enginePlaying();
                            lv->stepEngineTickForTest();
                            ok = ok && !lv->enginePlaying();
                            lv->pauseEngineTickForTest(false);
                            pump(100);
                            TEST("M4B-R8 P2: a later urgent request is never erased by an earlier one (each runs in its own FIFO place)", ok);
                        }
                        {   // Round-9 Test A: an urgent Stop N followed by a LATER Start N+1: the Start runs after the Stop, playback ends RUNNING
                            using L = app::LiveHostComponent;
                            waitFor([&] { return !lv->enginePlaying() && L::phaseOf(lv->gateForTest()) < L::kPhaseHoldNeedsStop; });
                            lv->pauseEngineTickForTest(true);
                            bool ok = lv->postStartForTest();
                            lv->stepEngineTickForTest();                                            // playing
                            lv->requestUrgentStopForTest();                                         // N
                            ok = lv->postStartForTest() && ok;                                      // N+1
                            for (int t = 0; t < 4; ++t) lv->stepEngineTickForTest();
                            ok = ok && lv->enginePlaying();
                            lv->pauseEngineTickForTest(false);
                            find<juce::Button>(*lv, "Stop")->onClick();
                            waitFor([&] { return !lv->enginePlaying(); });
                            pump(100);
                            TEST("M4B-R9 A: urgent Stop N runs before the later Start N+1, which leaves playback running", ok);
                        }
                        {   // Round-9 Test B (R11: through urgentRing_): a request landing mid-tick, with the normal ring FULL, is kept and runs in order
                            using L = app::LiveHostComponent;
                            waitFor([&] { return !lv->enginePlaying() && L::phaseOf(lv->gateForTest()) < L::kPhaseHoldNeedsStop; });
                            lv->pauseEngineTickForTest(true);                                       // quiesced: no timer tick is running any more
                            bool ok = lv->postStartForTest();
                            lv->stepEngineTickForTest();
                            while (lv->pushVariationForTest(0)) {}                                  // normal ring FULL: urgent requests must use urgentRing_
                            lv->requestUrgentStopForTest();                                         // urgentRing_ entry 1
                            lv->urgentHookForTest([](void* p) { static_cast<app::LiveHostComponent*>(p)->requestUrgentPanicForTest(); }, lv.get());   // entry 2 lands mid-tick
                            lv->stepEngineTickForTest();                                            // drains 128 older commands; neither urgent entry is old enough yet
                            ok = ok && lv->urgentUsedForTest() == 2;                                // the mid-tick request was kept
                            for (int t = 0; t < 3; ++t) lv->stepEngineTickForTest();               // the 512 older commands are now drained; the urgent pair is next
                            for (int i = 0; i < 130; ++i) ok = lv->pushVariationForTest(i % 4) && ok;
                            ok = lv->postStartForTest() && ok;                                      // a Start after both urgent entries
                            int changes = 0; bool prev = lv->enginePlaying();
                            for (int t = 0; t < 12; ++t) { lv->stepEngineTickForTest(); const bool pl = lv->enginePlaying(); if (pl != prev) ++changes; prev = pl; }
                            ok = ok && changes == 2 && lv->enginePlaying() && lv->urgentUsedForTest() == 0;   // stopped by the urgent pair, restarted by the later Start
                            lv->pauseEngineTickForTest(false);
                            find<juce::Button>(*lv, "Stop")->onClick();
                            waitFor([&] { return !lv->enginePlaying(); });
                            pump(100);
                            TEST("M4B-R9 B: a mid-tick urgent request on a full ring goes through urgentRing_, is kept, and runs before the later Start", ok);
                        }
                        {   // Round-10 P2-1: EVERY distinct urgent Stop boundary keeps its exact FIFO place (Stop#1 < Start < Stop#2)
                            using L = app::LiveHostComponent;
                            waitFor([&] { return !lv->enginePlaying() && L::phaseOf(lv->gateForTest()) < L::kPhaseHoldNeedsStop; });
                            lv->pauseEngineTickForTest(true);
                            bool ok = lv->postStartForTest();
                            lv->stepEngineTickForTest();                                            // playing
                            ok = ok && lv->enginePlaying();
                            while (lv->pushVariationForTest(0)) {}                                  // ring completely full
                            lv->requestUrgentStopForTest();                                         // Stop #1 behind a full ring
                            lv->stepEngineTickForTest(); lv->stepEngineTickForTest();               // frees 256 slots
                            for (int i = 0; i < 130; ++i) ok = lv->pushVariationForTest(i % 4) && ok;
                            ok = lv->postStartForTest() && ok;                                      // Start AFTER Stop #1
                            while (lv->pushVariationForTest(1)) {}                                  // refill: ring full again
                            lv->requestUrgentStopForTest();                                         // Stop #2 AFTER the Start
                            int changes = 0; bool prev = lv->enginePlaying();
                            for (int t = 0; t < 12; ++t) { lv->stepEngineTickForTest(); const bool pl = lv->enginePlaying(); if (pl != prev) ++changes; prev = pl; }
                            ok = ok && changes == 3 && !lv->enginePlaying();                         // playing -> Stop#1 -> Start -> Stop#2
                            lv->pauseEngineTickForTest(false);
                            pump(100);
                            TEST("M4B-R10 P2-1: two urgent Stops behind a refilled ring both run, in order around the Start (stop, start, stop)", ok);
                        }
                        {   // Round-11 P1: 64 alternating urgent Stop / PANIC behind a full ring must not exhaust the urgent ring; the LAST Stop still runs
                            using L = app::LiveHostComponent;
                            waitFor([&] { return !lv->enginePlaying() && L::phaseOf(lv->gateForTest()) < L::kPhaseHoldNeedsStop; });
                            lv->pauseEngineTickForTest(true);
                            bool ok = lv->postStartForTest();
                            lv->stepEngineTickForTest();                                            // playing
                            while (lv->pushVariationForTest(0)) {}                                  // ring completely full
                            for (int i = 0; i < 64; ++i) (i % 2 == 0 ? lv->requestUrgentStopForTest() : lv->requestUrgentPanicForTest());
                            lv->stepEngineTickForTest();                                            // drains 128 older commands only
                            ok = lv->postStartForTest() && ok;                                      // a Start AFTER all of those urgent requests
                            while (lv->pushVariationForTest(1)) {}                                  // refill
                            lv->requestUrgentStopForTest();                                         // the final Stop: must never be dropped
                            for (int t = 0; t < 14; ++t) lv->stepEngineTickForTest();
                            ok = ok && !lv->enginePlaying();                                        // ends STOPPED (the Start ran, then the final Stop)
                            lv->pauseEngineTickForTest(false);
                            pump(100);
                            TEST("M4B-R11 P1: 64 alternating Stop/PANIC requests do not saturate the urgent ring; the final Stop is never dropped", ok);
                        }
                        {   // Round-11 P1 (backpressure): at urgentUsed == 62 no normal command is accepted; the last two slots stay for Stop and PANIC
                            using L = app::LiveHostComponent;
                            waitFor([&] { return !lv->enginePlaying() && L::phaseOf(lv->gateForTest()) < L::kPhaseHoldNeedsStop; });
                            lv->pauseEngineTickForTest(true);
                            for (int i = 0; i < 62; ++i) lv->urgentRawForTest(i % 2 == 1);
                            bool ok = lv->urgentUsedForTest() == 62 && !lv->postStartForTest() && !lv->pushVariationForTest(0);   // Start refused by backpressure
                            lv->requestUrgentStopForTest(); lv->requestUrgentPanicForTest();       // newest raw entry is a PANIC: both coalesce or take the reserved slots
                            for (int i = 0; i < 6; ++i) { lv->requestUrgentStopForTest(); lv->requestUrgentPanicForTest(); }
                            ok = ok && lv->urgentUsedForTest() <= 64;                               // never overflows
                            for (int t = 0; t < 3; ++t) lv->stepEngineTickForTest();                // drained: the urgent ring is empty again
                            ok = ok && lv->urgentUsedForTest() == 0 && lv->postStartForTest();       // normal commands accepted again
                            lv->stepEngineTickForTest();
                            ok = ok && lv->enginePlaying();
                            lv->pauseEngineTickForTest(false);
                            find<juce::Button>(*lv, "Stop")->onClick();
                            waitFor([&] { return !lv->enginePlaying(); });
                            pump(100);
                            TEST("M4B-R11 P1: post() backpressures at urgentRing_ >= 62 (Start refused), Stop/PANIC keep their slots, and Start works again once drained", ok);
                        }
                        {   // Round-2 P1-2a: device rate changes after the worker decoded at the old rate, before its result is published
                            lv->crossfade().clearReference();
                            lv->loadReferenceAudioAsync(juce::File(wavp.string()));
                            for (int i = 0; i < 500 && lv->loaderThreadCount() > 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));   // decoded + queued, NOT yet published
                            lv->crossfade().setSampleRate(44100.0);
                            for (int i = 0; i < 150 && lv->crossfade().referenceRate() != 44100; ++i) pump(20);
                            pump(100);
                            TEST("M4B-R2 P1-2a: a stale-rate result is rejected and reloaded at the new device rate",
                                 lv->crossfade().hasReference() && lv->crossfade().referenceRate() == 44100 && lv->loaderThreadCount() == 0);
                            backTo48k();
                        }
                        {   // Round-2 P1-2b: device rate changes while a Style load is pending
                            lv->loadStyleFileAsync(juce::File((convOut / "SYNTH_WALTZ_68.mid").string()));
                            lv->setAudioBusActiveForTest(44100.0, true);
                            for (int i = 0; i < 150 && (lv->loadPending() || lv->crossfade().referenceRate() != 44100); ++i) pump(20);
                            pump(100);
                            TEST("M4B-R2 P1-2b: a rate change during a Style load is reconciled (reference not left muted)",
                                 !lv->loadPending() && lv->crossfade().referenceRate() == 44100 && lv->balanceSlider().isEnabled());
                            backTo48k();
                        }
                        {   // Round-2 P2: unsupported / non-finite device rates keep the bus inactive and the engine rate untouched
                            bool allOk = true;
                            for (double r : {384000.0, 0.0, 1000.0, std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
                                lv->setAudioBusActiveForTest(r, true);
                                allOk = allOk && !lv->audioBusActive() && !lv->balanceSlider().isEnabled() &&
                                        lv->crossfade().sampleRate() == 48000.0 &&
                                        find<juce::Label>(*lv, "Unsupported audio device sample rate") != nullptr;
                            }
                            TEST("M4B-R2 P2: 384 kHz / 0 / 1 kHz / NaN / Inf device rates -> bus inactive, slider disabled, honest label, engine rate unchanged", allOk);
                            backTo48k();
                            TEST("M4B-R2 P2: a valid rate afterwards recovers the bus", lv->audioBusActive() && lv->balanceSlider().isEnabled());
                        }
                        {   // rapid repeated requests coalesce onto ONE worker; the newest wins; everything is reaped
                            lv->crossfade().clearReference();
                            size_t peak = 0;
                            for (int i = 0; i < 200; ++i) {
                                lv->loadReferenceAudioAsync(juce::File((i % 2 ? junk : wavp).string()));
                                peak = std::max(peak, lv->loaderThreadCount());
                                if (i % 10 == 0) pump(1);
                            }
                            lv->loadReferenceAudioAsync(juce::File(wavp.string()));
                            peak = std::max(peak, lv->loaderThreadCount());
                            for (int i = 0; i < 200 && lv->loaderThreadCount() > 0; ++i) { pump(10); peak = std::max(peak, lv->loaderThreadCount()); }
                            pump(100);
                            TEST("M4 preview: 201 rapid reference requests never exceed one worker thread", peak <= 1);
                            TEST("M4 preview: the newest of the rapid requests wins and the worker is gone afterwards",
                                 lv->crossfade().hasReference() && lv->referenceLabelText().contains("ref_m4.wav") && lv->loaderThreadCount() == 0);
                        }
                        for (int i = 0; i < 50; ++i) lv->loadReferenceAudioAsync(juce::File(wavp.string()));
                        lv->loadReferenceAudioAsync(juce::File(wavp.string()));
                        lv->setAudioBusActiveForTest(44100.0, true);                      // a rate-change reload is also in flight
                        lv.reset();                                                       // destruction mid-load cancels, joins and drops the result
                        pump(200);
                        TEST("M4 preview: destruction mid-reference-load (with a burst queued) is safe and joins its worker", true);
                    }
                }
            }

            // Codex C2: opening another Style while edits are unwritten asks Save / Discard / Cancel; Cancel keeps it all
            st.styleOp().setSelectedId(6);   // Tempo
            st.styleValue().setText("99");
            click(pg, "Apply");
            st.openStyle(juce::File(sty.string()));
            TEST("C2 studio: open with unwritten edits -> asks first, nothing replaced", st.unsavedPromptShown() &&
                 st.styleModel().style().tempo_bpm == 99 && st.styleStatus().contains("not written yet") &&
                 find<juce::Button>(pg, "Discard Edits and Open") && find<juce::Button>(pg, "Discard Edits and Open")->isVisible());
            st.resolveUnsavedStyle(app::StudioComponent::UnsavedChoice::Cancel);
            TEST("C2 studio: Cancel keeps the Style, its edits and its undo", !st.unsavedPromptShown() && st.styleModel().style().tempo_bpm == 99 &&
                 st.styleModel().undoLabel() == "Tempo" && st.styleModel().dirty() && !find<juce::Button>(pg, "Discard Edits and Open")->isVisible());
            st.openStyle(juce::File(sty.string()));
            const bool escHandled = st.unsavedPromptShown() && st.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
            TEST("BL-A9 studio: Esc on the unsaved-Style prompt is Cancel: Style, edits and undo kept", escHandled && !st.unsavedPromptShown() &&
                 st.styleModel().style().tempo_bpm == 99 && st.styleModel().undoLabel() == "Tempo" && st.styleModel().dirty() &&
                 !find<juce::Button>(pg, "Discard Edits and Open")->isVisible());
            TEST("BL-A9 studio: Esc with no prompt shown is not taken (nothing to cancel)", !st.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)));
            st.openStyle(juce::File(sty.string()));
            st.resolveUnsavedStyle(app::StudioComponent::UnsavedChoice::Save, juce::File((root / "kept.uasf").string()));
            const bool openWaits = st.styleModel().dirty() && st.styleModel().style().tempo_bpm == 99 && !st.jobList().empty() &&   // not reloaded yet
                                   st.jobList().back().type == "Style as UASF";   // the job may be finished, but not landed (message thread)
            waitIdle(10000);
            pump(100);
            TEST("D33 P2 studio: Save-before-open runs as an export job; the other Style opens only after it is Done", openWaits);
            TEST("C2 studio: Save writes the edits first, then opens the other Style", fs::is_regular_file(root / "kept.uasf") &&
                 !st.unsavedPromptShown() && fs::equivalent(st.styleModel().path(), sty) && !st.styleModel().dirty());
            st.styleValue().setText("98");
            click(pg, "Apply");
            st.openStyle(juce::File((root / "kept.uasf").string()));
            st.resolveUnsavedStyle(app::StudioComponent::UnsavedChoice::Discard);
            TEST("C2 studio: Discard opens the other Style", fs::equivalent(st.styleModel().path(), root / "kept.uasf") && st.styleModel().style().tempo_bpm == 99);
            st.styleValue().setText("97");
            click(pg, "Apply");
            st.openStyle(juce::File(sty.string()));
            st.resolveUnsavedStyle(app::StudioComponent::UnsavedChoice::Save, juce::File((root / "kept.uasf").string()));   // exists: refused
            waitIdle(10000);
            pump(100);
            TEST("D33 P2 studio: a failed Save-before-open opens nothing; the edits stay and the page asks again", st.unsavedPromptShown() &&
                 fs::equivalent(st.styleModel().path(), root / "kept.uasf") && st.styleModel().dirty() && st.styleModel().style().tempo_bpm == 97 &&
                 st.styleStatus().contains("not written yet"));
            st.resolveUnsavedStyle(app::StudioComponent::UnsavedChoice::Cancel);
            st.styleUndo();   // back to kept.uasf as opened

            // Codex C3: an invalid Style is refused for editing with the validator message; the open one stays
            {
                uasf::UasfDeserializer des;
                auto bad = des.deserializeFromFile((root / "kept.uasf").string());
                bad.style.sections[0].beats_per_bar = 0;
                uasf::UasfSerializer ser;
                const auto b = ser.serialize(bad.style);
                std::ofstream(root / "invalid.uasf", std::ios::binary).write(reinterpret_cast<const char*>(b.data.data()), std::streamsize(b.data.size()));
            }
            st.openStyle(juce::File((root / "invalid.uasf").string()));
            TEST("C3 studio: invalid Style not editable, validator named, the open Style unchanged",
                 st.styleStatus().startsWith("Not editable") && st.styleStatus().contains("UASF validator") && fs::equivalent(st.styleModel().path(), root / "kept.uasf"));

            // a job that runs until it is cancelled (its writer polls the job's cancel check)
            auto slowJob = [](fs::path dest) {
                jobs::ExportSpec slow;
                slow.type = "test: runs until cancelled";
                slow.dest = std::move(dest);
                slow.write = [](const fs::path& out, const std::function<bool(double)>& progress) {
                    fs::create_directories(out);
                    while (progress(0.5)) std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    return jobs::WriteResult{"stopped: cancelled", ""};
                };
                return slow;
            };
            phase("studio: quit while work runs");
            {   // Quit while work runs (export jobs, Library Manager scans/reports): Wait / Cancel Jobs and Quit / Keep Working
                using W = app::StudioComponent::WorkChoice;
                using EJ = app::StudioComponent::ExportJob;
                auto job = [&](uint64_t id) { for (const auto& j : st.jobList()) if (j.id == id) return j; return jobs::JobState{}; };
                int wq = 0;
                auto wfn = [&wq] { ++wq; };
                auto& io = st.page(D::ImportExport);
                st.manager().openLibrary('A', juce::File((root / "Mine.KST").string()));
                TEST("quit: a library scan running counts as busy", st.busy() && st.manager().busy());
                TEST("quit: work running -> deferred, the job page asks Wait / Cancel Jobs and Quit / Keep Working",
                     !st.requestQuit(wfn) && wq == 0 && st.workPromptShown() && st.domain() == D::ImportExport &&
                     find<juce::Button>(io, "Wait, then Quit")->isVisible() && find<juce::Button>(io, "Cancel Jobs and Quit")->isVisible() &&
                     find<juce::Button>(io, "Keep Working")->isVisible());
                // BL-A9: Esc on the prompt is its safe choice, Keep Working (the same path as the button)
                TEST("quit: Esc on the running-work prompt is handled", st.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)));
                waitIdle(5000);
                pump(200);
                TEST("quit: Keep Working aborts the quit; the work still finishes", wq == 0 && !st.workPromptShown() && !st.busy() &&
                     !find<juce::Button>(io, "Keep Working")->isVisible());
                st.manager().openLibrary('A', juce::File((root / "Mine.KST").string()));
                st.requestQuit(wfn);
                st.resolveRunningWork(W::Wait);
                TEST("quit: Wait does not quit while the work runs", wq == 0 && st.workPromptShown());
                waitIdle(5000);
                pump(300);
                TEST("quit: Wait quits once the work has finished", wq == 1 && !st.workPromptShown() && st.manager().headerText('A').contains("2 items"));
                // a job that runs until it is cancelled, and a job queued behind it
                const auto j1 = st.manager().enqueueJob(slowJob(root / "quit-slow"), {});
                const auto j2 = st.exportJob(EJ::SoundPackage, juce::File((root / "quit-pkg2").string()));
                pump(100);
                TEST("quit: export jobs running or queued -> deferred", j1 > 0 && j2 > 0 && job(j1).phase == jobs::Phase::Run &&
                     job(j2).phase == jobs::Phase::Queued && !st.requestQuit(wfn) && wq == 1);
                st.resolveRunningWork(W::CancelJobsAndQuit);
                TEST("quit: Cancel Jobs and Quit waits for the jobs to stop", wq == 1);
                waitIdle(30000);
                pump(300);
                TEST("quit: Cancel Jobs and Quit cancels every job, then quits", wq == 2 && !st.workPromptShown() &&
                     job(j1).phase == jobs::Phase::Cancelled && job(j2).phase == jobs::Phase::Cancelled);
                {   // leftover banner: read-only listing of the last output folder, on launch and on page open; nothing deleted
                    app::StudioComponent again([] {});
                    const bool idleAtOnce = !again.busy() && !again.manager().computing();   // before any pump: as the app's quit sees it
                    settleLeftovers(again);
                    TEST("quit guard: a new Studio with nothing started is idle at once (no Library Manager report counted, #43 gate D note 1)",
                         idleAtOnce);
                    TEST("leftovers: on launch a banner lists NAME.INCOMPLETE in the last output folder", again.leftoverText().contains("quit-slow.INCOMPLETE") &&
                         again.leftoverText().contains(juce::String(root.string())) && again.leftoverText().contains("Nothing is deleted"));
                    fs::create_directories(root / "old.INCOMPLETE.stale-20260101T000000Z");
                    again.showDomain(D::Validation);
                    TEST("leftovers r2#2: opening a page lists leftovers on a worker, not inside showDomain", again.leftoversChecking());
                    settleLeftovers(again);
                    TEST("leftovers: opening a page lists a moved-aside .stale- folder too", again.leftoverText().contains("old.INCOMPLETE.stale-20260101T000000Z"));
                    TEST("leftovers: the listing changes nothing", fs::is_directory(root / "quit-slow.INCOMPLETE") &&
                         fs::is_directory(root / "old.INCOMPLETE.stale-20260101T000000Z"));
                    {   // #43 gate D note 2: a job running in this process is being written, not left over
                        const auto rs = st.manager().enqueueJob(slowJob(root / "run-slow"), {});
                        for (int i = 0; i < 250 && !fs::exists(root / "run-slow.INCOMPLETE"); ++i) pump(20);
                        again.showDomain(D::ImportExport);
                        settleLeftovers(again);
                        TEST("leftovers: a running job's own NAME.INCOMPLETE is not listed; the others still are (#43 gate D note 2)",
                             fs::is_directory(root / "run-slow.INCOMPLETE") && !again.leftoverText().contains("run-slow.INCOMPLETE") &&
                             again.leftoverText().contains("quit-slow.INCOMPLETE"));
                        st.selectJob(rs);
                        st.cancelJob();
                        waitIdle(5000);
                        pump(100);
                        again.showDomain(D::Validation);
                        settleLeftovers(again);
                        TEST("leftovers: once that job is cancelled its NAME.INCOMPLETE is listed", again.leftoverText().contains("run-slow.INCOMPLETE"));
                        fs::remove_all(root / "run-slow.INCOMPLETE");   // the test's own cleanup (the app never deletes)
                    }
                    const auto rec = stateDir / "last-output-folder.txt";
                    const auto keep = juce::File(rec.string()).loadFileAsString();
                    fs::create_directories(root / "clean-out");
                    juce::File(rec.string()).replaceWithText(juce::String((root / "clean-out").string()));
                    again.showDomain(D::ImportExport);
                    settleLeftovers(again);
                    TEST("leftovers: no banner when the last output folder has none", again.leftoverText().isEmpty());
                    juce::File(rec.string()).replaceWithText(keep);
                    fs::remove_all(root / "old.INCOMPLETE.stale-20260101T000000Z");
                }
                {   // a studio closed while a job runs: the job is cancelled, its `done` is never called, nothing published
                    bool landed = false;
                    auto tmp = std::make_unique<app::StudioComponent>([] {});
                    tmp->manager().enqueueJob(slowJob(root / "destroyed-slow"), [&landed](const jobs::JobState&) { landed = true; });
                    pump(50);
                    tmp.reset();
                    pump(300);
                    TEST("closing the studio during a job: no crash, its done not called, nothing published", !landed && !fs::exists(root / "destroyed-slow"));
                }
                TEST("quit: a cancelled job leaves only NAME.INCOMPLETE, nothing published (D17)", !fs::exists(root / "quit-slow") &&
                     fs::is_directory(root / "quit-slow.INCOMPLETE") && !fs::exists(root / "quit-pkg2") && !fs::exists(root / "quit-pkg2.INCOMPLETE"));
                TEST("quit: idle -> quits at once, no work prompt", !st.busy() && st.requestQuit(wfn) && wq == 3 && !st.workPromptShown());
                const int listTop = st.jobListTop();   // the job list starts right under the job picker while the prompt is hidden
                // Codex P1-a: a KST backup (Sounds & Resources, its own thread) counts as running work
                st.resources().startBackup(juce::File((root / "Mine.KST").string()), juce::File((root / "quit-backup").string()));
                TEST("quit: a KST backup running counts as busy and defers the quit (Codex P1-a)", st.busy() && !st.requestQuit(wfn) && wq == 3 &&
                     st.workPromptShown() && find<juce::Label>(io, "Still running:") && find<juce::Label>(io, "Still running:")->getText().contains("KST backup"));
                TEST("quit: the prompt's two rows take space only while it shows", st.jobListTop() == listTop + 2 * (28 + 6));
                st.resolveRunningWork(W::Wait);
                TEST("quit: Wait does not quit while the backup runs", wq == 3);
                waitIdle(10000);
                pump(300);
                TEST("quit: Wait lets the backup finish and publish, then quits", wq == 4 && !st.resources().backingUp() && fs::is_directory(root / "quit-backup"));
                TEST("quit: the hidden prompt takes no rows again", st.jobListTop() == listTop);
                st.setValidationTarget(juce::File());   // the quit jobs' output is not a target the Validation checks below expect
            }

            phase("studio: app quit");
            // App quit (Cmd-Q / menu Quit / main window close): clean quits at once; unwritten edits ask first, Cancel aborts
            int quits = 0;
            auto quitFn = [&quits] { ++quits; };
            TEST("quit: no unwritten edits -> quits at once, no prompt", !st.styleModel().dirty() && st.requestQuit(quitFn) && quits == 1 &&
                 !st.unsavedPromptShown());
            st.styleOp().setSelectedId(6);   // Tempo
            st.styleValue().setText("96");
            click(pg, "Apply");
            st.showDomain(D::Validation);
            TEST("quit: unwritten edits -> deferred, the Style page asks", !st.requestQuit(quitFn) && quits == 1 && st.unsavedPromptShown() &&
                 st.domain() == D::StyleStudio && find<juce::Button>(pg, "Discard Edits and Quit") &&
                 find<juce::Button>(pg, "Discard Edits and Quit")->isVisible() && st.styleStatus().contains("Quit AI Arranger"));
            st.resolveUnsavedStyle(app::StudioComponent::UnsavedChoice::Cancel);
            TEST("quit: Cancel aborts the quit; edits and undo stay", quits == 1 && !st.unsavedPromptShown() && st.styleModel().dirty() &&
                 st.styleModel().style().tempo_bpm == 96 && st.styleModel().undoLabel() == "Tempo");
            st.requestQuit(quitFn);
            const bool quitEsc = st.unsavedPromptShown() && st.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
            pump(100);
            TEST("BL-A9 quit: Esc on the unsaved-Style quit prompt is Cancel: no quit, edits and undo stay", quitEsc && quits == 1 &&
                 !st.unsavedPromptShown() && st.styleModel().dirty() && st.styleModel().style().tempo_bpm == 96 && st.styleModel().undoLabel() == "Tempo");
            st.requestQuit(quitFn);
            st.resolveUnsavedStyle(app::StudioComponent::UnsavedChoice::Save, juce::File((root / "quit-save.uasf").string()));
            const bool quitWaits = quits == 1 && st.styleModel().dirty() && st.busy();
            waitIdle(10000);
            pump(300);
            TEST("D33 P2 quit: Save-before-quit runs as an export job; the quit waits for it", quitWaits);
            TEST("quit: Save writes the edits, then quits", quits == 2 && fs::is_regular_file(root / "quit-save.uasf") && !st.styleModel().dirty());
            st.styleValue().setText("95");
            click(pg, "Apply");
            st.requestQuit(quitFn);
            TEST("quit: still deferred before a choice", quits == 2);
            st.resolveUnsavedStyle(app::StudioComponent::UnsavedChoice::Discard);
            TEST("quit: Discard quits", quits == 3 && !st.unsavedPromptShown());
            {   // Codex P1-b: an export starts while the Style prompt shows; Save or Discard then goes through the work guard
                using W = app::StudioComponent::WorkChoice;
                st.requestQuit(quitFn);   // the Style is still unwritten (Discard above quit without reloading it)
                const auto s1 = st.manager().enqueueJob(slowJob(root / "quit-slow2"), {});
                pump(100);
                st.resolveUnsavedStyle(app::StudioComponent::UnsavedChoice::Discard);
                TEST("quit: Discard while an export runs does not quit mid-job; the work prompt asks (Codex P1-b)", s1 > 0 && quits == 3 &&
                     st.workPromptShown() && !st.unsavedPromptShown() && st.domain() == D::ImportExport);
                st.resolveRunningWork(W::CancelJobsAndQuit);
                waitIdle(10000);
                pump(300);
                TEST("quit: after Discard, Cancel Jobs and Quit quits without asking about the Style again", quits == 4 && !st.unsavedPromptShown() &&
                     !st.workPromptShown() && !fs::exists(root / "quit-slow2"));
                st.requestQuit(quitFn);
                const auto s2 = st.manager().enqueueJob(slowJob(root / "quit-slow3"), {});
                pump(100);
                st.resolveUnsavedStyle(app::StudioComponent::UnsavedChoice::Save, juce::File((root / "quit-save2.uasf").string()));
                TEST("quit: Save while an export runs: the work prompt asks (the save job queues behind it)", quits == 4 &&
                     st.workPromptShown() && !st.unsavedPromptShown());
                st.resolveRunningWork(W::KeepWorking);
                st.selectJob(s2);
                st.cancelJob();
                waitIdle(10000);
                pump(100);
                TEST("quit: Save while an export runs writes the Style once the queue reaches it", quits == 4 &&
                     fs::is_regular_file(root / "quit-save2.uasf") && !st.styleModel().dirty() && !st.unsavedPromptShown());
                TEST("quit: Keep Working aborts; nothing running and the Style written -> the next quit is immediate", quits == 4 && !st.busy() &&
                     st.requestQuit(quitFn) && quits == 5);
            }
            {   // D33 P1: a Save or Discard chosen for a quit holds for the Style as it was then; an edit after it asks again
                using W = app::StudioComponent::WorkChoice;
                using U = app::StudioComponent::UnsavedChoice;
                auto edit = [&](const char* bpm) {
                    st.showDomain(D::StyleStudio);
                    st.styleOp().setSelectedId(6);   // Tempo
                    st.styleValue().setText(bpm);
                    click(pg, "Apply");
                };
                edit("94");
                st.requestQuit(quitFn);
                const auto d1 = st.manager().enqueueJob(slowJob(root / "d33-slow1"), {});
                pump(100);
                st.resolveUnsavedStyle(U::Discard);
                st.resolveRunningWork(W::Wait);
                edit("93");                 // after the Discard, while the quit waits for the job
                st.requestQuit(quitFn);     // a repeated Quit while waiting stays one pending quit
                st.selectJob(d1);
                st.cancelJob();
                waitIdle(10000);
                pump(300);
                TEST("D33 P1 quit: Discard, Wait, then an edit: no quit, the Style page asks again", quits == 5 && st.unsavedPromptShown() &&
                     st.styleModel().dirty() && st.styleModel().style().tempo_bpm == 93);
                st.resolveUnsavedStyle(U::Discard);
                TEST("D33 P1 quit: Discard of the Style as shown then quits once", quits == 6 && !st.unsavedPromptShown() && !st.workPromptShown());
                st.requestQuit(quitFn);   // still unwritten (tempo 93)
                const auto d2 = st.manager().enqueueJob(slowJob(root / "d33-slow2"), {});
                pump(100);
                st.resolveUnsavedStyle(U::Save, juce::File((root / "d33-save.uasf").string()));
                st.resolveRunningWork(W::Wait);
                edit("92");                 // after the Save was chosen, while waiting
                st.selectJob(d2);
                st.cancelJob();
                waitIdle(10000);
                pump(300);
                uasf::UasfDeserializer des;
                const auto saved = des.deserializeFromFile((root / "d33-save.uasf").string());
                TEST("D33 P1 quit: Save, Wait, then an edit: the file holds the Style as saved, no quit, the page asks again", quits == 6 &&
                     saved.success && saved.style.tempo_bpm == 93 && st.unsavedPromptShown() && st.styleModel().dirty() &&
                     st.styleModel().style().tempo_bpm == 92);
                st.resolveUnsavedStyle(U::Cancel);
                st.styleUndo();   // back to tempo 93, the state written
                TEST("D33 P1 quit: undo back to the saved state: nothing unwritten, the quit is immediate", !st.styleModel().dirty() &&
                     st.requestQuit(quitFn) && quits == 7);
                edit("91");
                st.requestQuit(quitFn);
                st.resolveUnsavedStyle(U::Save, juce::File((root / "d33-save.uasf").string()));   // exists: the save job fails
                waitIdle(10000);
                pump(300);
                TEST("D33 P1 quit: a failed Save never quits; the Style stays unwritten and the page asks again", quits == 7 &&
                     st.unsavedPromptShown() && st.styleModel().dirty() && !st.jobList().empty() &&
                     st.jobList().back().reason.find("already exists") != std::string::npos);
                st.resolveUnsavedStyle(U::Cancel);
                st.styleUndo();
                TEST("D33 P1 quit: Cancel then undo: clean again", !st.styleModel().dirty() && quits == 7);
                {   // UX rev 3 / D29: the new Cmd-Z path must not worsen the stale Discard decision (same bytes check as the Undo button)
                    const juce::KeyPress cmdZ('z', juce::ModifierKeys::commandModifier, 0);
                    edit("88");
                    edit("89");
                    st.requestQuit(quitFn);
                    // own folder: its cancelled NAME.INCOMPLETE must not join the shared folder's leftover list, which the banner cuts at
                    // 4 names and a later check reads (#43 gate D e); CI failed on it when this sat in `root`
                    fs::create_directories(root / "d29-keys");
                    const auto d3 = st.manager().enqueueJob(slowJob(root / "d29-keys" / "slow"), {});
                    pump(100);
                    st.resolveUnsavedStyle(U::Discard);
                    st.resolveRunningWork(W::Wait);
                    st.showDomain(D::StyleStudio);
                    // the native menu command path (Codex r3 P2): active Studio with no focused text field goes to the Style page
                    st.setVisible(true);
                    ai_arranger::app::StudioMenu cmdMenu([&st] { return &st; }, [&st] { return &st; }, [] { return nullptr; },
                                                         [&st] { return &st; });
                    const bool took = cmdMenu.commands().invokeDirectly(ai_arranger::app::StudioMenu::kUndo, false);
                    st.selectJob(d3);
                    st.cancelJob();
                    waitIdle(10000);
                    pump(300);
                    TEST("D29 keys: Discard, Wait, then Cmd-Z: no quit, the Style page asks again (decision not reused)", took && quits == 7 &&
                         st.unsavedPromptShown() && st.styleModel().dirty() && st.styleModel().style().tempo_bpm == 88);
                    st.resolveUnsavedStyle(U::Cancel);
                    st.styleUndo();
                    TEST("D29 keys: Cancel then undo: clean again, still no quit", !st.styleModel().dirty() && quits == 7);
                }
                {   // Codex F2: a deferred Save-before-open never replaces a Style opened meanwhile
                    const auto a = st.styleModel().path();
                    edit("90");
                    const auto f2 = st.manager().enqueueJob(slowJob(root / "f2-slow"), {});
                    pump(100);
                    st.openStyle(juce::File(sty.string()));   // B: asks; Save queues behind the slow job
                    st.resolveUnsavedStyle(U::Save, juce::File((root / "f2-save.uasf").string()));
                    st.styleUndo();                             // back to clean
                    st.openStyle(juce::File((root / "gate53.uasf").string()));   // C opens at once (nothing unwritten)
                    const bool cOpen = fs::equivalent(st.styleModel().path(), root / "gate53.uasf");
                    st.selectJob(f2);
                    st.cancelJob();
                    waitIdle(10000);
                    pump(300);
                    TEST("Codex F2 studio: the earlier Save-before-open lands without replacing the Style opened meanwhile", !fs::equivalent(a, root / "gate53.uasf") &&
                         cOpen && fs::equivalent(st.styleModel().path(), root / "gate53.uasf") && !st.unsavedPromptShown() &&
                         fs::is_regular_file(root / "f2-save.uasf") && !st.styleModel().dirty());
                }
                for (const char* n : {"d33-slow1.INCOMPLETE", "d33-slow2.INCOMPLETE", "f2-slow.INCOMPLETE"}) fs::remove_all(root / n);   // the test's own cleanup (the app never deletes)
            }
            {
                app::LiveHostComponent h;
                int hq = 0;
                h.confirmQuit([&hq] { ++hq; });
                TEST("quit: the live host quits at once when no Studio window is open", hq == 1);
            }
            phase("studio: standalone window quit");
            {   // the standalone Sounds & Resources window's work goes through the same quit prompt (not cancelled silently)
                using W = app::StudioComponent::WorkChoice;
                // Owner gate A/B: the sources' SHA-256 manifest before and after each choice, and the output folder's listing
                auto manifest = [](const fs::path& dir) {
                    std::map<std::string, std::string> m;
                    for (const auto& e : fs::recursive_directory_iterator(dir)) {
                        if (!e.is_regular_file()) continue;
                        bool c = false;
                        std::string err;
                        m[fs::relative(e.path(), dir).string()] = media::detail::sha256File(e.path(), [](size_t) { return true; }, &c, &err);
                    }
                    return m;
                };
                auto outputs = [&](const std::string& name) {   // every entry NAME* in root
                    std::vector<std::string> r;
                    for (const auto& e : fs::directory_iterator(root)) if (e.path().filename().string().rfind(name, 0) == 0) r.push_back(e.path().filename().string());
                    std::sort(r.begin(), r.end());
                    return r;
                };
                auto evidence = [&](const char* choice, const std::string& name, const fs::path& src, const std::map<std::string, std::string>& before) {
                    const auto after = manifest(src);
                    std::printf("  evidence: %s: source %s: %zu files, SHA-256 manifest %s; outputs %s*:", choice, src.filename().c_str(), after.size(),
                                after == before ? "unchanged" : "CHANGED", name.c_str());
                    for (const auto& o : outputs(name)) std::printf(" %s", o.c_str());
                    std::printf("\n");
                    for (const auto& [f, h] : after) std::printf("  evidence:   %s  %s\n", h.substr(0, 16).c_str(), f.c_str());
                    std::fflush(stdout);
                    std::system(("ls -la '" + root.string() + "' | grep -E ' " + name + "' | sed 's/^/  evidence:   /'").c_str());
                    for (const auto& o : outputs(name))
                        std::system(("ls -la '" + (root / o).string() + "' | sed 's/^/  evidence:     " + o + ": /'").c_str());
                    return after == before;
                };
                app::LiveHostComponent h;
                find<juce::Button>(h, "Sound Tools...")->onClick();
                auto* rw = h.resources();
                int hq = 0;
                const auto mineBefore = manifest(root / "Mine.KST");
                rw->startBackup(juce::File((root / "Mine.KST").string()), juce::File((root / "host-backup").string()));
                h.confirmQuit([&hq] { ++hq; });
                auto* hs = h.studio();
                TEST("quit: a backup in the standalone Sounds & Resources window defers the app quit; the Studio asks", rw->busy() && hq == 0 && hs &&
                     hs->workPromptShown() && find<juce::Label>(hs->page(D::ImportExport), "Still running:") &&
                     find<juce::Label>(hs->page(D::ImportExport), "Still running:")->getText().contains("Sounds & Resources"));
                TEST("quit: the first prompt of a Studio made by the quit lists only real work, no Library Manager (#43 gate D note 1)",
                     hs && !find<juce::Label>(hs->page(D::ImportExport), "Still running:")->getText().contains("Library Manager"));
                hs->resolveRunningWork(W::Wait);
                for (int i = 0; i < 500 && hq == 0; ++i) pump(20);
                TEST("quit: Wait lets that backup finish and publish, then quits", hq == 1 && !rw->busy() && fs::is_directory(root / "host-backup"));
                TEST("quit: Wait: the final backup published with its report, no NAME.INCOMPLETE, the source unchanged (SHA-256 manifest)",
                     evidence("Wait", "host-backup", root / "Mine.KST", mineBefore) && !fs::exists(root / "host-backup.INCOMPLETE") &&
                     fs::is_regular_file(root / "host-backup.export.md") && media::verifyBackup(root / "host-backup").empty());
                fs::create_directories(root / "bigkst2/PCM");
                { std::ofstream big(root / "bigkst2/PCM/RAM01.PCM", std::ios::binary); std::string mb(1 << 20, 'p'); for (int i = 0; i < 128; ++i) big << mb; }
                put(root / "bigkst2/PCM/RAM02.PCM", "second source file");
                const auto bigBefore = manifest(root / "bigkst2");
                {   // closing (hiding) the Sounds & Resources window does not cancel its backup
                    auto* win = dynamic_cast<juce::DocumentWindow*>(rw->getTopLevelComponent());
                    rw->startBackup(juce::File((root / "bigkst2").string()), juce::File((root / "host-backup3").string()));
                    if (win) win->closeButtonPressed();
                    TEST("closing the Sounds & Resources window hides it; its backup keeps running", win && !win->isVisible() && rw->busy());
                    for (int i = 0; i < 1500 && rw->busy(); ++i) pump(20);
                    TEST("the hidden window's backup finishes and publishes (not cancelled)", !rw->busy() && fs::is_directory(root / "host-backup3") &&
                         rw->lastBackupJob().phase == jobs::Phase::Done && hq == 1 && !fs::exists(root / "host-backup3.INCOMPLETE") &&
                         manifest(root / "bigkst2") == bigBefore);
                    fs::remove_all(root / "host-backup3");
                }
                rw->startBackup(juce::File((root / "bigkst2").string()), juce::File((root / "host-backup2").string()));
                h.confirmQuit([&hq] { ++hq; });
                TEST("quit: again deferred while the standalone window backs up", hq == 1 && hs->workPromptShown());
                // the checks below run without pumping the message loop, so the backup cannot land between them
                h.confirmQuit([&hq] { ++hq; });
                TEST("quit: a second quit while the prompt shows changes nothing (one prompt, no quit)", hq == 1 && hs->workPromptShown() && rw->busy());
                hs->resolveRunningWork(W::KeepWorking);
                TEST("quit: Keep Working closes the prompt; the standalone backup keeps running", hq == 1 && !hs->workPromptShown() && rw->busy());
                h.confirmQuit([&hq] { ++hq; });
                TEST("quit: quitting again after Keep Working asks again", hq == 1 && hs->workPromptShown());
                hs->resolveRunningWork(W::KeepWorking);
                for (int i = 0; i < 1500 && rw->busy(); ++i) pump(20);
                pump(300);
                TEST("quit: Keep Working: the job continues and publishes normally; no quit; no NAME.INCOMPLETE; the source unchanged",
                     hq == 1 && !rw->busy() && rw->lastBackupJob().phase == jobs::Phase::Done && !hs->workPromptShown() &&
                     evidence("Keep Working", "host-backup2", root / "bigkst2", bigBefore) && fs::is_directory(root / "host-backup2") &&
                     !fs::exists(root / "host-backup2.INCOMPLETE") && media::verifyBackup(root / "host-backup2").empty());
                rw->startBackup(juce::File((root / "bigkst2").string()), juce::File((root / "host-backup5").string()));
                h.confirmQuit([&hq] { ++hq; });
                hs->resolveRunningWork(W::CancelJobsAndQuit);
                for (int i = 0; i < 500 && hq == 1; ++i) pump(20);
                TEST("quit: Cancel Jobs and Quit cancels that backup, then quits; nothing published", hq == 2 && !rw->busy() &&
                     rw->kstText().contains("cancelled") && !fs::exists(root / "host-backup5"));
                {
                    const auto left = outputs("host-backup5");   // the cancelled job's NAME.INCOMPLETE if it had started writing; never a NAME
                    TEST("quit: Cancel: only NAME.INCOMPLETE may remain (never deleted, never published), the source unchanged (SHA-256 manifest)",
                         evidence("Cancel Jobs and Quit", "host-backup5", root / "bigkst2", bigBefore) &&
                         std::all_of(left.begin(), left.end(), [](const std::string& n) { return n == "host-backup5.INCOMPLETE"; }) &&
                         rw->lastBackupJob().phase == jobs::Phase::Cancelled);
                }
                pump(300);
                TEST("quit: that quit ran exactly once", hq == 2);
                {   // #43 gate D e: a backup in the Sounds & Resources window (its own JobRunner), cancelled: the next launch's banner lists
                    // it, and a later Studio job elsewhere hides neither it nor the Studio's own leftovers
                    const auto b6 = root / "res-out" / "host-backup6";
                    rw->startBackup(juce::File((root / "bigkst2").string()), juce::File(b6.string()));
                    for (int i = 0; i < 500 && !fs::exists(b6.string() + ".INCOMPLETE"); ++i) pump(10);
                    {
                        app::StudioComponent s([] {});
                        settleLeftovers(s);
                        TEST("leftovers: the running Sounds & Resources backup's own NAME.INCOMPLETE is not listed (#43 gate D note 2)",
                             rw->busy() && fs::is_directory(b6.string() + ".INCOMPLETE") && !s.leftoverText().contains("host-backup6.INCOMPLETE"));
                    }
                    rw->cancelJobs();
                    for (int i = 0; i < 500 && rw->busy(); ++i) pump(20);
                    std::ifstream kept(root / "kept.uasf", std::ios::binary);   // a real UASF: the job parses what it publishes (D33 P2)
                    hs->manager().enqueueJob(jobs::styleUasf("later", {std::istreambuf_iterator<char>(kept), {}}, root / "later-out" / "later.uasf"), {});
                    for (int i = 0; i < 500 && !fs::exists(root / "later-out" / "later.uasf"); ++i) pump(20);
                    app::StudioComponent s([] {});   // as on the next launch
                    settleLeftovers(s);
                    TEST("leftovers: a cancelled Sounds & Resources window backup is listed on the next launch, after a later Studio job "
                         "elsewhere; the Studio's own leftovers too (#43 gate D e)",
                         fs::is_directory(b6.string() + ".INCOMPLETE") && !fs::exists(b6) && fs::is_regular_file(root / "later-out" / "later.uasf") &&
                         s.leftoverText().contains("host-backup6.INCOMPLETE") && s.leftoverText().contains(juce::String((root / "res-out").string())) &&
                         s.leftoverText().contains("quit-slow.INCOMPLETE"));
                }
                rw->startBackup(juce::File((root / "bigkst2").string()), juce::File((root / "host-backup4").string()));
                h.confirmQuit([&hq] { ++hq; });
                hs->resolveRunningWork(W::Wait);
                h.confirmQuit([&hq] { ++hq; });
                TEST("quit: quitting again during Wait keeps waiting (no second prompt, no early quit)", hq == 2 && rw->busy() &&
                     hs->workPromptShown());
                for (int i = 0; i < 1500 && hq == 2; ++i) pump(20);
                pump(300);
                TEST("quit: the Wait finishes the backup, publishes it and quits exactly once", hq == 3 && !rw->busy() &&
                     fs::is_directory(root / "host-backup4") && !fs::exists(root / "host-backup4.INCOMPLETE") && manifest(root / "bigkst2") == bigBefore);
                fs::remove_all(root / "bigkst2");
            }
            phase("studio: r5 scans");
            {   // Codex r5 P2: a KST Inventory / Compare Folders scan counts as the window's work (standalone and in the Studio)
                using W = app::StudioComponent::WorkChoice;
                using KA = ui::ResourceBrowserModel::KstAction;
                app::LiveHostComponent h;
                find<juce::Button>(h, "Sound Tools...")->onClick();
                auto* rw = h.resources();
                rw->runKst(KA::Inventory, (root / "Mine.KST").string());
                TEST("Codex r5 P2: a KST Inventory makes the standalone window busy()", rw->busy() && rw->kstScanning());
                int hq = 0;
                h.confirmQuit([&hq] { ++hq; });
                TEST("Codex r5 P2: quit during a KST Inventory is deferred to the prompt", hq == 0 && h.studio() && h.studio()->workPromptShown());
                if (auto* hs = h.studio()) hs->resolveRunningWork(W::CancelJobsAndQuit);   // a read-only scan cannot be stopped: quit waits
                for (int i = 0; i < 500 && hq == 0; ++i) pump(20);
                TEST("Codex r5 P2: Cancel Jobs and Quit waits for the read-only scan, shows its result, then quits once",
                     hq == 1 && !rw->busy() && rw->kstText().contains("Semantic merge"));
                rw->runKst(KA::Diff, (root / "Mine.KST").string(), (root / "Mine.KST").string());
                TEST("Codex r5 P2: a Compare Folders scan makes the standalone window busy()", rw->busy());
                for (int i = 0; i < 500 && rw->busy(); ++i) pump(20);
                app::StudioComponent s([] {});
                for (int i = 0; i < 500 && s.busy(); ++i) pump(20);   // its own start-up work first
                const bool idleBefore = !s.busy();
                s.resources().runKst(KA::MergePlan, (root / "Mine.KST").string(), (root / "Mine.KST").string());
                TEST("Codex r5 P2: a Merge Plan scan in the Studio's Sounds & Resources makes the (idle) Studio busy()", idleBefore && s.busy());
                for (int i = 0; i < 500 && s.busy(); ++i) pump(20);
                TEST("Codex r5 P2: the Studio is idle once the scan has landed", !s.busy());
            }
        }

        phase("studio: validation");
        // Validation & Reports: badges from the shared verifiers; L3 only from a matching owner record
        st.showDomain(D::Validation);
        TEST("studio: no target -> checks unavailable with a reason", st.validatorUnavailable(app::StudioComponent::Validator::VerifyPackage).startsWith("Needs:"));
        const auto pkg = root / "organ";
        st.setValidationTarget(juce::File(pkg.string()));
        st.runValidator(app::StudioComponent::Validator::VerifyPackage);
        waitIdle(20000);
        const auto filled = juce::String::fromUTF8("\xE2\x97\x86 L1  \xE2\x97\x86\xE2\x97\x86 L2  \xE2\x97\x87 L3");
        TEST("studio: Verify Package -> L1 and L2 reached, L3 hollow", st.badgeText() == filled && st.inspectorText().contains("Level 3 hardware test not recorded"));
        bool c = false;
        const auto manHash = media::detail::sha256File(pkg / "PACKAGE.sha256", [](size_t) { return true; }, &c, &err);
        auto record = [&](const std::string& hash) {
            put(root / "L3.txt", "aiarranger-l3-record 1\nmanifest-sha256 " + hash + "\ndevice Pa5X\ndate 2026-11-20\ntester owner\nresult pass\n");
            st.attachL3Record(juce::File((root / "L3.txt").string()));
            TEST("studio: an L3 record is applied in a background job", st.busy());
            waitIdle(20000);
            return st.verification().l3.state;
        };
        TEST("studio: an L3 record for another output gives no L3", record(std::string(64, '0')) == ui::studio::Check::NotRun && st.badgeText() == filled);
        TEST("studio: the owner's record for this output gives L3", record(manHash) == ui::studio::Check::Passed &&
             st.badgeText().endsWith(juce::String::fromUTF8("\xE2\x97\x86\xE2\x97\x86\xE2\x97\x86 L3")));
        {   // review finding: L1 from an earlier Verify Package must not carry L3 onto files changed since
            const auto keep = fs::path(pkg / "RESOURCES.tsv");
            std::ifstream in(keep, std::ios::binary);
            const std::string orig((std::istreambuf_iterator<char>(in)), {});
            st.runValidator(app::StudioComponent::Validator::VerifyPackage);
            waitIdle(20000);
            put(keep, "changed after Verify Package\n");
            TEST("studio: a record attached after the files changed gives no L3 (L1 re-checked)",
                 record(manHash) == ui::studio::Check::NotRun && st.verification().l1.state == ui::studio::Check::Failed);
            put(keep, orig);
        }
        put(pkg / "RESOURCES.tsv", "changed after the test\n");
        st.setValidationTarget(juce::File(pkg.string()));
        st.runValidator(app::StudioComponent::Validator::VerifyPackage);
        waitIdle(20000);
        TEST("studio: changed files -> L1 failed, and the old record no longer gives L3",
             st.verification().l1.state == ui::studio::Check::Failed && record(manHash) == ui::studio::Check::NotRun);
        st.setValidationTarget(juce::File((root / "Mine.KST").string()));
        st.runValidator(app::StudioComponent::Validator::KstInventory);
        waitIdle(5000);
        TEST("studio: KST Inventory runs in-process and sets no badge", st.jobsText().contains("File level only") &&
             st.badgeText() == juce::String::fromUTF8("\xE2\x97\x87 L1  \xE2\x97\x87 L2  \xE2\x97\x87 L3"));
        put(root / "Loose.KST/STYLE/USER01/x.STG", "x");
        put(root / "Loose.KST/NOTES.TXT", "n");   // a loose top-level file: R-06 WARN
        st.setValidationTarget(juce::File((root / "Loose.KST").string()));
        st.runValidator(app::StudioComponent::Validator::LibraryStructure);
        waitIdle(5000);
        TEST("studio E8: Library Structure validator: rule table, finding with its source, L1 from the validator, L2 not applicable",
             st.jobsText().contains("Rule table: Pa5X KST") && st.jobsText().contains("WARN  R-06  NOTES.TXT") && st.jobsText().contains("[MAN5 p.738") &&
             st.jobsText().contains("0 error(s), 1 warning(s)") && st.verification().l1.state == ui::studio::Check::Passed &&
             st.verification().l2.state == ui::studio::Check::NotRun);
        media::sound::writePackage(media::sound::buildDemoOrgan(), root / "organ2", "", &err);
        juce::File sf2;
        for (const auto& e : fs::directory_iterator(root / "organ2")) if (e.path().extension() == ".sf2") sf2 = juce::File(e.path().string());
        st.setValidationTarget(sf2);
        st.runValidator(app::StudioComponent::Validator::Sf2Check);
        waitIdle(5000);
        TEST("studio: SF2 Check -> L1 only", st.verification().l1.state == ui::studio::Check::Passed && st.verification().l2.state == ui::studio::Check::NotRun);
        st.setValidationTarget(juce::File((root / "organ2").string()));
        const auto pyWhy = st.validatorUnavailable(app::StudioComponent::Validator::SoundPy);
        if (pyWhy.isEmpty()) {
            st.runValidator(app::StudioComponent::Validator::SoundPy);
            waitIdle(120000);
            TEST("studio: the Python sound validator runs as a child process and leaves the badges alone",
                 st.jobsText().contains("exit code 0") && st.verification().l1.state == ui::studio::Check::NotRun);
        } else {
            std::printf("  info: Python sound validator not available here: %s\n", pyWhy.toRawUTF8());
            TEST("studio: an unavailable Python validator names what it needs", pyWhy.startsWith("Needs:"));
        }
        TEST("studio: nothing is labelled Pa5X-compatible", !st.inspectorText().containsIgnoreCase("compatible") &&
             !st.jobsText().containsIgnoreCase("Pa5X-compatible") && !st.libraryText().containsIgnoreCase("compatible"));

        {   // UX a11y audit A1/A2: VoiceOver reads the accessibility title. Every text pane, input, list and popup in the
            // whole Studio tree (Sounds & Resources tabs included) needs one, and every disabled button its reason (tooltip = AX help).
            juce::StringArray unnamed, noReason;
            std::function<void(juce::Component&, const juce::String&)> walk = [&](juce::Component& c, const juce::String& path) {
                const auto where = path + "/" + (c.getComponentID().isNotEmpty() ? c.getComponentID() : juce::String(typeid(c).name()));
                const bool field = dynamic_cast<juce::TextEditor*>(&c) || dynamic_cast<juce::ComboBox*>(&c) || dynamic_cast<juce::ListBox*>(&c) ||
                                   dynamic_cast<juce::TreeView*>(&c) || dynamic_cast<juce::CodeEditorComponent*>(&c);
                // The handlers of these types return the component title (JUCE 8.0.4 sources); off-screen there is no peer, so
                // getAccessibilityHandler() is null here and the title is checked directly.
                if (field && c.isAccessible() && c.getTitle().trim().isEmpty()) unnamed.add(where);
                if (auto* b = dynamic_cast<juce::Button*>(&c); b && !b->isEnabled() && b->getTooltip().trim().isEmpty())
                    noReason.add(b->getButtonText().isNotEmpty() ? b->getButtonText() : where);
                if (dynamic_cast<juce::ComboBox*>(&c) || dynamic_cast<juce::TextEditor*>(&c)) return;   // their own internals
                for (auto* k : c.getChildren()) walk(*k, where);
            };
            for (D d : {D::Library, D::ImportExport, D::SampleLab, D::StyleStudio, D::Validation})   // pages are children only while shown
                for (int i = 0; i < st.segmentNames(d).size(); ++i) { st.showDomain(d, i); pump(20); walk(st, {}); }
            unnamed.removeDuplicates(false);
            noReason.removeDuplicates(false);
            for (const auto& u : unnamed) std::printf("  info: no accessible name: %s\n", u.toRawUTF8());
            for (const auto& u : noReason) std::printf("  info: disabled without a reason: %s\n", u.toRawUTF8());
            TEST("a11y: every text pane, input, list and popup in the Studio has an accessible name", unnamed.isEmpty());
            TEST("a11y: every disabled button in the Studio says why (tooltip, read by VoiceOver)", noReason.isEmpty());
        }
        {   // UX a11y audit §3 / BL-A3: every control that takes keyboard focus gets JUCE's focus outline (LookAndFeel_V4 alone
            // only shifts a focused button's saturation, which cannot be seen on grey). Off-screen nothing can take focus, so the
            // flag is checked; the drawn outline itself stays a GUI check.
            juce::StringArray bare;
            std::function<void(juce::Component&, const juce::String&)> walk = [&](juce::Component& c, const juce::String& path) {
                const auto where = path + "/" + (dynamic_cast<juce::Button*>(&c) ? static_cast<juce::Button&>(c).getButtonText() : juce::String(typeid(c).name()));
                if (&c != &st && c.getWantsKeyboardFocus() && !c.hasFocusOutline()) bare.add(where);
                for (auto* k : c.getChildren()) walk(*k, where);
                if (auto* t = dynamic_cast<juce::TabbedComponent*>(&c))   // only the current tab's page is a child
                    for (int i = 0; i < t->getNumTabs(); ++i)
                        if (auto* pg = t->getTabContentComponent(i); pg && pg->getParentComponent() != t) walk(*pg, where);
            };
            for (D d : {D::Library, D::ImportExport, D::SampleLab, D::StyleStudio, D::Validation})
                for (int i = 0; i < st.segmentNames(d).size(); ++i) { st.showDomain(d, i); pump(20); walk(st, {}); }
            bare.removeDuplicates(false);
            for (int i = 0; i < std::min(10, bare.size()); ++i) std::printf("  info: no focus outline: %s\n", bare[i].toRawUTF8());
            TEST("a11y: every control in the Studio that takes keyboard focus shows a focus outline", bare.isEmpty());
        }
        {   // Labelling rules §2: EXPERIMENTAL marks Pa5X-bound actions and outputs, not a whole domain (UASF saves and reports are ordinary)
            st.showDomain(D::StyleStudio);
            bool header = false;
            for (auto* c : st.getChildren())
                if (auto* l = dynamic_cast<juce::Label*>(c); l && l->isVisible() && l->getText() == "EXPERIMENTAL") header = true;
            TEST("labels: no domain-wide EXPERIMENTAL header on Style Studio; the Pa5X SMF actions keep theirs",
                 !header && find<juce::Button>(st.page(D::StyleStudio), "Export Pa5X SMF (EXPERIMENTAL)...") != nullptr &&
                 find<juce::Button>(st.page(D::ImportExport), "Style as Pa5X SMF (EXPERIMENTAL)") != nullptr);
            TEST("labels: the Pa5X Import Kit action is labelled EXPERIMENTAL (LABELING_RULES §2)",
                 find<juce::Button>(st.page(D::ImportExport), "Pa5X Import Kit (EXPERIMENTAL)...") != nullptr);
        }

        if (const char* dir = std::getenv("AIARR_SNAPSHOT_DIR"); dir && *dir) {   // offscreen renders for a later look; not a hands-on check
            st.setValidationTarget(juce::File(pkg.string()));
            fs::remove_all(pkg);
            media::sound::writePackage(media::sound::buildDemoOrgan(), pkg, "", &err);
            st.runValidator(app::StudioComponent::Validator::VerifyPackage);
            waitIdle(20000);
            st.openSource(juce::File((root / "Mine.KST").string()));
            waitIdle(5000);
            int n = 0;
            for (D d : {D::Library, D::ImportExport, D::SampleLab, D::StyleStudio, D::Validation})
                for (int i = 0; i < st.segmentNames(d).size(); ++i) {
                    st.showDomain(d, i);
                    if (st.segment() != i) continue;   // an unavailable segment
                    pump(50);
                    const auto img = st.createComponentSnapshot(st.getLocalBounds(), true, 1.0f);
                    auto name = juce::String(app::StudioComponent::domainName(d)) + " - " + st.segmentNames(d)[i];
                    name = name.retainCharacters("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 -").replace(" ", "-").toLowerCase();
                    juce::File out = juce::File(dir).getChildFile(juce::String(++n).paddedLeft('0', 2) + "-" + name + ".png");
                    out.deleteFile();
                    juce::FileOutputStream os(out);
                    juce::PNGImageFormat().writeImageToStream(img, os);
                    std::printf("  info: offscreen snapshot written to %s\n", out.getFullPathName().toRawUTF8());
                }
        }
        fs::remove_all(root);
    }

    phase(nullptr);
    std::filesystem::remove_all(stateDir);
    std::printf("\n%d passed, %d failed\n", passes, failures);
    return failures ? 1 : 0;
}
