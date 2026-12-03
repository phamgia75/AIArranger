#pragma once

// LiveHostComponent (Gate 2) — the minimal Mac live-performance reference host
// UI. Selects MIDI in/out, loads an SFF1 style, shows the current chord/section,
// and drives transport + section controls. Every control posts a lock-free
// command through the LiveEngineFacade (never blocks the RT engine thread); a
// 30 Hz message-thread timer polls the facade's atomic snapshot for display.
//
// This is a reference/integration host, NOT the shippable product (iPad SwiftUI
// is Gate 5).

#include <atomic>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>
#include <array>
#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_gui_extra/juce_gui_extra.h>
#include "LiveHostDriver.h"
#include "ui/live/crossfade_preview_engine.h"
#include "ui/tempo_control_model.h"

namespace ai_arranger::app {

class StudioComponent;
class ResourcesComponent;

class LiveHostComponent : public juce::Component, private juce::Timer {
public:
    LiveHostComponent();
    ~LiveHostComponent() override;

    void resized() override;
    void paint(juce::Graphics& g) override;
    // The app's quit path: runs `quit` now, or later when the AI Music Studio first asks about unwritten Style edits
    // (Save / Discard run it, Cancel aborts the quit).
    // Running work (export jobs, and Generate / Backup KST in the standalone Sounds & Resources window) is asked about
    // first, in the Studio's Wait / Cancel Jobs and Quit / Keep Working prompt (the Studio window opens for it).
    void confirmQuit(std::function<void()> quit);
    StudioComponent* showStudio();             // opens (creating once) the AI Music Studio window
    ResourcesComponent* resources() const;     // the standalone Sounds & Resources window's page, if it was opened
    StudioComponent* studio() const;
    // Loads a Yamaha .sty OR a converted Korg Style .mid (markers i1cv1..e3cv1) on the calling (non-realtime) thread; the
    // old style is replaced only by a valid one. false: the label says why. The Load Style... dialog uses this.
    bool loadStyleFile(const juce::File& f);
    // Same load, but the file read + parse runs on a worker thread; the result is published on the message thread
    // (newest request wins; stale or post-destruction results are dropped). Used by the Load Style... dialog.
    void loadStyleFileAsync(const juce::File& f);
    bool loadPending() const { return loadPending_; }
    size_t loaderThreadCount() const;   // style loaders + the reference worker while it is running (<= 1)
    juce::String styleLabelText() const { return styleLabel_.getText(); }
    // Original <-> MIDI preview (AIMT-M4): the reference WAV is decoded + peak-analysed on ONE coalescing worker thread (a newer
    // request supersedes and cancels the one in flight; destruction cancels and joins) and published to the lock-free engine on
    // the message thread. Default (no reference) = MIDI only. The balance slider stays DISABLED until an audio output callback
    // feeds the engine: moving it would change nothing audible.
    void loadReferenceAudioAsync(const juce::File& f);
    ui::live::CrossfadePreviewEngine& crossfade() { return crossfade_; }
    juce::Slider& balanceSlider() { return balanceSlider_; }
    // Real audio output bus (AIMT-M4B). A JUCE AudioDeviceManager feeds crossfade_.renderBlock() from its device callback. The
    // MIDI side of the bus is SILENCE: the engine's MIDI goes out over CoreMIDI to an external synth and is not rendered here, so
    // this bus only makes the Original reference audible (faded by the slider while the transport plays).
    // The device opens lazily on the first successful reference load (autoAttach) or via attachAudioBus(); no device => the
    // balance slider stays disabled with "Audio output bus inactive". The slider needs BOTH an active bus and a reference.
    void attachAudioBus();
    void detachAudioBus();
    bool audioBusActive() const { return busActive_.load(); }
    bool applyBusRate(double rate);       // validates + applies a device rate; false = unsupported (bus inactive, engine rate untouched)
    void setAutoAttachAudioBus(bool a) { autoAttachBus_ = a; }
    void setAudioBusActiveForTest(double sampleRate, bool active);   // smoke hook: marks the bus active without a device
    void updateBalanceState();
    // Internal GM synth (AIMT-M4C): the engine's outgoing MIDI is also rendered by Apple's DLSMusicDevice into the bus's MIDI input.
    // Default ON; it sounds only while the bus is active. CoreMIDI output to an external synth is unchanged. Honest status in the label.
    bool internalSynthActive() const { return busActive_.load() && synthWanted_.load() && synthBus_.ready(); }
    bool internalSynthWanted() const { return synthWanted_.load(); }
    void setInternalSynthWanted(bool on);
    MidiSynthBus& synthBusForTest() { return synthBus_; }
    TapMidiOutputProvider& synthTapForTest() { return driver_.synthTap(); }
    // Test seams for the default-ON auto-attach: the default applies to hosts constructed afterwards; skipping the device open makes
    // attachAudioBus() only count the request (headless smoke never opens real CoreAudio).
    static void setDefaultAutoAttachForTest(bool a) { defaultAutoAttach().store(a); }
    static void skipDeviceOpenForTest(bool s) { skipDeviceOpen().store(s); }
    void engineOutputHookForTest(void (*fn)(void*, int), void* ctx) { driver_.setEngineOutputHookForTest(fn, ctx); }
    int attachRequestsForTest() const { return attachRequests_; }
    juce::String balanceLabelText() const { return balanceLabel_.getText(); }
    juce::ToggleButton& synthToggle() { return synthBtn_; }
    // Test seams (smoke): engine transport state, a synthetic keyboard chord, and the device stop / start notifications.
    bool enginePlaying() { return driver_.facade().snapshot().playing; }
    int enginePositionForTest() { return int(driver_.facade().snapshot().positionTicks); }
    bool engineNoChordForTest() { return driver_.facade().snapshot().chordType == uint8_t(arranger::ChordType::NoChord); }
    int engineChordRootForTest() { return driver_.facade().snapshot().chordRoot; }
    bool scheduleEngineEventForTest(const uasf::MidiEvent& e) { return driver_.facade().session().scheduler().scheduleEvent(e); }   // tick thread paused only
    void injectMidiForTest(const midi::MidiInputMessage& m) { driver_.inputTap().enableTestInput(); driver_.inputTap().injectForTest(m); }
    bool isReferenceAudioGatedPlaying() const { const uint64_t g = refGateState_.load(std::memory_order_acquire); return (g & 3ULL) == kPhasePlaying; }
    void pauseEngineTickForTest(bool p) { driver_.pauseTickForTest(p); }
    void stepEngineTickForTest() { driver_.stepTickForTest(); }
    bool pushVariationForTest(int i) { return driver_.post({LiveHostDriver::Cmd::Variation, i}).ok; }
    uint64_t stopAckSeqForTest() const { return stopAckSeq_.load(); }
    uint64_t drainedSeqForTest() const { return LiveHostDriver::tsDrainedSeq(driver_.publishedTransportState()); }
    uint32_t restartGenForTest() const { return LiveHostDriver::tsRestartGen(driver_.publishedTransportState()); }
    void requestUrgentStopForTest() { driver_.requestUrgentStop(); }
    void requestUrgentPanicForTest() { driver_.requestUrgentPanic(); }
    bool urgentPendingForTest() const { return driver_.urgentPending(); }
    void urgentHookForTest(void (*fn)(void*), void* ctx) { driver_.setUrgentHookForTest(fn, ctx); }
    void urgentRawForTest(bool panic) { driver_.pushUrgentRawForTest(panic ? LiveHostDriver::Cmd::Panic : LiveHostDriver::Cmd::Stop); }
    uint64_t urgentUsedForTest() { return driver_.urgentUsedForTest(); }
    void switchOutputForTest(int i) { driver_.switchOutput(i); }
    bool postStartForTest() { return driver_.post({LiveHostDriver::Cmd::Start}).ok; }
    void syncNowForTest() { syncReferenceTransportNow(); }
    uint64_t gateForTest() const { return refGateState_.load(std::memory_order_acquire); }
    // a tick thread that read `g` earlier and was paused, with a hand-built transport word (drained seq defaults to 'everything executed')
    void syncStepForTest(uint64_t g, bool snapPlaying, uint64_t drained = 1ULL << 40) { syncStep(g, LiveHostDriver::packTransportState(drained, LiveHostDriver::tsRestartGen(driver_.publishedTransportState()), snapPlaying), true); }   // a tick thread that read `g` earlier and was paused
    void pauseSyncForTest(bool p) { syncPausedForTest_.store(p); }                       // the tick hook / timer stop calling syncReferenceTransportNow()
    void stopSubmitBusyForTest(bool b) { if (b) stopSubmitInFlight_.test_and_set(); else stopSubmitInFlight_.clear(); }
    static uint64_t phaseOf(uint64_t g) { return g & 3ULL; }
    app::InputTap& inputTapForTest() { return driver_.inputTap(); }
    void failStartsForTest(int n) { failStartsForTest_.store(n); }                       // the next n Start clicks are rejected by the command queue
    void failStopsForTest(int n) { failStopsForTest_.store(n); }                         // the next n transportStop() pushes report "queue full"
    // refGateState_ low 2 bits = phase, the rest = epoch (bumped by every device stop).
    static constexpr uint64_t kPhaseIdle = 0, kPhasePlaying = 1, kPhaseHoldNeedsStop = 2, kPhaseHoldWaitStopped = 3, kEpochStep = 1ULL << 2;
    void renderBusForTest(float* l, float* r, int n) { renderBus(l, r, n); }
    void deviceStoppedForTest() { busCb_.audioDeviceStopped(); }
    juce::String referenceLabelText() const { return refLabel_.getText(); }
    size_t referencePeakCount() const { return refPeaks_.size(); }

private:
    void timerCallback() override;     // message thread: poll snapshot -> labels
    void refreshDevices();
    void reapLoadWorkers();
    void busChanged();
    void syncReferenceTransportNow(bool allowPost = true) noexcept;
    void syncStep(uint64_t g, uint64_t transportWord, bool allowPost) noexcept;
    bool tryTransportStop() noexcept;
    void deviceStoppedGate() noexcept;
    void renderBus(float* l, float* r, int n) noexcept;   // any thread, atomics only: engine transport -> reference playback
    void onDeviceStopped();
    void loadStyleDialog();
    void loadReferenceDialog();
    bool applyLoadedStyle(const uasf::StyleDefinition& style, const juce::File& f);

    LiveHostDriver driver_;

    juce::Label   titleLabel_, inLabel_, outLabel_, styleLabel_, chordLabel_,
                  sectionLabel_, tempoLabel_, statusLabel_;
    juce::ComboBox inputBox_, outputBox_;
    juce::Slider  tempoSlider_, balanceSlider_;   // balance: 0 = Original ... 100 = MIDI
    juce::Label   refLabel_, balanceLabel_;
    juce::TextButton refBtn_{"Reference Audio..."};
    ui::live::CrossfadePreviewEngine crossfade_;
    // Audio-thread callback: stereo out = crossfade(internal-synth MIDI bus, reference). No allocation, lock or syscall (ADR-013).
    struct BusCallback : juce::AudioIODeviceCallback {
        explicit BusCallback(LiveHostComponent& o) : owner(o) {}
        void audioDeviceAboutToStart(juce::AudioIODevice* d) override;
        void audioDeviceStopped() override { owner.deviceStoppedGate(); }
        void audioDeviceError(const juce::String&) override { owner.busActive_.store(false); }
        void audioDeviceIOCallbackWithContext(const float* const*, int, float* const* out, int nOut, int n,
                                              const juce::AudioIODeviceCallbackContext&) override;
        LiveHostComponent& owner;
    };
    BusCallback busCb_{*this};
    MidiSynthBus synthBus_{driver_.synthTap().ring()};   // declared before adm_: the device (and its callback) dies first
    std::atomic<bool> synthWanted_{true};
    juce::ToggleButton synthBtn_{"Internal GM synth"};
    juce::AudioDeviceManager adm_;        // destroyed (callback stopped) before crossfade_, the loader state and the labels
    std::atomic<bool> busActive_{false}, busRateUnsupported_{false};
    // Reference transport gate: ONE word, so the audio callback and the sync code never see a torn state.
    // low 2 bits = phase: Idle (muted), Playing (audible), HoldNeedsStop (device stopped, MIDI stop not yet accepted by the command
    // queue), HoldWaitStopped (stop accepted, waiting for a later snapshot that shows the engine stopped). Bits 2.. = epoch.
    // Every transition is a compare-exchange from a value read BEFORE the engine snapshot, so a device stop that lands in between wins.
    std::atomic<uint64_t> refGateState_{0};
    std::atomic_flag stopSubmitInFlight_ = ATOMIC_FLAG_INIT;   // one thread at a time submits the stop; the phase stays HoldNeedsStop meanwhile
    std::atomic_flag syncBusy_ = ATOMIC_FLAG_INIT;             // serialises sync so snapshots are consumed in order (no spurious position 'rewind')
    std::atomic<unsigned> heldTicks_{0};
    std::atomic<uint32_t> lastObservedRestartGen_{0};
    std::atomic<uint64_t> stopAckSeq_{0};   // seq of the last accepted device-stop Stop
    std::atomic<int> failStopsForTest_{0}, failStartsForTest_{0};
    std::atomic<bool> syncPausedForTest_{false};
    unsigned deviceNoteTicks_ = 0;        // message thread only
    bool busAttached_ = false, autoAttachBus_ = defaultAutoAttach().load();   // message thread only
    int attachRequests_ = 0;              // message thread only
    static std::atomic<bool>& defaultAutoAttach() { static std::atomic<bool> a{true}; return a; }
    static std::atomic<bool>& skipDeviceOpen() { static std::atomic<bool> s{false}; return s; }
    juce::File refFile_;                  // last requested reference: re-decoded (off-RT) when the bus sample rate changes
    std::vector<float> refPeaks_;         // message thread; precomputed off-RT, the strip only draws these
    juce::Rectangle<int> waveBounds_;
    std::atomic<unsigned> refGen_{0};
    // Reference loader: one worker slot. `refPending_` holds only the newest request; the worker exits when it is empty.
    struct RefRequest { juce::File file; unsigned gen = 0; };
    mutable std::mutex refMu_;
    std::optional<RefRequest> refPending_;
    bool refWorkerRunning_ = false;
    bool refStop_ = false;
    std::atomic<bool> refCancel_{false};
    std::thread refThread_;
    void refWorkerMain();
    void reapRefWorker();
    ui::TempoControlModel tempoModel_;   // slider <-> engine tempo (Issue #7)

    juce::TextButton refreshBtn_{"Refresh"}, loadBtn_{"Load Style..."},
                     startBtn_{"Start"}, stopBtn_{"Stop"}, syncBtn_{"Sync Start"},
                     introBtn_{"Intro 1"}, intro2Btn_{"Intro 2"}, intro3Btn_{"Intro 3"}, varA_{"A"}, varB_{"B"}, varC_{"C"},
                     varD_{"D"}, fillBtn_{"Fill"}, breakBtn_{"Break"},
                     endingBtn_{"Ending 1"}, ending2Btn_{"Ending 2"}, ending3Btn_{"Ending 3"}, panicBtn_{"PANIC"},
                     resourcesBtn_{"Sound Tools..."},   // Sounds & Resources window (reads; writes only new package folders)
                     studioBtn_{"Studio..."};           // AI Music Studio window (the same tools in one sidebar layout)
    juce::ToggleButton autoFillBtn_{"Auto Fill"};   // spec §5.3

    std::unique_ptr<juce::FileChooser> chooser_;
    struct LoadWorker { std::thread thread; std::shared_ptr<std::atomic<bool>> done; };
    std::vector<LoadWorker> loadWorkers_;
    std::atomic<unsigned> loadGen_{0};    // bumped per request and on destruction
    bool loadPending_ = false;            // message thread only
    std::unique_ptr<juce::DocumentWindow> resourcesWindow_, studioWindow_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(LiveHostComponent)
};

} // namespace ai_arranger::app
