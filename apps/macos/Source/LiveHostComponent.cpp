#include "LiveHostComponent.h"
#include "ResourcesComponent.h"
#include "StudioComponent.h"
#include "importers/sff1/sff1_reader.h"
#include "importers/sff1/sff1_mapper.h"
#include "engine/arranger/chord_input.h"
#include "style_edit/style_editor.h"

#include <fstream>
#include <iterator>
#include <memory>

namespace ai_arranger::app {

namespace {
const char* kNoteNames[12] = {"C", "C#", "D", "D#", "E", "F",
                              "F#", "G", "G#", "A", "A#", "B"};

const char* chordTypeName(arranger::ChordType t) {
    using CT = arranger::ChordType;
    switch (t) {
        case CT::Major: return "";       case CT::Minor: return "m";
        case CT::Dim:   return "dim";    case CT::Aug:   return "aug";
        case CT::Maj7:  return "maj7";   case CT::Min7:  return "m7";
        case CT::Dom7:  return "7";      case CT::Dim7:  return "dim7";
        case CT::Sus4:  return "sus4";   case CT::Sus2:  return "sus2";
        case CT::Power: return "5";      default:        return "";
    }
}

juce::String formatChord(const session::EngineSnapshot& s) {
    if (static_cast<arranger::ChordType>(s.chordType) == arranger::ChordType::NoChord)
        return "--";
    juce::String name = kNoteNames[s.chordRoot % 12];
    name << chordTypeName(static_cast<arranger::ChordType>(s.chordType));
    if (s.chordBass != 0 && s.chordBass != s.chordRoot)
        name << "/" << kNoteNames[s.chordBass % 12];
    return name;
}

void styleLabel(juce::Label& l, const juce::String& text, float pt = 15.0f) {
    l.setText(text, juce::dontSendNotification);
    l.setFont(juce::Font(juce::FontOptions(pt)));
    l.setColour(juce::Label::textColourId, juce::Colours::white);
}
} // namespace

LiveHostComponent::LiveHostComponent() {
    styleLabel(titleLabel_, "AI Arranger - Live Reference Host", 20.0f);
    styleLabel(inLabel_,  "MIDI In");
    styleLabel(outLabel_, "MIDI Out");
    styleLabel(styleLabel_,   "Style: (demo)");
    styleLabel(chordLabel_,   "--", 34.0f);
    styleLabel(sectionLabel_, "Section: -");
    styleLabel(tempoLabel_,   "Tempo 120");
    styleLabel(statusLabel_,  "Status: starting...");

    addAndMakeVisible(titleLabel_);
    addAndMakeVisible(inLabel_);
    addAndMakeVisible(outLabel_);
    addAndMakeVisible(styleLabel_);
    addAndMakeVisible(chordLabel_);
    addAndMakeVisible(sectionLabel_);
    addAndMakeVisible(tempoLabel_);
    addAndMakeVisible(statusLabel_);
    addAndMakeVisible(inputBox_);
    addAndMakeVisible(outputBox_);

    // Device selection routes through the facade (lock-free).
    inputBox_.onChange = [this] {
        const int id = inputBox_.getSelectedId();
        driver_.facade().selectMidiInput(id == 1 ? -1 : id - 2);
    };
    outputBox_.onChange = [this] {
        const int id = outputBox_.getSelectedId();
        // Route through the driver: it silences the old device and stops the
        // transport before repointing, so a switch never leaves hanging notes.
        if (!driver_.switchOutput(id == 1 ? -1 : id - 2)) statusLabel_.setText("Output NOT switched: the engine did not stop in time", juce::dontSendNotification);
    };

    // Engine range (20..400). The timer keeps the slider on the engine's tempo
    // (style load, Stop/Start) without notifying; only a user change is sent.
    tempoSlider_.setRange(ui::TempoControlModel::kMin, ui::TempoControlModel::kMax, 1.0);
    tempoModel_.setTempoSink([this](uint32_t bpm) { driver_.facade().setTempo(bpm); });
    if (tempoModel_.syncFromEngine(driver_.facade().snapshot().tempoBpm))
        tempoSlider_.setValue(tempoModel_.displayed(), juce::dontSendNotification);
    tempoSlider_.setSliderStyle(juce::Slider::LinearHorizontal);
    tempoSlider_.setTextBoxStyle(juce::Slider::TextBoxRight, false, 60, 22);
    tempoSlider_.onValueChange = [this] { tempoModel_.userSet(tempoSlider_.getValue()); };
    addAndMakeVisible(tempoSlider_);

    // Transport + section controls: each posts a lock-free facade command.
    // The engine's playing flag is driven at every transition (not by the 30 Hz timer, which can miss Stop/Start pairs).
    // Sync Start only ARMS the engine: the reference starts when the engine really plays (first chord), see syncReferenceTransportNow().
    startBtn_.onClick  = [this] { if (failStartsForTest_.load() > 0) { failStartsForTest_.fetch_sub(1); return; } driver_.post({LiveHostDriver::Cmd::Start}); };   // the reference starts only when the engine confirms it is playing
    stopBtn_.onClick   = [this] { if (!driver_.post({LiveHostDriver::Cmd::Stop}).ok) driver_.requestUrgentStop(); syncReferenceTransportNow(); };   // a full ring never drops a user Stop
    syncBtn_.onClick   = [this] { driver_.post({LiveHostDriver::Cmd::SyncStart}); syncReferenceTransportNow(); };
    introBtn_.onClick  = [this] { driver_.post({LiveHostDriver::Cmd::Intro, 1}); };
    intro2Btn_.onClick = [this] { driver_.post({LiveHostDriver::Cmd::Intro, 2}); };
    intro3Btn_.onClick = [this] { driver_.post({LiveHostDriver::Cmd::Intro, 3}); };
    varA_.onClick      = [this] { driver_.post({LiveHostDriver::Cmd::Variation, 0}); };
    varB_.onClick      = [this] { driver_.post({LiveHostDriver::Cmd::Variation, 1}); };
    varC_.onClick      = [this] { driver_.post({LiveHostDriver::Cmd::Variation, 2}); };
    varD_.onClick      = [this] { driver_.post({LiveHostDriver::Cmd::Variation, 3}); };
    fillBtn_.onClick   = [this] { driver_.post({LiveHostDriver::Cmd::Fill}); };
    breakBtn_.onClick  = [this] { driver_.post({LiveHostDriver::Cmd::Break}); };
    endingBtn_.onClick = [this] { driver_.post({LiveHostDriver::Cmd::Ending, 1}); };
    ending2Btn_.onClick = [this] { driver_.post({LiveHostDriver::Cmd::Ending, 2}); };
    ending3Btn_.onClick = [this] { driver_.post({LiveHostDriver::Cmd::Ending, 3}); };
    panicBtn_.onClick  = [this] { if (!driver_.post({LiveHostDriver::Cmd::Panic}).ok) driver_.requestUrgentPanic(); syncReferenceTransportNow(); };   // a full ring never drops a PANIC
    autoFillBtn_.setToggleState(driver_.facade().autoFill(), juce::dontSendNotification);
    autoFillBtn_.onClick = [this] { driver_.facade().setAutoFill(autoFillBtn_.getToggleState()); };
    addAndMakeVisible(autoFillBtn_);
    refreshBtn_.onClick = [this] { driver_.retryMidi(); refreshDevices(); };   // #23
    loadBtn_.onClick    = [this] { loadStyleDialog(); };
    resourcesBtn_.onClick = [this] {
        if (!resourcesWindow_) {
            struct Window : juce::DocumentWindow {
                Window() : DocumentWindow("AI Arranger - Sounds & Resources", juce::Colours::black, DocumentWindow::allButtons) {
                    setUsingNativeTitleBar(true);
                    setContentOwned(new ResourcesComponent(), true);
                    setResizable(true, true);
                    centreWithSize(getWidth(), getHeight());
                }
                void closeButtonPressed() override { setVisible(false); }
                void visibilityChanged() override {
                    DocumentWindow::visibilityChanged();
                    if (auto* m = juce::MenuBarModel::getMacMainMenu()) m->menuItemsChanged();
                }
                void activeWindowStatusChanged() override {
                    DocumentWindow::activeWindowStatusChanged();
                    if (auto* m = juce::MenuBarModel::getMacMainMenu()) m->menuItemsChanged();
                }
            };
            resourcesWindow_ = std::make_unique<Window>();
        }
        resourcesWindow_->setVisible(true);
        resourcesWindow_->toFront(true);
    };

    studioBtn_.onClick = [this] { showStudio(); };

    panicBtn_.setColour(juce::TextButton::buttonColourId, juce::Colours::darkred);

    for (auto* b : {&refreshBtn_, &loadBtn_, &resourcesBtn_, &studioBtn_, &startBtn_, &stopBtn_, &syncBtn_,
                    &introBtn_, &intro2Btn_, &intro3Btn_, &varA_, &varB_, &varC_, &varD_, &fillBtn_,
                    &breakBtn_, &endingBtn_, &ending2Btn_, &ending3Btn_, &panicBtn_})
        addAndMakeVisible(*b);

    driver_.setTickHook([](void* p) { static_cast<LiveHostComponent*>(p)->syncReferenceTransportNow(false); }, this);   // chord-driven Sync Start, ~1 ms
    driver_.start();       // boot engine + open CoreMIDI (safe with 0 devices)
    refreshDevices();
    balanceSlider_.setSliderStyle(juce::Slider::LinearHorizontal);
    balanceSlider_.setRange(0.0, 100.0, 1.0);
    balanceSlider_.setValue(100.0, juce::dontSendNotification);
    balanceSlider_.setTextValueSuffix("% MIDI");
    updateBalanceState();   // disabled until an audio output bus is active AND a reference is loaded
    balanceLabel_.setColour(juce::Label::textColourId, juce::Colours::grey);
    balanceSlider_.onValueChange = [this] { crossfade_.setBalance(float(balanceSlider_.getValue() / 100.0)); };
    refLabel_.setText("Reference: none (MIDI only)", juce::dontSendNotification);
    refLabel_.setColour(juce::Label::textColourId, juce::Colours::lightgrey);
    refBtn_.onClick = [this] { loadReferenceDialog(); };
    synthBus_.setSynth(makeAppleGmSynth());
    synthBtn_.setToggleState(true, juce::dontSendNotification);
    synthBtn_.setTooltip("Render the arranger's MIDI with Apple's built-in GM synth into the audio output bus (CoreMIDI output is unchanged).");
    synthBtn_.onClick = [this] { setInternalSynthWanted(synthBtn_.getToggleState()); };
    addAndMakeVisible(synthBtn_);
    addAndMakeVisible(balanceSlider_);
    addAndMakeVisible(refLabel_);
    addAndMakeVisible(balanceLabel_);
    addAndMakeVisible(refBtn_);
    startTimerHz(30);
    setSize(720, 500);
    // The internal synth defaults ON, so open the audio output now (no reference needed). Deferred so a test can still turn auto-attach
    // off after construction; a failure leaves the bus inactive and the label says so ("no audio output device").
    juce::MessageManager::callAsync([self = juce::Component::SafePointer<LiveHostComponent>(this)] {
        if (self != nullptr && self->autoAttachBus_ && self->synthWanted_.load()) self->attachAudioBus();
    });
}

LiveHostComponent::~LiveHostComponent() {
    detachAudioBus();                            // FIRST: removeAudioCallback/close wait for an in-flight callback, so none runs below
    ++loadGen_;                                  // pending callAsync results become no-ops
    ++refGen_;
    {
        std::lock_guard<std::mutex> lk(refMu_);
        refStop_ = true;
        refPending_.reset();
        refCancel_.store(true);
    }
    if (refThread_.joinable()) refThread_.join();
    for (auto& worker : loadWorkers_) if (worker.thread.joinable()) worker.thread.join();
    stopTimer();
    driver_.stop();
}

void LiveHostComponent::refreshDevices() {
    inputBox_.clear(juce::dontSendNotification);
    inputBox_.addItem("(none)", 1);
    for (const auto& s : driver_.midiIn().enumerateSources())
        inputBox_.addItem(s.name.empty() ? "?" : s.name, s.index + 2);
    const int selIn = driver_.facade().snapshot().midiInLive
                          ? driver_.midiIn().selectedSource() : -1;
    inputBox_.setSelectedId(selIn < 0 ? 1 : selIn + 2, juce::dontSendNotification);

    outputBox_.clear(juce::dontSendNotification);
    outputBox_.addItem("(none)", 1);
    for (const auto& d : driver_.midiOut().enumerate())
        outputBox_.addItem(d.name.empty() ? "?" : d.name, d.index + 2);
    const int selOut = driver_.midiOut().selected();
    outputBox_.setSelectedId(selOut < 0 ? 1 : selOut + 2, juce::dontSendNotification);
}

// Pure file -> StyleDefinition step: no UI, no driver access, safe on any thread.
static bool parseStyleFile(const juce::File& f, uasf::StyleDefinition& style, juce::String& err) {
    if (!f.existsAsFile() || f.getSize() > (8 << 20)) {
        err = "Load failed: not a regular style file of at most 8 MiB";
        return false;
    }
    if (f.hasFileExtension("mid")) {
        // A converted Korg Style SMF (<OriginalStem>.mid): element markers become Intro/Variation/Fill/Break/Ending sections.
        std::ifstream in(f.getFullPathName().toStdString(), std::ios::binary);
        const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        auto km = style_edit::importKorgSmf(bytes, f.getFileNameWithoutExtension().toStdString(), style_edit::SoundLoss::KeepFirst);
        if (!km.ok || km.style.sections.empty()) {
            err = "Load failed: " + juce::String(km.ok ? "no Style elements with events" : km.error);
            return false;
        }
        style = std::move(km.style);
        return true;
    }
    importers::sff1::Sff1Reader reader;
    auto pr = reader.parseFile(f.getFullPathName().toStdString());
    if (!pr.success) { err = "Load failed: " + juce::String(pr.error); return false; }
    importers::sff1::Sff1ToUasfMapper mapper;
    auto mr = mapper.map(pr);
    if (!mr.success) { err = "Map failed: " + juce::String(mr.error); return false; }
    style = std::move(mr.style);
    return true;
}

// Message thread only. Parse + map succeeded, so the old style is only replaced by a valid one.
// reloadStyle() quiesces the engine tick thread (stopTimer blocks until the in-flight callback returns)
// before swapping, so the load never races tick(). Transport is left stopped: press Start to play.
bool LiveHostComponent::applyLoadedStyle(const uasf::StyleDefinition& style, const juce::File& f) {
    const bool loaded = driver_.reloadStyle(style);          // leaves the transport stopped; false = Stop did not execute, old style kept
    syncReferenceTransportNow();
    styleLabel(styleLabel_, loaded ? "Style: " + f.getFileNameWithoutExtension() : juce::String("Style NOT loaded: the engine did not stop in time"));
    return loaded;
}

bool LiveHostComponent::loadStyleFile(const juce::File& f) {
    ++loadGen_;
    loadPending_ = false;
    uasf::StyleDefinition style;
    juce::String err;
    if (!parseStyleFile(f, style, err)) { styleLabel(styleLabel_, err); return false; }
    const bool loaded = applyLoadedStyle(style, f);
    busChanged();
    return loaded;
}

void LiveHostComponent::reapLoadWorkers() {
    for (auto it = loadWorkers_.begin(); it != loadWorkers_.end();) {
        if (it->done->load()) { it->thread.join(); it = loadWorkers_.erase(it); }
        else ++it;
    }
}

// Parse off the message thread (up to 8 MiB); only the newest request may publish its result.
void LiveHostComponent::loadStyleFileAsync(const juce::File& f) {
    reapLoadWorkers();
    const auto gen = ++loadGen_;
    juce::Component::SafePointer<LiveHostComponent> self(this);
    auto done = std::make_shared<std::atomic<bool>>(false);
    loadWorkers_.push_back({std::thread([self, f, gen, done] {
        auto style = std::make_shared<uasf::StyleDefinition>();
        juce::String err;
        const bool ok = parseStyleFile(f, *style, err);
        juce::MessageManager::callAsync([self, f, gen, ok, style, err] {
            if (self == nullptr) return;
            self->reapLoadWorkers();
            if (self->loadGen_.load() != gen) return;
            if (ok) (void)self->applyLoadedStyle(*style, f);
            else styleLabel(self->styleLabel_, err);
            self->loadPending_ = false;
            self->busChanged();          // a device-rate change during the style load is reconciled now
        });
        done->store(true);
    }), done});
    loadPending_ = true;
}

size_t LiveHostComponent::loaderThreadCount() const {
    std::lock_guard<std::mutex> lk(refMu_);
    return loadWorkers_.size() + (refWorkerRunning_ ? 1u : 0u);
}

void LiveHostComponent::BusCallback::audioDeviceAboutToStart(juce::AudioIODevice* d) {
    if (d == nullptr || d->getActiveOutputChannels().countNumberOfSetBits() < 2 || !owner.applyBusRate(d->getCurrentSampleRate())) {
        owner.busActive_.store(false);
        owner.synthBus_.shutdown();
        return;
    }
    owner.synthBus_.prepare(d->getCurrentSampleRate());   // off-RT, callback not started yet; failure leaves the MIDI bus silent
    juce::MessageManager::callAsync([self = juce::Component::SafePointer<LiveHostComponent>(&owner)] { if (self != nullptr) self->busChanged(); });
}

bool LiveHostComponent::applyBusRate(double rate) {
    const bool ok = ui::live::CrossfadePreviewEngine::isSupportedRate(rate);
    busRateUnsupported_.store(!ok);
    if (ok) { crossfade_.setSampleRate(rate); busActive_.store(true); }
    else busActive_.store(false);
    return ok;
}

void LiveHostComponent::BusCallback::audioDeviceIOCallbackWithContext(const float* const*, int, float* const* out, int nOut, int n,
                                                                      const juce::AudioIODeviceCallbackContext&) {
    for (int ch = 0; ch < nOut; ++ch) if (out[ch] != nullptr) juce::FloatVectorOperations::clear(out[ch], n);
    if (!owner.busActive_.load() || nOut < 2 || out[0] == nullptr || out[1] == nullptr) return;
    owner.renderBus(out[0], out[1], n);
}

// Audio thread: one acquire load of the gate, then the crossfade of the internal synth's MIDI bus (silence when it is off or
// unavailable) with the reference. A device block larger than the synth chunk is processed in slices, never in a bigger buffer.
void LiveHostComponent::renderBus(float* l, float* r, int n) noexcept {
    const uint64_t g = refGateState_.load(std::memory_order_acquire);
    const bool allowed = (g & 3ULL) == kPhasePlaying;
    synthBus_.beginBlock();
    for (int done = 0; done < n;) {
        const int c = std::min<int>(n - done, MidiSynthBus::kChunk);
        synthBus_.renderChunk(c);
        crossfade_.renderBlock(synthBus_.left(), synthBus_.right(), l + done, r + done, c, allowed);
        done += c;
    }
}

void LiveHostComponent::setInternalSynthWanted(bool on) {
    synthBtn_.setToggleState(on, juce::dontSendNotification);
    synthWanted_.store(on);
    synthBus_.setWanted(on);                                 // the audio thread applies it at its next block (OFF: silence + drop; ON: restore voices, then play)
    if (on) attachAudioBus();                                // no reference needed to hear the arranger
    updateBalanceState();
}

void LiveHostComponent::attachAudioBus() {
    if (busAttached_) return;
    ++attachRequests_;
    if (skipDeviceOpen().load()) return;                     // test seam: count the request, never open CoreAudio
    const juce::String err = adm_.initialise(0, 2, nullptr, true);
    if (err.isNotEmpty()) { updateBalanceState(); return; }
    busAttached_ = true;
    adm_.addAudioCallback(&busCb_);           // calls audioDeviceAboutToStart -> busActive_
    updateBalanceState();
}

void LiveHostComponent::detachAudioBus() {
    adm_.removeAudioCallback(&busCb_);        // blocks until a running callback has returned
    adm_.closeAudioDevice();
    busActive_.store(false);
    synthBus_.shutdown();                     // only now: the callback is gone, so the AudioUnit is torn down without racing the audio thread
    busAttached_ = false;
}

void LiveHostComponent::setAudioBusActiveForTest(double sampleRate, bool active) {
    if (active) applyBusRate(sampleRate);
    else { busRateUnsupported_.store(false); busActive_.store(false); }
    busChanged();
}

// Engine transport -> reference playback. Any thread, atomics only (called by the engine tick thread after every tick, by the
// buttons, and by the 30 Hz timer as a fallback). The reference follows the ACTUAL engine state, never a button alone.
// allowPost=false on the tick thread: it must never touch the driver's post mutex, so a pending stop is submitted by the message
// thread (30 Hz timer, button, async device-stop) instead.
void LiveHostComponent::syncReferenceTransportNow(bool allowPost) noexcept {
    if (syncPausedForTest_.load() || syncBusy_.test_and_set(std::memory_order_acquire)) return;   // another thread is already syncing
    const uint64_t g = refGateState_.load(std::memory_order_acquire);      // BEFORE the transport word: a later device stop makes the CAS below fail
    syncStep(g, driver_.publishedTransportState(), allowPost);             // ONE acquire load: playing, restart generation and drained seq are consistent
    syncBusy_.clear(std::memory_order_release);
}

// Returns true when the command ring accepted a Stop; the Stop's sequence number is kept in stopAckSeq_.
bool LiveHostComponent::tryTransportStop() noexcept {
    if (failStopsForTest_.load() > 0) { failStopsForTest_.fetch_sub(1); return false; }
    const auto r = driver_.post({LiveHostDriver::Cmd::Stop});
    if (!r.ok) return false;
    stopAckSeq_.store(r.seq, std::memory_order_release);
    return true;
}

void LiveHostComponent::syncStep(uint64_t g, uint64_t ts, bool allowPost) noexcept {
    using D = LiveHostDriver;
    const uint64_t epoch = g & ~3ULL, phase = g & 3ULL;
    const bool snap = D::tsPlaying(ts);
    const uint32_t gen = D::tsRestartGen(ts);
    const bool restarted = lastObservedRestartGen_.exchange(gen) != gen;   // the engine (re)started since the last look, even within one tick
    auto cas = [&](uint64_t next) { return refGateState_.compare_exchange_strong(g, next, std::memory_order_acq_rel, std::memory_order_acquire); };
    if (phase == kPhaseHoldNeedsStop) {                                    // the hold cannot be cleared until the stop is ACCEPTED
        if (!allowPost) return;
        if (!stopSubmitInFlight_.test_and_set(std::memory_order_acquire)) {   // single submitter; the phase stays NeedsStop for the whole call
            if (tryTransportStop()) cas(epoch | kPhaseHoldWaitStopped);   // fails if a newer device stop bumped the epoch meanwhile
            stopSubmitInFlight_.clear(std::memory_order_release);
        }
        return;                                                            // never clear on the snapshot that preceded the acceptance
    }
    if (phase == kPhaseHoldWaitStopped) {                                  // clear only when the Stop was executed AND the same word shows stopped
        if (D::tsDrainedSeq(ts) < stopAckSeq_.load(std::memory_order_acquire)) return;
        if (!snap) { heldTicks_.store(0); cas(epoch | kPhaseIdle); }
        else if (heldTicks_.fetch_add(1) >= 20) { heldTicks_.store(0); cas(epoch | kPhaseHoldNeedsStop); }   // engine plays after the Stop (a Start/chord outran it): stop again
        return;
    }
    if (phase == kPhasePlaying && snap && restarted) crossfade_.resetPlayhead();   // the transport restarted (position jump, Start, or Stop+chord in one tick)
    if ((phase == kPhasePlaying) == snap) return;
    if (snap) crossfade_.resetPlayhead();                                  // consumed by the audio thread: the reference restarts at frame 0
    cas(epoch | (snap ? kPhasePlaying : kPhaseIdle));
}

// Audio device stopped (any thread). Unconditional: even a Sync Start chord the snapshot has not shown yet gets the idempotent stop.
void LiveHostComponent::deviceStoppedGate() noexcept {
    busActive_.store(false);
    synthBus_.silenceOffRt();                                // the callback is stopped: reset every voice, drop queued MIDI, no stale audio on restart
    uint64_t g = refGateState_.load(std::memory_order_acquire);
    const bool wasPlaying = (g & 3ULL) == kPhasePlaying || driver_.facade().snapshot().playing;
    while (!refGateState_.compare_exchange_weak(g, ((g & ~3ULL) + kEpochStep) | kPhaseHoldNeedsStop, std::memory_order_acq_rel, std::memory_order_acquire)) {}
    crossfade_.resetPlayhead();
    if (wasPlaying)
        juce::MessageManager::callAsync([self = juce::Component::SafePointer<LiveHostComponent>(this)] { if (self != nullptr) self->onDeviceStopped(); });
}

void LiveHostComponent::onDeviceStopped() {
    syncReferenceTransportNow();
    deviceNoteTicks_ = 90;                                   // ~3 s of honest status text
}

// Bus (re)started or its rate changed: the published reference must match the device rate, so decode + resample it again off-RT.
void LiveHostComponent::busChanged() {
    if (busActive_.load() && refFile_ != juce::File{}) {
        const auto want = uint32_t(crossfade_.sampleRate() + 0.5);
        if (crossfade_.referenceRate() != want) loadReferenceAudioAsync(refFile_);
    }
    updateBalanceState();
}

void LiveHostComponent::updateBalanceState() {
    const bool bus = busActive_.load(), ref = crossfade_.hasReference();
    const bool en = bus && ref;
    const bool synthOn = internalSynthActive();
    const char* synthNote = synthOn ? "MIDI = internal GM synth"
                          : !synthWanted_.load() ? "internal synth off: MIDI side silent here"
                                                 : "internal synth unavailable: MIDI side silent here";
    const juce::String text = busRateUnsupported_.load() ? "Unsupported audio device sample rate"
                            : !bus ? "Audio output bus inactive (no audio output device)"
                            : !ref ? juce::String("Audio output bus active - load a reference WAV (") + synthNote + ")"
                                   : juce::String::fromUTF8("Original \xE2\x86\x94 MIDI (") + synthNote + ")";
    if (balanceSlider_.isEnabled() != en) balanceSlider_.setEnabled(en);
    if (balanceLabel_.getText() != text) balanceLabel_.setText(text, juce::dontSendNotification);
    balanceLabel_.setColour(juce::Label::textColourId, en ? juce::Colours::white : juce::Colours::grey);
    balanceSlider_.setTooltip(en ? "Original (0) to MIDI (100); plays only while the transport runs."
                                 : "Disabled until an audio output bus is active AND a reference WAV is loaded.");
}

void LiveHostComponent::reapRefWorker() {
    bool finished;
    { std::lock_guard<std::mutex> lk(refMu_); finished = !refWorkerRunning_; }
    if (finished && refThread_.joinable()) refThread_.join();    // not running: it is past its last lock, join cannot block on refMu_
}

// Newest request wins: it replaces any queued one and cancels the load in flight (the worker polls refCancel_ while reading and
// decoding). At most ONE reference worker thread exists at any time; it exits when no request is left.
void LiveHostComponent::loadReferenceAudioAsync(const juce::File& f) {
    reapRefWorker();
    refFile_ = f;
    const auto gen = ++refGen_;
    bool start = false;
    {
        std::lock_guard<std::mutex> lk(refMu_);
        if (refStop_) return;
        refPending_ = RefRequest{f, gen};
        refCancel_.store(true);
        if (!refWorkerRunning_) { refWorkerRunning_ = true; start = true; }
    }
    if (start) {
        if (refThread_.joinable()) refThread_.join();    // a previous worker that already left its loop: returns at once
        refThread_ = std::thread([this] { refWorkerMain(); });
    }
}

void LiveHostComponent::refWorkerMain() {
    juce::Component::SafePointer<LiveHostComponent> self(this);
    for (;;) {
        RefRequest req;
        {
            std::lock_guard<std::mutex> lk(refMu_);
            if (refStop_ || !refPending_) { refWorkerRunning_ = false; return; }
            req = *refPending_;
            refPending_.reset();
            refCancel_.store(false);        // under the lock: a newer request sets it again after this point
        }
        std::string err;
        auto loaded = ui::live::ReferenceAudioBuffer::loadWav(req.file.getFullPathName().toStdString(), err, &refCancel_);
        if (loaded) loaded = ui::live::ReferenceAudioBuffer::resampled(*loaded, uint32_t(crossfade_.sampleRate() + 0.5), err, &refCancel_);   // off-RT, to the bus rate
        auto buf = std::make_shared<std::optional<ui::live::ReferenceAudioBuffer>>(std::move(loaded));
        if (err == "cancelled") continue;   // superseded: go straight to the newest request
        juce::MessageManager::callAsync([self, req, buf, err] {
            if (self == nullptr) return;
            self->reapRefWorker();
            if (self->refGen_.load() != req.gen) return;
            if (*buf && (*buf)->sample_rate != uint32_t(self->crossfade_.sampleRate() + 0.5)) {   // device rate moved while decoding
                self->loadReferenceAudioAsync(req.file);                                          // coalesced reload at the current rate
                return;
            }
            std::string perr = err;
            if (*buf && self->crossfade_.publishBuffer(std::move(**buf), &perr)) {
                self->refPeaks_ = self->crossfade_.peaksSnapshot();
                self->refLabel_.setText("Reference: " + req.file.getFileName(), juce::dontSendNotification);
            } else {
                self->refLabel_.setText("Reference load failed: " + juce::String(perr), juce::dontSendNotification);
            }
            self->repaint(self->waveBounds_);
            self->updateBalanceState();
            if (self->autoAttachBus_ && self->crossfade_.hasReference()) self->attachAudioBus();
        });
    }
}

void LiveHostComponent::loadReferenceDialog() {
    chooser_ = std::make_unique<juce::FileChooser>("Select the original-recording WAV", juce::File{}, "*.wav;*.WAV");
    chooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                          [self = juce::Component::SafePointer<LiveHostComponent>(this)](const juce::FileChooser& fc) {
        const juce::File f = fc.getResult();
        if (f != juce::File{} && self != nullptr) self->loadReferenceAudioAsync(f);
    });
}

void LiveHostComponent::loadStyleDialog() {
    chooser_ = std::make_unique<juce::FileChooser>(
        "Select a Yamaha .sty style or a converted Korg Style .mid", juce::File{}, "*.sty;*.STY;*.mid;*.MID");
    const auto flags = juce::FileBrowserComponent::openMode |
                       juce::FileBrowserComponent::canSelectFiles;
    chooser_->launchAsync(flags, [self = juce::Component::SafePointer<LiveHostComponent>(this)](const juce::FileChooser& fc) {
        const juce::File f = fc.getResult();
        if (f == juce::File{} || self == nullptr) return;   // cancelled
        self->loadStyleFileAsync(f);
    });
}

void LiveHostComponent::timerCallback() {
    reapLoadWorkers();
    const auto s = driver_.facade().snapshot();
    // Safety net + UI sync only: the engine tick thread and every button already call syncReferenceTransportNow().
    syncReferenceTransportNow();
    updateBalanceState();

    chordLabel_.setText(formatChord(s), juce::dontSendNotification);
    sectionLabel_.setText("Section: " + juce::String(s.section) +
                          (s.playing ? "  (playing)" : "  (stopped)"),
                          juce::dontSendNotification);
    tempoLabel_.setText("Tempo " + juce::String(s.tempoBpm), juce::dontSendNotification);
    if (tempoModel_.syncFromEngine(s.tempoBpm))
        tempoSlider_.setValue(tempoModel_.displayed(), juce::dontSendNotification);

    // Connection / error status. Transport must NOT stop on device loss; we only
    // surface the state (DOCTRINE 06).
    // A failed CoreMIDI init is not "no device": say so, and how to recover (#23).
    if (!driver_.midiReady()) {
        juce::String which = !driver_.midiInReady() && !driver_.midiOutReady() ? "in+out"
                           : !driver_.midiInReady() ? "in" : "out";
        statusLabel_.setText("MIDI " + which + " unavailable: CoreMIDI init failed. "
                             "Press Refresh to retry; if it persists, restart the app.",
                             juce::dontSendNotification);
        statusLabel_.setColour(juce::Label::textColourId, juce::Colours::red);
    } else {
        juce::String status;
        status << "In: "  << (s.midiInLive  ? "connected" : "none")
               << "   Out: " << (s.midiOutLive ? "connected" : "none")
               << "   rx: " << juce::String(s.receivedMessages)
               << "   tx: " << juce::String(s.dispatchedNotes);
        if (deviceNoteTicks_ > 0) { --deviceNoteTicks_; status = juce::String::fromUTF8("Audio device restarted \xE2\x80\x94 press Play to resume in sync"); }
        statusLabel_.setText(status, juce::dontSendNotification);
        statusLabel_.setColour(juce::Label::textColourId,
                               deviceNoteTicks_ > 0 ? juce::Colours::orange
                               : s.midiOutLive ? juce::Colours::lightgreen
                                               : juce::Colours::orange);
    }

    startBtn_.setColour(juce::TextButton::buttonColourId,
                        s.playing ? juce::Colours::darkgreen
                                  : juce::Colours::darkgrey);
}

void LiveHostComponent::paint(juce::Graphics& g) {
    g.fillAll(juce::Colour(0xff1e1e1e));
    if (waveBounds_.isEmpty()) return;
    g.setColour(juce::Colour(0xff2a2a2a));
    g.fillRect(waveBounds_);
    if (refPeaks_.empty()) return;
    g.setColour(juce::Colour(0xff6fa8dc));
    const float mid = float(waveBounds_.getCentreY()), half = float(waveBounds_.getHeight()) * 0.5f - 1.f;
    for (int x = 0; x < waveBounds_.getWidth(); ++x) {   // UI thread: draws only the precomputed peak array
        const float p = refPeaks_[size_t(x) * refPeaks_.size() / size_t(waveBounds_.getWidth())];
        g.drawVerticalLine(waveBounds_.getX() + x, mid - p * half, mid + p * half);
    }
}

void LiveHostComponent::resized() {
    auto area = getLocalBounds().reduced(12);
    titleLabel_.setBounds(area.removeFromTop(30));
    area.removeFromTop(6);

    // Device row.
    auto devRow = area.removeFromTop(26);
    inLabel_.setBounds(devRow.removeFromLeft(60));
    inputBox_.setBounds(devRow.removeFromLeft(230));
    devRow.removeFromLeft(12);
    outLabel_.setBounds(devRow.removeFromLeft(64));
    outputBox_.setBounds(devRow.removeFromLeft(230));
    area.removeFromTop(6);

    auto styleRow = area.removeFromTop(26);
    loadBtn_.setBounds(styleRow.removeFromLeft(120));
    styleRow.removeFromLeft(8);
    refreshBtn_.setBounds(styleRow.removeFromLeft(90));
    styleRow.removeFromLeft(8);
    resourcesBtn_.setBounds(styleRow.removeFromRight(110));
    styleRow.removeFromRight(6);
    studioBtn_.setBounds(styleRow.removeFromRight(80));
    styleRow.removeFromLeft(4);
    styleLabel_.setBounds(styleRow);
    area.removeFromTop(10);

    chordLabel_.setBounds(area.removeFromTop(48));
    sectionLabel_.setBounds(area.removeFromTop(24));
    area.removeFromTop(8);

    auto tempoRow = area.removeFromTop(28);
    tempoLabel_.setBounds(tempoRow.removeFromLeft(100));
    tempoSlider_.setBounds(tempoRow);
    area.removeFromTop(6);

    auto refRow = area.removeFromTop(26);                 // Original <-> MIDI preview (AIMT-M4)
    refBtn_.setBounds(refRow.removeFromLeft(140));
    synthBtn_.setBounds(refRow.removeFromRight(150));
    refRow.removeFromLeft(8);
    refLabel_.setBounds(refRow);
    area.removeFromTop(2);
    auto balRow = area.removeFromTop(24);
    balanceLabel_.setBounds(balRow.removeFromLeft(430));
    balanceSlider_.setBounds(balRow);
    area.removeFromTop(2);
    waveBounds_ = area.removeFromTop(32);
    area.removeFromTop(10);

    auto transportRow = area.removeFromTop(34);
    for (auto* b : {&startBtn_, &stopBtn_, &syncBtn_}) {
        b->setBounds(transportRow.removeFromLeft(110));
        transportRow.removeFromLeft(6);
    }
    area.removeFromTop(8);

    // two rows so every section button stays inside the default 720 px window (no right-edge clipping)
    auto sectionRow = area.removeFromTop(34);
    for (auto* b : {&introBtn_, &intro2Btn_, &intro3Btn_}) {
        b->setBounds(sectionRow.removeFromLeft(62));
        sectionRow.removeFromLeft(4);
    }
    sectionRow.removeFromLeft(6);
    for (auto* b : {&varA_, &varB_, &varC_, &varD_}) {
        b->setBounds(sectionRow.removeFromLeft(44));
        sectionRow.removeFromLeft(4);
    }
    area.removeFromTop(6);
    auto sectionRow2 = area.removeFromTop(34);
    fillBtn_.setBounds(sectionRow2.removeFromLeft(64));
    sectionRow2.removeFromLeft(6);
    breakBtn_.setBounds(sectionRow2.removeFromLeft(64));
    sectionRow2.removeFromLeft(6);
    for (auto* b : {&endingBtn_, &ending2Btn_, &ending3Btn_}) {
        b->setBounds(sectionRow2.removeFromLeft(68));
        sectionRow2.removeFromLeft(4);
    }
    sectionRow2.removeFromLeft(10);
    autoFillBtn_.setBounds(sectionRow2.removeFromLeft(100));
    area.removeFromTop(10);

    auto bottom = area.removeFromTop(34);
    panicBtn_.setBounds(bottom.removeFromLeft(140));
    statusLabel_.setBounds(bottom);
}

StudioComponent* LiveHostComponent::showStudio() {
    if (!studioWindow_) {
        struct Window : juce::DocumentWindow {
            explicit Window(std::function<void()> showHost)
                : DocumentWindow("AI Music Studio", juce::Colours::black, DocumentWindow::allButtons) {
                setUsingNativeTitleBar(true);
                setContentOwned(new StudioComponent(std::move(showHost)), true);
                setResizable(true, true);
                setResizeLimits(1100, 700, 4096, 4096);
                centreWithSize(getWidth(), getHeight());
            }
            void closeButtonPressed() override { setVisible(false); }
            void visibilityChanged() override {
                DocumentWindow::visibilityChanged();
                if (auto* m = juce::MenuBarModel::getMacMainMenu()) m->menuItemsChanged();
            }
            void activeWindowStatusChanged() override {
                DocumentWindow::activeWindowStatusChanged();
                if (auto* m = juce::MenuBarModel::getMacMainMenu()) m->menuItemsChanged();
            }
        };
        studioWindow_ = std::make_unique<Window>([this] { if (auto* w = getTopLevelComponent()) w->toFront(true); });
    }
    studioWindow_->setVisible(true);
    studioWindow_->toFront(true);
    return studio();
}

ResourcesComponent* LiveHostComponent::resources() const {
    return resourcesWindow_ ? dynamic_cast<ResourcesComponent*>(resourcesWindow_->getContentComponent()) : nullptr;
}
StudioComponent* LiveHostComponent::studio() const {
    return studioWindow_ ? dynamic_cast<StudioComponent*>(studioWindow_->getContentComponent()) : nullptr;
}

void LiveHostComponent::confirmQuit(std::function<void()> quit) {
    auto* res = resources();
    auto* studio = this->studio();
    if (!studio && res && res->busy()) studio = showStudio();   // the quit guard's Wait / Cancel / Keep Working prompt lives there
    if (!studio) { quit(); return; }
    if (res) studio->setOtherWork("work in the Sounds & Resources window (Generate, Backup KST or a render)", [res] { return res->busy(); },
                                  [res] { res->cancelJobs(); });
    if (!studio->requestQuit(std::move(quit))) {   // deferred: show where the choice is
        studioWindow_->setVisible(true);
        studioWindow_->toFront(true);
    }
}

} // namespace ai_arranger::app
