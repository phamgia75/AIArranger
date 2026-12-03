#pragma once

// LiveHostDriver (Gate 2) — the Mac live-performance reference host's engine
// pump. Unlike the output-only Gate 14 EngineDriver, this drives the portable
// LiveEngineFacade end-to-end: a real CoreMIDI keyboard feeds chords in, the
// engine scheduler feeds a CoreMIDI destination out, and the UI polls the
// facade's atomic snapshot. CoreMIDI lives ONLY in the platform adapters
// (CoreMidiIn / CoreMidiOutputProvider); the facade + engine stay portable.
//
// Threading:
//   - hiResTimerCallback() (this timer thread) is the SOLE producer of the
//     engine's control queue. It drains the facade's two SPSC queues (UI + MIDI
//     input) inside tick(), advances the engine, and pumps output.
//   - The UI thread posts commands via facade() (lock-free SPSC) and reads a
//     thread-safe atomic snapshot().
//   - The CoreMIDI read thread routes messages onto the facade's input queue.
//
// No malloc / lock / ObjC in the timer callback or the CoreMIDI read callback. The
// tick's snapshot publish is a lock-free seqlock (session/seqlock_snapshot.h).

#include <algorithm>
#include <array>
#include <atomic>
#include <mutex>
#include <juce_core/juce_core.h>
#include "session/live_engine_facade.h"
#include "engine/midi/coremidi_in.h"
#include "engine/chord/fingered_detector.h"
#include "midi/coremidi/coremidi_output_provider.h"

namespace ai_arranger::app {

// Forwards everything to the real CoreMidiIn and keeps a copy of the facade's sink so a test can deliver a synthetic message to
// it. The facade's input queue is SPSC, so there must never be two producers: test input is a MODE. enableTestInput() disconnects
// the hardware source and detaches the hardware sink (setSink(nullptr) waits for an in-flight read callback), after which only
// injectForTest() can reach the sink; selectSource(>=0) is refused while the mode is on, and injectForTest() is refused while it is
// off. apps/macos only; src/engine is untouched.
class InputTap final : public midi::IMidiInputSource {
public:
    explicit InputTap(midi::CoreMidiIn& in) : in_(in) {}
    void setSink(MessageSink s) noexcept override {
        std::lock_guard<std::mutex> lk(mu_);
        sink_ = s;
        if (testMode_) return;                                    // hardware stays detached while test input is on
        in_.setSink(std::move(s));
    }
    std::vector<midi::MidiSourceInfo> enumerateSources() const noexcept override { return in_.enumerateSources(); }
    int  sourceCount() const noexcept override { return in_.sourceCount(); }
    bool selectSource(int i) noexcept override {
        std::lock_guard<std::mutex> lk(mu_);
        if (testMode_ && i >= 0) return false;                    // a second producer is refused
        return in_.selectSource(i);
    }
    int  selectedSource() const noexcept override { return in_.selectedSource(); }
    bool hasLiveSource() const noexcept override { return in_.hasLiveSource(); }
    uint64_t receivedCount() const noexcept override { return in_.receivedCount(); }
    bool enableTestInput() {
        std::lock_guard<std::mutex> lk(mu_);
        if (testMode_) return true;
        in_.selectSource(-1);                                     // disconnect the hardware source
        in_.setSink(nullptr);                                     // quiesce: no read callback can still be inside the sink after this
        testMode_ = true;
        return !in_.hasLiveSource();
    }
    void disableTestInput() {
        std::lock_guard<std::mutex> lk(mu_);
        if (!testMode_) return;
        testMode_ = false;
        if (sink_) in_.setSink(sink_);
    }
    bool testInputEnabled() const { std::lock_guard<std::mutex> lk(mu_); return testMode_; }
    bool injectForTest(const midi::MidiInputMessage& m) {
        std::lock_guard<std::mutex> lk(mu_);
        if (!testMode_ || !sink_) return false;
        sink_(m);
        return true;
    }
private:
    midi::CoreMidiIn& in_;
    mutable std::mutex mu_;
    MessageSink sink_;
    bool testMode_ = false;
};

class LiveHostDriver : private juce::HighResolutionTimer {
public:
    LiveHostDriver() : facade_(&input_tap_, &midi_out_) {}
    ~LiveHostDriver() override { stop(); }

    void start() {
        if (running_) return;
        initMidi();                              // a failure is surfaced, not fatal (#23)
        facade_.setChordScanMode(&detector_);   // fingered chord detection by default
        facade_.start();                         // boots engine + wires input sink
        startTimer(1);                           // ~1 ms engine tick (MIDI only, no DSP)
        running_ = true;
    }

    void stop() {
        if (!running_) return;
        stopTimer();   // tick thread quiesced: engine is single-threaded here now
        // Silence the output device SYNCHRONOUSLY before detaching MIDI, so closing
        // while playing never leaves hanging notes. panic() = all-sound-off (CC120)
        // per active channel + clock stop; tick(0) drains+pumps it onto the output
        // queue now (with the tick thread stopped, enqueuing Stop alone would never
        // be pumped). CoreMidiOut::shutdown() then drains that queue before joining,
        // so the CC120 reaches the endpoint before the port is disposed.
        postAndWaitDrained({Cmd::Panic});   // best effort: shutdown proceeds even if it times out
        // N1 (review #27): disconnect the CoreMIDI source BEFORE the facade clears
        // the input sink (the sink teardown itself now also drains in-flight reads).
        midi_in_.selectSource(-1);
        facade_.stop();
        midi_in_.shutdown();
        midi_out_.shutdown();
        running_ = false;
    }

    // Load a new style safely while the engine may be running. loadStyle() copy-
    // assigns the whole StyleDefinition and repoints the sequencer, which the
    // portable facade treats as non-realtime — so it must NOT run concurrently
    // with the tick thread. stopTimer() blocks until any in-flight
    // hiResTimerCallback() has returned (JUCE: "may block while it waits for
    // pending callbacks to complete. Once it returns, no more callbacks will be
    // made"), so the swap runs with the tick thread fully quiesced. The tick is
    // always restarted (RAII, even if the swap throws), and the transport is left
    // stopped — the UI must press Start again. Caller passes an already-parsed
    // style, so a bad file never reaches here and the old style is untouched.
    // Returns false (style NOT loaded, old style untouched) when the Stop could not be executed in time.
    bool reloadStyle(const uasf::StyleDefinition& style) {
        if (!running_) {                 // no tick thread yet: nothing to race
            facade_.loadStyle(style);
            return true;
        }
        stopTimer();                     // quiesce: waits for the in-flight tick
        // Restart the tick on every exit path (normal return or exception).
        struct TickGuard { LiveHostDriver* d; ~TickGuard() { d->restartTick(); } } guard{this};
        // The engine is now single-threaded on this (message) thread.
        if (!postAndWaitDrained({Cmd::Stop})) return false;   // Stop must REALLY have run (a backlog may sit ahead of it)
        facade_.loadStyle(style);        // safe swap: no concurrent reader, clock stopped
        return true;                     // transport left stopped; tick restarts via guard.
    }

    // Switch the MIDI output safely while the engine may be running. Quiesce the
    // tick thread, then panic (all-sound-off + clear the engine's active-note
    // tracking so no leftover note-off later targets the NEW device) and stop the
    // transport, then repoint the output — selectDestination() silences the OLD
    // device synchronously first, so its all-notes-off never leaks to the new one.
    // Transport is left stopped after the switch (press Start to resume).
    // Returns false (output NOT switched) when the Panic could not be executed in time.
    bool switchOutput(int index) {
        if (!running_) {                 // no tick thread yet: plain select
            facade_.selectMidiOutput(index);
            return true;
        }
        stopTimer();                     // quiesce: waits for the in-flight tick
        struct TickGuard { LiveHostDriver* d; ~TickGuard() { d->restartTick(); } } guard{this};
        if (!postAndWaitDrained({Cmd::Panic})) return false;   // stop + all-sound-off must REALLY have run before the old device is released
        facade_.selectMidiOutput(index); // silences old device, then attaches new
        return true;                     // transport left stopped; tick restarts via guard.
    }

    // Re-attempt a failed CoreMIDI init (#23) — manual (Refresh), never a loop.
    // Each side's initialize() is a no-op once it has succeeded. The tick thread
    // is quiesced while the output starts its dispatch thread under the engine.
    // Returns midiReady(). In #21's measurements a process whose client creation
    // failed did not recover in-process, so the UI also says to restart.
    bool retryMidi() {
        if (midiReady()) return true;
        if (!running_) { initMidi(); return midiReady(); }
        stopTimer();
        struct TickGuard { LiveHostDriver* d; ~TickGuard() { d->restartTick(); } } guard{this};
        initMidi();
        return midiReady();
    }
    bool midiInReady()  const noexcept { return midi_in_ok_; }
    bool midiOutReady() const noexcept { return midi_out_ok_; }
    bool midiReady()    const noexcept { return midi_in_ok_ && midi_out_ok_; }

    // ── Accessors for the UI ──────────────────────────────────────────
    // Commands are posted lock-free; the snapshot is read through the facade as a
    // thread-safe atomic; enumeration is read straight off the platform adapters.
    session::LiveEngineFacade&    facade()  noexcept { return facade_; }
    midi::CoreMidiIn&             midiIn()  noexcept { return midi_in_; }
    midi::CoreMidiOutputProvider& midiOut() noexcept { return midi_out_; }
    InputTap&                     inputTap() noexcept { return input_tap_; }
    void pauseTickForTest(bool p) noexcept { tickPaused_.store(p); }

    // ── Command posting (message thread / stop submitter) ───────────────
    // Commands go through a bounded SPSC ring: post() callers are serialised by postMu_ (never taken by the tick thread), the tick
    // thread is the only consumer and takes no lock and never spins. A full ring REJECTS the command ({false,0}); an unread slot is
    // never overwritten. seq numbers (>= 1) follow ring order.
    enum class Cmd : uint8_t { Start, Stop, SyncStart, Panic, Intro, Fill, Break, Ending, Variation };
    struct Command { Cmd cmd; int arg = 0; };
    struct PostResult { bool ok; uint64_t seq; };
    PostResult post(Command c) noexcept {
        std::lock_guard<std::mutex> lk(postMu_);
        const uint64_t tail = tail_.load(std::memory_order_relaxed);
        if (tail - head_.load(std::memory_order_acquire) >= kRing) return {false, 0};
        const uint64_t seq = ++nextSeq_;
        ring_[tail % kRing] = {c, seq};
        tail_.store(tail + 1, std::memory_order_release);
        return {true, seq};
    }
    // A user Stop / PANIC that found the ring full must never be lost: the tick thread executes these flags (lock-free) and clears each
    // one only when the facade accepted the command.
    // Each request takes a fresh seq under postMu_ (greater than every command already in the ring) and raises a monotonic watermark that is
    // never reset: the tick thread runs the request only after every ring entry with a smaller seq, and tracks its own executed mark.
    void requestUrgentStop() noexcept  { std::lock_guard<std::mutex> lk(postMu_); urgentStopSeq_.store(++nextSeq_, std::memory_order_release); }
    void requestUrgentPanic() noexcept { std::lock_guard<std::mutex> lk(postMu_); urgentPanicSeq_.store(++nextSeq_, std::memory_order_release); }
    bool urgentPending() const noexcept { return urgentStopSeq_.load(std::memory_order_acquire) > urgentStopExecutedSeq_ || urgentPanicSeq_.load(std::memory_order_acquire) > urgentPanicExecutedSeq_; }
    // Post and wait until the engine has EXECUTED the command. Only while the timer is stopped (this thread is then the sole consumer).
    // Bounded: 64 ticks x 128 commands is far more than the 512-slot ring; false = timed out / rejected, the caller must fail closed.
    bool postAndWaitDrained(Command c) noexcept {
        constexpr int kWaitTicks = 64;
        PostResult r{false, 0};
        for (int i = 0; i < kWaitTicks && !(r = post(c)).ok; ++i) tickOnce(0);   // full ring: drain some first
        for (int i = 0; r.ok && i < kWaitTicks && drainedSeq_ < r.seq; ++i) tickOnce(0);
        return r.ok && drainedSeq_ >= r.seq;
    }
    // ONE word published by the tick thread after every tick (release) and read with ONE acquire load, so playing, the restart
    // generation and the executed-command sequence are always mutually consistent:
    //   bit 0 = engine playing after the tick, bits 1..15 = restart generation, bits 16.. = seq of the last command the engine executed.
    uint64_t publishedTransportState() const noexcept { return published_.load(std::memory_order_acquire); }
    static bool tsPlaying(uint64_t ts) noexcept { return (ts & 1ULL) != 0; }
    static uint32_t tsRestartGen(uint64_t ts) noexcept { return uint32_t((ts >> 1) & 0x7FFFULL); }
    static uint64_t tsDrainedSeq(uint64_t ts) noexcept { return ts >> 16; }
    static uint64_t packTransportState(uint64_t drainedSeq, uint32_t gen, bool playing) noexcept {
        return (drainedSeq << 16) | (uint64_t(gen & 0x7FFFU) << 1) | (playing ? 1ULL : 0ULL);
    }
    void setUrgentHookForTest(void (*fn)(void*), void* ctx) noexcept { urgentHook_ = fn; urgentHookCtx_ = ctx; }   // one-shot, tick thread / stepped ticks only
    void stepTickForTest() noexcept { tickOnce(48); if (tickHook_) tickHook_(tickCtx_); }   // one engine tick + sync hook, for a paused timer
    bool isRunning() const noexcept { return running_; }
    // Called on the engine tick thread right after every tick (atomics only, no allocation or lock). Set before start().
    void setTickHook(void (*fn)(void*), void* ctx) noexcept { tickHook_ = fn; tickCtx_ = ctx; }

private:
    static constexpr uint64_t kRing = 512;
    // At most 128 commands per tick: the facade's command queue (256) and the adapter queue (255) are both emptied by one tick, so
    // every command accepted here is EXECUTED in this same tick (nothing carries over, so the published sequence is exact).
    static constexpr int kMaxDrain = 128;

    bool apply(const Command& c) noexcept {
        switch (c.cmd) {
            case Cmd::Start:     return facade_.transportStart();
            case Cmd::Stop:      return facade_.transportStop();
            case Cmd::SyncStart: return facade_.syncStart();
            case Cmd::Panic:     return facade_.panic();
            case Cmd::Intro:     return facade_.intro(c.arg);
            case Cmd::Fill:      return facade_.fill();
            case Cmd::Break:     return facade_.breakSection();
            case Cmd::Ending:    return facade_.ending(c.arg);
            case Cmd::Variation: return facade_.setVariation(c.arg);
        }
        return false;
    }

    // One engine tick (tick thread, or the message thread while the timer is stopped). Lock-free, no spin.
    void tickOnce(uint32_t samples) noexcept {
        uint64_t head = head_.load(std::memory_order_relaxed);
        // Ordering (producers serialise under postMu_): a request's seq store happens-before the tail store of every later post, and every
        // earlier post's tail store happens-before the request. So: tail1 FIRST (a newer entry seen in it implies its older urgent request is seen
        // by the target loads below, i.e. nothing can overtake the request), then the targets, then tail2 (an entry older than a seen target is
        // visible in it, i.e. the request never runs before an older queued command). Draining is bounded by tail1, readiness uses tail2.
        const uint64_t tail = tail_.load(std::memory_order_acquire);
        const uint64_t targetStop = urgentStopSeq_.load(std::memory_order_acquire), targetPanic = urgentPanicSeq_.load(std::memory_order_acquire);
        if (urgentHook_) { auto h = urgentHook_; urgentHook_ = nullptr; h(urgentHookCtx_); }   // test seam: a request lands mid-tick
        const uint64_t tail2 = tail_.load(std::memory_order_acquire);
        const bool pendStop = targetStop > urgentStopExecutedSeq_, pendPanic = targetPanic > urgentPanicExecutedSeq_;
        uint64_t limit = UINT64_MAX;                             // entries posted after a pending urgent request wait until it has run
        if (pendStop) limit = std::min(limit, targetStop);
        if (pendPanic) limit = std::min(limit, targetPanic);
        bool sawStop = false, sawStart = false;
        for (int n = 0; head != tail && n < kMaxDrain; ++n) {
            const Slot& s = ring_[head % kRing];
            if (s.seq > limit) break;
            if (!apply(s.cmd)) break;                            // facade full: leave it at the head for the next tick
            drainedSeq_ = s.seq;
            sawStop  = sawStop  || s.cmd.cmd == Cmd::Stop || s.cmd.cmd == Cmd::Panic;   // PANIC stops the transport too
            sawStart = sawStart || s.cmd.cmd == Cmd::Start;
            ++head;
        }
        head_.store(head, std::memory_order_release);
        // An urgent request runs only when every older ring entry has been executed (ring empty, or its head is newer than the request).
        const auto ready = [&](uint64_t t) { return head == tail2 || ring_[head % kRing].seq > t; };
        if (pendStop && ready(targetStop) && facade_.transportStop()) { urgentStopExecutedSeq_ = targetStop; drainedSeq_ = std::max(drainedSeq_, targetStop); sawStop = true; }
        if (pendPanic && ready(targetPanic) && facade_.panic()) { urgentPanicExecutedSeq_ = targetPanic; drainedSeq_ = std::max(drainedSeq_, targetPanic); sawStop = true; }
        facade_.tick(samples);
        const auto snap = facade_.snapshot();
        // A restart is invisible in `playing` alone (Stop+Start or Stop+Sync-Start chord in one tick, position 0 before and after).
        if (snap.playing && (!prevPlaying_ || sawStop || sawStart || snap.positionTicks < prevPos_)) ++restartGen_;
        prevPlaying_ = snap.playing;
        prevPos_ = snap.positionTicks;
        published_.store(packTransportState(drainedSeq_, restartGen_, snap.playing), std::memory_order_release);
    }

    void hiResTimerCallback() override { if (tickPaused_.load()) return; tickOnce(48 /* ~1 ms @ 48 kHz */); if (tickHook_) tickHook_(tickCtx_); }

    void initMidi() {
        midi_in_ok_  = midi_in_.initialize("AI Arranger");
        midi_out_ok_ = midi_out_.initialize("AI Arranger");
    }

    // Restart the engine tick (member access to the protected base method, so the
    // RAII TickGuard in reloadStyle() can re-arm it on any exit path).
    void restartTick() noexcept { startTimer(1); }

    // Declared before facade_: the facade constructor captures &midi_in_/&midi_out_.
    midi::CoreMidiIn             midi_in_;
    midi::CoreMidiOutputProvider midi_out_;
    InputTap                     input_tap_{midi_in_};
    chord::FingeredDetector      detector_;
    session::LiveEngineFacade    facade_;
    struct Slot { Command cmd{Cmd::Panic}; uint64_t seq = 0; };
    std::array<Slot, 512> ring_{};
    std::atomic<uint64_t> head_{0}, tail_{0};          // consumer / producer counters (slot = counter % kRing)
    std::mutex postMu_;                                // post() callers only; never the tick thread
    uint64_t nextSeq_ = 0;                             // under postMu_
    uint64_t drainedSeq_ = 0;
    int64_t  prevPos_ = 0;            // tick thread only
    uint32_t restartGen_ = 0;                          // tick thread only
    bool prevPlaying_ = false;
    std::atomic<uint64_t> published_{0};
    std::atomic<uint64_t> urgentStopSeq_{0}, urgentPanicSeq_{0};   // monotonic, never reset
    void (*urgentHook_)(void*) = nullptr;
    void* urgentHookCtx_ = nullptr;
    uint64_t urgentStopExecutedSeq_ = 0, urgentPanicExecutedSeq_ = 0;   // tick thread only
    std::atomic<bool> tickPaused_{false};   // test seam: lets a test queue several commands that then drain in ONE tick
    void (*tickHook_)(void*) = nullptr;
    void* tickCtx_ = nullptr;
    bool                         running_{false};
    bool                         midi_in_ok_{false};    // message thread only
    bool                         midi_out_ok_{false};
};

} // namespace ai_arranger::app
