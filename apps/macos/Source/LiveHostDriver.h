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
#include <thread>
#include <juce_core/juce_core.h>
#include "session/live_engine_facade.h"
#include "engine/midi/coremidi_in.h"
#include "engine/chord/fingered_detector.h"
#include "midi/coremidi/coremidi_output_provider.h"
#include "midi/midi_input_router.h"
#include "MidiSynthBus.h"

namespace ai_arranger::app {

// Forwards everything to the real CoreMidiIn and keeps a copy of the facade's sink so a test can deliver a synthetic message to
// it. The facade's input queue is SPSC, so there must never be two producers: test input is a MODE. enableTestInput() disconnects
// the hardware source and detaches the hardware sink (setSink(nullptr) waits for an in-flight read callback), after which only
// injectForTest() can reach the sink; selectSource(>=0) is refused while the mode is on, and injectForTest() is refused while it is
// off. apps/macos only; src/engine is untouched.
//
// Input is BUFFERED here (SPSC, 256 messages; a full buffer drops like the facade's own queue does) and handed to the facade's sink by
// drainToFacade(), which LiveHostDriver::tickOnce() calls on the tick thread right before the engine step that should see it. That keeps
// a chord that arrived in the same tick as Stop + Start / Sync Start out of the engine until the transport commands have run in order.
// The facade sink is only (re)set while the tick is quiesced (facade start / stop), so drainToFacade() reads it without a lock.
class InputTap final : public midi::IMidiInputSource {
public:
    explicit InputTap(midi::CoreMidiIn& in) : in_(in) {}
    void setSink(MessageSink s) noexcept override {
        std::lock_guard<std::mutex> lk(mu_);
        sink_ = s;
        if (testMode_) return;                                    // hardware stays detached while test input is on
        in_.setSink(s ? MessageSink([this](const midi::MidiInputMessage& m) { buffer(m); }) : MessageSink{});   // nullptr must still reach CoreMidiIn: it waits for in-flight reads
    }
    // Tick thread (or the message thread while the timer is stopped): forward what is buffered to the facade's sink, at most
    // min(maxPush, kMaxForwardPerTick) messages per call; the rest carries to the next tick. The caller passes what is left of the facade's
    // 255-slot adapter queue after this tick's commands (see LiveHostDriver::tickOnce), so commands + input never exceed it.
    // Returns the number forwarded.
    //
    // Overflow protocol (same as MidiEventRing): every message gets seq = ++producerSeq_, is folded into the producer's InputState (held
    // keys, pedal, newest CC123 seq), enqueued, the state is then published through a wait-free triple buffer, and ONLY THEN a drop raises
    // overflowSeq_. The consumer reads overflowSeq_, then the snapshot (snap.seq >= overflowSeq_), then the ring tail; it discards exactly
    // the queued messages with seq <= snap.seq and stages the delta between what the facade was told and the snapshot: CC123 first (if one
    // is newer than the last forwarded), pedal up, Note Off / Note On, pedal down. Messages with seq > snap.seq stay queued in order and
    // are forwarded after the staged delta is fully sent. (CC123 is the engine's PANIC: transport stop; it does not release held keys.)
    static constexpr uint32_t kMaxForwardPerTick = 128;
    uint32_t drainToFacade(uint32_t maxPush = kMaxForwardPerTick) noexcept {
        uint32_t budget = std::min(maxPush, kMaxForwardPerTick);
        const uint32_t total = budget;
        const uint64_t ov = overflowSeq_.load(std::memory_order_acquire);           // 1: overflow seq
        if (ov > recoveredOv_) {
            if (stateMid_.load(std::memory_order_relaxed) & kFresh) stateRead_ = uint8_t(stateMid_.exchange(stateRead_, std::memory_order_acq_rel) & 3);   // 2: snapshot
            target_ = stateSlots_[stateRead_];
            const uint32_t tail = qTail_.load(std::memory_order_acquire);            // 3: tail
            uint32_t h = qHead_.load(std::memory_order_relaxed);
            while (h != tail && q_[h % kQ].seq <= target_.seq) ++h;                  // covered by the snapshot
            qHead_.store(h, std::memory_order_release);
            recoveredOv_ = std::max(target_.seq, ov); reconciling_ = true;
            if (auto f = reconcileHook_.load(std::memory_order_acquire)) f(reconcileHookCtx_.load(std::memory_order_relaxed));   // test seam
        }
        if (reconciling_ && !reconcile(budget)) return total - budget;              // out of budget: continue next tick
        const uint32_t tail = qTail_.load(std::memory_order_acquire);                // one tail snapshot: a refilling producer cannot stretch this call
        for (uint32_t h = qHead_.load(std::memory_order_relaxed); budget && h != tail; ++h, --budget) {
            const Entry e = q_[h % kQ];
            qHead_.store(h + 1, std::memory_order_release);
            forward(e.m, e.seq);
        }
        return total - budget;
    }
    uint32_t overflowCountForTest() const noexcept { return uint32_t(overflowSeq_.load(std::memory_order_acquire)); }
    // Test seam: runs right after the overflow discard, before the staged delta is sent (set only while no producer thread runs).
    void setReconcileHookForTest(void (*fn)(void*), void* ctx) noexcept { reconcileHookCtx_.store(ctx, std::memory_order_relaxed); reconcileHook_.store(fn, std::memory_order_release); }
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
        if (sink_) in_.setSink(MessageSink([this](const midi::MidiInputMessage& m) { buffer(m); }));
    }
    bool testInputEnabled() const { std::lock_guard<std::mutex> lk(mu_); return testMode_; }
    bool injectForTest(const midi::MidiInputMessage& m) {
        std::lock_guard<std::mutex> lk(mu_);
        if (!testMode_ || !sink_) return false;
        buffer(m);
        return true;
    }
private:
    static constexpr uint32_t kQ = 256;
    struct Entry { midi::MidiInputMessage m; uint64_t seq = 0; };
    // A line-for-line mirror of what PerformerAdapter keeps (read-only check of performer_adapter.cpp): `held_` is a sorted MULTISET of lower-zone
    // notes (a repeated pitch is inserted again; at most 16 entries in total refuse new ones), `sustained_` a SET of pitches. Note On (< split 60,
    // nothing in the app changes it): drop the pitch from sustained, refused at 16 held entries, else one more copy. Note Off: pedal down: the
    // pitch becomes sustained if it is held at all and the copies stay; pedal up: one copy goes. Pedal down: just the flag; pedal up (from down):
    // one copy of every sustained pitch goes and sustained is emptied. CC123 touches none of it. Producer and consumer fold messages identically.
    static constexpr uint8_t kSplitPoint = 60;
    static constexpr int kMaxKeys = 16;
    struct InputState {
        uint64_t seq = 0, sust = 0, cc123Seq = 0; uint8_t held[kSplitPoint] = {}; uint8_t total = 0; bool sustain = false;
        void apply(const midi::MidiInputMessage& m) noexcept {
            const uint8_t n = m.data1 & 0x7F;
            if (m.type == midi::MidiInMsgType::NoteOn) {
                if (n >= kSplitPoint) return;
                sust &= ~(1ULL << n);
                if (total >= kMaxKeys) return;
                ++held[n]; ++total;
            } else if (m.type == midi::MidiInMsgType::NoteOff) {
                if (n >= kSplitPoint || !held[n]) return;
                if (sustain) sust |= 1ULL << n;
                else { --held[n]; --total; }
            } else if (m.type == midi::MidiInMsgType::ControlChange && m.data1 == midi::kCcSustain) {
                const bool on = m.data2 >= 64;
                if (on == sustain) return;
                sustain = on;
                if (!on) { for (uint8_t p = 0; p < kSplitPoint; ++p) if ((sust >> p) & 1) { --held[p]; --total; } sust = 0; }
            }
        }
    };
    // single producer: the CoreMIDI read thread, or injectForTest under mu_. Order: seq, state, enqueue, publish, THEN the drop is reported.
    void buffer(const midi::MidiInputMessage& m) noexcept {
        const uint64_t seq = ++producerSeq_;
        prod_.apply(m);
        if (m.type == midi::MidiInMsgType::ControlChange && m.data1 == midi::kCcAllNotesOff) prod_.cc123Seq = seq;
        prod_.seq = seq;
        const uint32_t t = qTail_.load(std::memory_order_relaxed);
        const bool pushed = t - qHead_.load(std::memory_order_acquire) < kQ;
        if (pushed) { q_[t % kQ] = {m, seq}; qTail_.store(t + 1, std::memory_order_release); }
        stateSlots_[stateWrite_] = prod_;                              // publish: wait-free triple buffer
        stateWrite_ = uint8_t(stateMid_.exchange(uint8_t(stateWrite_ | kFresh), std::memory_order_acq_rel) & 3);
        if (!pushed) overflowSeq_.store(seq, std::memory_order_release);
    }
    void forward(const midi::MidiInputMessage& m, uint64_t seq) noexcept {   // consumer: hand to the facade and remember what it has been told
        cons_.apply(m);
        if (m.type == midi::MidiInMsgType::ControlChange && m.data1 == midi::kCcAllNotesOff) lastCc123_ = std::max(lastCc123_, seq);
        if (sink_) sink_(m);
    }
    // true = the staged snapshot is fully delivered; false = budget exhausted. Each step is recomputed from what was actually forwarded (cons_):
    //   CC123 first. Pedal down: under it nothing can be released, so lift it when the target has no pedal, a stale sustained pitch, or fewer
    //   copies of a pitch; else press missing copies, then Note Off the pitches the target sustains. Pedal up: Note Off surplus copies, Note On
    //   missing copies, then pedal down if the target has it (its sustained pitches are rebuilt by the Note Offs above). A press never exceeds
    //   16 because the pressed copies stay within the target's; every step moves one counter toward the target, so it terminates.
    bool reconcile(uint32_t& budget) noexcept {
        const InputState& t = target_; const InputState& c = cons_;
        for (;;) {
            midi::MidiInMsgType type = midi::MidiInMsgType::ControlChange; uint8_t d1 = 0, d2 = 0; uint64_t seq = 0;
            int fewer = -1, more = -1;                                                 // first pitch with fewer / more copies than the target
            for (int p = kSplitPoint - 1; p >= 0; --p) { if (c.held[p] < t.held[p]) fewer = p; if (c.held[p] > t.held[p]) more = p; }
            if (t.cc123Seq > lastCc123_) { d1 = midi::kCcAllNotesOff; seq = t.cc123Seq; }
            else if (c.sustain) {
                if (!t.sustain || (c.sust & ~t.sust) || more >= 0) { d1 = midi::kCcSustain; d2 = 0; }
                else if (fewer >= 0) { type = midi::MidiInMsgType::NoteOn; d1 = uint8_t(fewer); d2 = 100; }
                else if (t.sust & ~c.sust) { type = midi::MidiInMsgType::NoteOff; d1 = uint8_t(__builtin_ctzll(t.sust & ~c.sust)); }
                else { reconciling_ = false; return true; }
            } else {
                if (more >= 0) { type = midi::MidiInMsgType::NoteOff; d1 = uint8_t(more); }
                else if (fewer >= 0) { type = midi::MidiInMsgType::NoteOn; d1 = uint8_t(fewer); d2 = 100; }
                else if (t.sustain) { d1 = midi::kCcSustain; d2 = 127; }
                else { reconciling_ = false; return true; }
            }
            if (!budget) return false;
            midi::MidiInputMessage m; m.type = type; m.data1 = d1; m.data2 = d2; forward(m, seq); --budget;
        }
    }
    static constexpr uint8_t kFresh = 0x80;
    InputState prod_{};                                               // producer only
    std::array<InputState, 3> stateSlots_{};                          // triple buffer: stateWrite_ (producer), stateMid_ (hand-over), stateRead_ (consumer)
    std::atomic<uint8_t> stateMid_{1};
    uint8_t stateWrite_ = 0, stateRead_ = 2;
    uint64_t producerSeq_ = 0;
    std::atomic<uint64_t> overflowSeq_{0};
    InputState cons_{}; uint64_t lastCc123_ = 0;                      // consumer: what the facade has been told
    InputState target_{};                                             // consumer: the staged snapshot
    uint64_t recoveredOv_ = 0; bool reconciling_ = false;
    std::atomic<void (*)(void*)> reconcileHook_{nullptr};
    std::atomic<void*> reconcileHookCtx_{nullptr};
    std::array<Entry, kQ> q_{};
    std::atomic<uint32_t> qHead_{0}, qTail_{0};
    midi::CoreMidiIn& in_;
    mutable std::mutex mu_;
    MessageSink sink_;
    bool testMode_ = false;
};

class LiveHostDriver : private juce::HighResolutionTimer {
public:
    LiveHostDriver() : facade_(&input_tap_, &tap_) {}   // the engine sends through the tap: CoreMIDI first, then the internal-synth ring (AIMT-M4C)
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
    TapMidiOutputProvider&        synthTap() noexcept { return tap_; }
    // Returning from pauseTickForTest(true) guarantees no timer tick is running or will start (test thread only, never the tick thread).
    void pauseTickForTest(bool p) noexcept {
        tickPaused_.store(p, std::memory_order_seq_cst);
        if (p) while (inTick_.load(std::memory_order_seq_cst)) std::this_thread::yield();
    }

    // ── Command posting (message thread / stop submitter) ───────────────
    // Commands go through a bounded SPSC ring: post() callers are serialised by postMu_ (never taken by the tick thread), the tick
    // thread is the only consumer and takes no lock and never spins. A full ring REJECTS the command ({false,0}); an unread slot is
    // never overwritten. seq numbers (>= 1) follow ring order.
    enum class Cmd : uint8_t { Start, Stop, SyncStart, Panic, Intro, Fill, Break, Ending, Variation };
    struct Command { Cmd cmd; int arg = 0; };
    struct PostResult { bool ok; uint64_t seq; };
    PostResult post(Command c) noexcept {
        std::lock_guard<std::mutex> lk(postMu_);
        if (urgentUsed() >= kUrgent - kUrgentReserve) return {false, 0};   // keep the last urgent slots for Stop / PANIC: no normal command (Start!) while near full
        return postLocked(c);
    }
    PostResult postLocked(Command c) noexcept {
        const uint64_t tail = tail_.load(std::memory_order_relaxed);
        if (tail - head_.load(std::memory_order_acquire) >= kRing) return {false, 0};
        const uint64_t seq = ++nextSeq_;
        ring_[tail % kRing] = {c, seq};
        tail_.store(tail + 1, std::memory_order_release);
        return {true, seq};
    }
    // A user Stop / PANIC must never be lost. With room in the ring it is an ordinary FIFO command. Only on a 100%-full ring does it go
    // into the small urgentRing_ with a fresh seq (greater than every queued command); the tick thread merges both rings by seq, so EVERY
    // urgent request keeps its exact global FIFO position. Same-type requests with no command posted in between are coalesced (idempotent).
    void requestUrgentStop() noexcept  { requestUrgent(Cmd::Stop); }
    void requestUrgentPanic() noexcept { requestUrgent(Cmd::Panic); }
    // Urgent-ring capacity proof (kUrgent = 64, kUrgentReserve = 2): entries are only added to a NEW boundary (a normal command was posted
    // since the newest urgent entry) and a boundary needs at most 2 slots (Stop, then Panic; a repeat of the same type, or a Stop after a
    // Panic, is idempotent and coalesces without touching any slot). A new boundary can only start while urgentUsed < 62, because post()
    // and the room-in-ring path below are both refused at >= 62, so the used count never exceeds 62 + 2 = 64 and no Stop / PANIC is ever dropped.
    void requestUrgent(Cmd c) noexcept {
        std::lock_guard<std::mutex> lk(postMu_);
        if (urgentUsed() < kUrgent - kUrgentReserve && postLocked({c}).ok) return;   // room in the ring: plain FIFO
        const uint64_t ut = urgentTail_.load(std::memory_order_relaxed), uh = urgentHead_.load(std::memory_order_acquire);
        if (ut != uh) {                                                  // same boundary (nothing posted since): Panic dominates Stop
            const Slot& n = urgentRing_[(ut - 1) % kUrgent];
            if (n.seq == nextSeq_ && (n.cmd.cmd == c || n.cmd.cmd == Cmd::Panic)) return;
        }
        if (ut - uh >= kUrgent) return;                                   // unreachable by the proof above; never overwrite an unread slot
        urgentRing_[ut % kUrgent] = {{c}, ++nextSeq_};
        urgentTail_.store(ut + 1, std::memory_order_release);
    }
    uint64_t urgentUsed() const noexcept { return urgentTail_.load(std::memory_order_relaxed) - urgentHead_.load(std::memory_order_acquire); }   // caller holds postMu_ (sole producer)
    // Test seams: put a raw urgent entry into the ring (no coalescing) to reach the backpressure watermark.
    void pushUrgentRawForTest(Cmd c) noexcept { std::lock_guard<std::mutex> lk(postMu_); const uint64_t ut = urgentTail_.load(std::memory_order_relaxed); if (ut - urgentHead_.load(std::memory_order_acquire) < kUrgent) { urgentRing_[ut % kUrgent] = {{c}, ++nextSeq_}; urgentTail_.store(ut + 1, std::memory_order_release); } }
    uint64_t urgentUsedForTest() noexcept { std::lock_guard<std::mutex> lk(postMu_); return urgentUsed(); }
    bool urgentPending() const noexcept { return urgentHead_.load(std::memory_order_acquire) != urgentTail_.load(std::memory_order_acquire); }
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
    // One-shot: ctx is written before the pointer is released; set it only while the tick is paused (pauseTickForTest quiesces).
    void setUrgentHookForTest(void (*fn)(void*), void* ctx) noexcept { urgentHookCtx_.store(ctx, std::memory_order_relaxed); urgentHook_.store(fn, std::memory_order_release); }
    void stepTickForTest() noexcept { tickOnce(48); if (tickHook_) tickHook_(tickCtx_); }   // one engine tick + sync hook, for a paused timer
    bool isRunning() const noexcept { return running_; }
    // Called on the engine tick thread right after every tick (atomics only, no allocation or lock). Set before start().
    void setTickHook(void (*fn)(void*), void* ctx) noexcept { tickHook_ = fn; tickCtx_ = ctx; }
    // Hook phases: 0 = ordinary tick, kHookStopTick = a Stop/PANIC executed in this tick (marker follows), kHookStopFlush = the engine step
    // that ran only the commands up to a Stop before a restart (marker follows), kHookRestartTick = the final step of a restart tick.
    static constexpr int kHookStopTick = 1, kHookStopFlush = 2, kHookRestartTick = 3;
    // Test seam: runs on the producer thread right after an engine step, before the silence marker.
    // Lets a test emit what a scheduled Note On due in the Stop tick would send. Set only while the tick is paused.
    void setEngineOutputHookForTest(void (*fn)(void*, int), void* ctx) noexcept { outputHookCtx_.store(ctx, std::memory_order_relaxed); outputHook_.store(fn, std::memory_order_release); }

private:
    static constexpr uint64_t kRing = 512, kUrgent = 64, kUrgentReserve = 2;
    // At most 128 commands per tick: the facade's command queue (256) and the adapter queue (255) are both emptied by one tick, so
    // every command accepted here is EXECUTED in this same tick (nothing carries over, so the published sequence is exact).
    static constexpr int kMaxDrain = 128;
    // The facade's adapter queue has 255 slots and takes both the commands and the input of one tick; tick() adds nothing else (read-only check).
    static constexpr uint32_t kFacadeAdapterBudget = 250;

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
        // Two rings, one global FIFO by seq (producers serialise under postMu_). tail1 is read FIRST: a newer ring entry seen in it implies its
        // older urgent entry is visible in the urgentTail load below, so nothing can overtake an urgent request. tail2 is read LAST: an entry
        // older than a seen urgent entry is visible in it, so the urgent entry never runs before an older queued command. Pending entries are
        // popped only below tail1; urgent entries only when no older pending entry (up to tail2) exists.
        uint64_t head = head_.load(std::memory_order_relaxed);
        uint64_t uh = urgentHead_.load(std::memory_order_relaxed);
        const uint64_t tail1 = tail_.load(std::memory_order_acquire);
        const uint64_t urgentTail = urgentTail_.load(std::memory_order_acquire);
        if (auto h = urgentHook_.exchange(nullptr, std::memory_order_acq_rel)) h(urgentHookCtx_.load(std::memory_order_relaxed));   // test seam: a request lands mid-tick
        const uint64_t tail2 = tail_.load(std::memory_order_acquire);
        bool sawStop = false, sawStart = false, markerPending = false, restarted = false;
        uint32_t cmdsSinceTick = 0;                              // commands handed to the facade since its last tick
        for (int n = 0; n < kMaxDrain; ++n) {
            const bool haveP = head < tail2, haveU = uh < urgentTail;
            if (!haveP && !haveU) break;
            const uint64_t pSeq = haveP ? ring_[head % kRing].seq : UINT64_MAX, uSeq = haveU ? urgentRing_[uh % kUrgent].seq : UINT64_MAX;
            const bool fromPending = pSeq < uSeq;
            if (fromPending && head >= tail1) break;             // seen only through tail2: its urgent predecessors may not be visible yet
            const Slot& s = fromPending ? ring_[head % kRing] : urgentRing_[uh % kUrgent];
            // Stop / PANIC executed earlier in this tick, and now a command that RESTARTS the transport follows (Start, Intro, Sync Start).
            // Flush the Stop first: one engine step for the commands so far (0 samples, nothing published). Input is still held in the
            // InputTap, so a chord that arrived with the restart is neither eaten before the arm nor reset by Start. Then drop what Stop
            // left in the scheduler (swing-delayed notes of the old run: StylePlayer::stop() does not clear them), and put the marker behind
            // the flush's output, so a due old Note On is silenced and neither a stale note nor the new ones are. Anything else
            // (Fill, Variation, ...) does not restart: the marker stays pending and goes behind the tick.
            if (markerPending) {
                const Cmd cmd = s.cmd.cmd;
                if (cmd == Cmd::Start || cmd == Cmd::Intro || cmd == Cmd::SyncStart) {
                    facade_.tick(0); cmdsSinceTick = 0;
                    if (auto h = outputHook_.load(std::memory_order_acquire)) h(outputHookCtx_.load(std::memory_order_relaxed), kHookStopFlush);
                    dropStaleScheduled();
                    tap_.pushSilence(); markerPending = false; restarted = true;
                }
            }
            if (!apply(s.cmd)) break;                            // facade full: leave it at the head for the next tick
            drainedSeq_ = s.seq; ++cmdsSinceTick;
            sawStop  = sawStop  || s.cmd.cmd == Cmd::Stop || s.cmd.cmd == Cmd::Panic;   // PANIC stops the transport too
            if (s.cmd.cmd == Cmd::Stop || s.cmd.cmd == Cmd::Panic) markerPending = true;
            sawStart = sawStart || s.cmd.cmd == Cmd::Start;
            if (fromPending) ++head; else ++uh;
        }
        head_.store(head, std::memory_order_release);
        urgentHead_.store(uh, std::memory_order_release);
        // Commands and input share the facade's 255-slot adapter queue and one tick empties it: stay under it so nothing carries or drops.
        input_tap_.drainToFacade(cmdsSinceTick < kFacadeAdapterBudget ? kFacadeAdapterBudget - cmdsSinceTick : 0);   // the chord goes in AFTER the transport commands
        facade_.tick(samples);
        // The engine's real Stop / PANIC emit Note Offs and CCs, never a Stop MIDI event. The internal synth's silence marker goes in AFTER
        // the tick that executed it (this thread is the tap's only producer): FIFO behind every note that tick emitted, e.g. a swing-delayed
        // Note On due in the Stop tick, and before anything a later tick sends.
        const auto snap = facade_.snapshot();
        if (auto h = outputHook_.load(std::memory_order_acquire)) h(outputHookCtx_.load(std::memory_order_relaxed), restarted ? kHookRestartTick : markerPending ? kHookStopTick : 0);
        if (markerPending && !snap.playing) { dropStaleScheduled(); tap_.pushSilence(); }   // playing again (a chord restarted it in this tick): its notes must not be muted
        // A restart is invisible in `playing` alone (Stop+Start or Stop+Sync-Start chord in one tick, position 0 before and after).
        if (snap.playing && (!prevPlaying_ || sawStop || sawStart || snap.positionTicks < prevPos_)) ++restartGen_;
        prevPlaying_ = snap.playing;
        prevPos_ = snap.positionTicks;
        published_.store(packTransportState(drainedSeq_, restartGen_, snap.playing), std::memory_order_release);
    }

    // After a Stop / PANIC step the transport is stopped, so everything still in the scheduler belongs to the old run (swing-delayed notes
    // are scheduled ahead and StylePlayer::stop() leaves them; Stop's own Note Offs and PANIC's CCs carry tick 0 and were dispatched by
    // that step). Left there they would fire when the restarted clock reaches their tick, after the silence marker. Tick thread only,
    // the scheduler's own thread; engine code is unchanged.
    void dropStaleScheduled() noexcept { facade_.session().scheduler().clear(); }

    void hiResTimerCallback() override {
        struct InTick { std::atomic<bool>& f; explicit InTick(std::atomic<bool>& x) : f(x) { f.store(true, std::memory_order_seq_cst); } ~InTick() { f.store(false, std::memory_order_seq_cst); } } guard{inTick_};
        if (tickPaused_.load(std::memory_order_seq_cst)) return;   // paired with pauseTickForTest(): either we see the pause or it sees inTick_
        tickOnce(48 /* ~1 ms @ 48 kHz */);
        if (tickHook_) tickHook_(tickCtx_);
    }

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
    TapMidiOutputProvider        tap_{midi_out_};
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
    std::array<Slot, 64> urgentRing_{};                // used only while ring_ is completely full; SPSC like ring_ (postMu_ / tick thread)
    std::atomic<uint64_t> urgentHead_{0}, urgentTail_{0};
    std::atomic<void (*)(void*)> urgentHook_{nullptr};
    std::atomic<void*> urgentHookCtx_{nullptr};
    std::atomic<bool> inTick_{false};
    std::atomic<bool> tickPaused_{false};   // test seam: lets a test queue several commands that then drain in ONE tick
    std::atomic<void (*)(void*, int)> outputHook_{nullptr};
    std::atomic<void*> outputHookCtx_{nullptr};
    void (*tickHook_)(void*) = nullptr;
    void* tickCtx_ = nullptr;
    bool                         running_{false};
    bool                         midi_in_ok_{false};    // message thread only
    bool                         midi_out_ok_{false};
};

} // namespace ai_arranger::app
