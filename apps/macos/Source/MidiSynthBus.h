#pragma once

// AIMT-M4C: in-app MIDI -> stereo audio bus. The engine's outgoing MIDI is mirrored (TapMidiOutputProvider) into a lock-free SPSC
// ring; the audio callback drains it into an IMidiAudioSynth (the real one is Apple's DLSMusicDevice, AuGmSynth.cpp) and hands the
// rendered stereo block to CrossfadePreviewEngine::renderBlock() as its MIDI input. CoreMIDI output is unchanged (the tap forwards first).
//
// Switch state: ONE packed atomic (bit 0 = wanted, bits 1.. = generation, +1 on every state change). Every event is tagged with the
// generation current when it was pushed; the consumer (audio thread) owns the per-channel state shadow and applies events strictly by
// generation, so a toggle can never be lost (OFF->ON between two blocks still silences) and an event produced while OFF or before an
// OFF can never sound.
//
// Threads: producer = the engine pump (tick thread, or the message thread while the tick is stopped: serialised by the timer stop);
// consumer = the audio callback. prepare()/shutdown()/setSynth()/resetOffRt() are off-RT and need the callback quiesced
// (aboutToStart / stopped / callback removed). Nothing the audio thread calls allocates, locks, or touches AudioUnit properties.
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>

#include "midi/midi_output_provider.h"

namespace ai_arranger::app {

struct SynthMidi { uint8_t status = 0, d1 = 0, d2 = 0; uint64_t gen = 0, seq = 0; };   // seq: producer-wide, +1 on EVERY event (dropped ones too)
inline constexpr uint8_t kSynthSilenceMarker = 0xFF;   // in-band "all sound off now" (Stop / transport reset), ordered with the notes around it

// Per-channel program / bank / controller state. A bank select is PENDING until the next Program Change latches it, so the committed
// bank/program and the pending bank are kept apart; GM's default bank is 0. 0xFF / 0xFFFF = never set. Plain POD, no allocation.
struct ShadowChannel {
    uint8_t cBankMsb = 0, cBankLsb = 0, cProgram = 0, pBankMsb = 0, pBankLsb = 0;
    uint8_t volume = 0xFF, pan = 0xFF, expression = 0xFF, sustain = 0xFF;
    uint16_t bend = 0xFFFF;
    bool hasProgram = false, bankSeen = false;
};
struct ShadowState {
    std::array<ShadowChannel, 16> ch{};
    uint64_t seq = 0, gen = 0;      // the producer's last event covered by this snapshot, and the toggle generation it read
    bool apply(const SynthMidi& e) noexcept {     // true = the state changed (notes and the silence marker never do)
        if (e.status == kSynthSilenceMarker) return false;
        ShadowChannel& c = ch[e.status & 0x0F];
        switch (e.status & 0xF0) {
            case 0xC0: c.cBankMsb = c.pBankMsb; c.cBankLsb = c.pBankLsb; c.cProgram = e.d1; c.hasProgram = true; return true;
            case 0xE0: c.bend = uint16_t(e.d1 | (e.d2 << 7)); return true;
            case 0xB0:
                switch (e.d1) {
                    case 0:  c.pBankMsb = e.d2; c.bankSeen = true; return true;
                    case 32: c.pBankLsb = e.d2; c.bankSeen = true; return true;
                    case 7:  c.volume = e.d2; return true;
                    case 10: c.pan = e.d2; return true;
                    case 11: c.expression = e.d2; return true;
                    case 64: c.sustain = e.d2; return true;
                    case 121: c.bend = 0x2000; c.sustain = 0; c.expression = 127; return true;   // RP-015: bank, program, volume, pan survive
                    default: return false;
                }
            default: return false;
        }
    }
};

// Pure synth interface: the real AudioToolbox synth and the test fake implement it.
class IMidiAudioSynth {
public:
    virtual ~IMidiAudioSynth() = default;
    virtual bool prepare(double sampleRate, int maxBlock) = 0;   // off-RT; false = unavailable (bus degrades to silence)
    virtual void release() = 0;                                  // off-RT, idempotent: drops all voices and the AudioUnit
    virtual void resetOffRt() = 0;                               // off-RT: hard reset (AudioUnitReset)
    virtual void midi(uint8_t status, uint8_t d1, uint8_t d2) noexcept = 0;   // RT
    virtual bool render(float* l, float* r, int n) noexcept = 0;              // RT, n <= maxBlock; false = nothing written
};
std::unique_ptr<IMidiAudioSynth> makeAppleGmSynth();   // AuGmSynth.cpp

// Bounded SPSC ring + the packed toggle state + the producer's coherent state snapshot. A full ring never blocks and never overwrites:
// it latches overflowSeq_, and the consumer answers with all-sound-off and re-reads the snapshot (nothing the ring lost is lost for good).
class MidiEventRing {
public:
    static constexpr uint32_t kCapacity = 1024;   // power of two
    // ── toggle state (any thread) ──
    uint64_t toggleState() const noexcept { return toggle_.load(std::memory_order_acquire); }
    static uint64_t genOf(uint64_t s) noexcept { return s >> 1; }
    static bool wantedOf(uint64_t s) noexcept { return (s & 1ULL) != 0; }
    void setWanted(bool on) noexcept {            // advances the generation only on a real change
        uint64_t s = toggle_.load(std::memory_order_acquire);
        while (wantedOf(s) != on && !toggle_.compare_exchange_weak(s, ((genOf(s) + 1) << 1) | (on ? 1ULL : 0ULL), std::memory_order_acq_rel, std::memory_order_acquire)) {}
    }
    void bumpGen() noexcept { toggle_.fetch_add(2, std::memory_order_acq_rel); }   // new generation, same wanted bit (device restart)
    // ── producer ──
    // push() order (single producer): read the generation, take seq = ++prodSeq_, fold the event into the producer state (stamped with
    // seq + gen), enqueue (a dropped event is reported through overflowSeq_ after the publish), and ONLY THEN publish the snapshot. So every non-dropped entry with
    // seq <= snapshot.seq is already visible in the ring, and carries gen <= snapshot.gen, when the consumer sees that snapshot.
    // pushWithGen() is the raw enqueue (tests, stale-producer simulation): it takes a seq but does not touch the tracked state.
    // A dropped event raises overflowSeq_ (= its seq) strictly AFTER the snapshot that contains it is published, so a consumer that sees
    // the overflow is guaranteed a snapshot with seq >= overflowSeq_.
    bool push(SynthMidi e) noexcept {
        const uint64_t gen = genOf(toggle_.load(std::memory_order_acquire)), seq = ++prodSeq_;
        prod_.apply(e); prod_.seq = seq; prod_.gen = gen;
        const bool ok = enqueue(e, gen, seq);
        if (auto h = prePublishHook_.load(std::memory_order_acquire)) h(prePublishCtx_.load(std::memory_order_relaxed));   // test seam
        publish();
        if (!ok) overflowSeq_.store(seq, std::memory_order_release);
        return ok;
    }
    bool pushWithGen(SynthMidi e, uint64_t gen) noexcept {      // raw: no state tracking, so no snapshot; the overflow is still reported
        const uint64_t seq = ++prodSeq_;
        const bool ok = enqueue(e, gen, seq);
        if (!ok) overflowSeq_.store(seq, std::memory_order_release);
        return ok;
    }
    void setPrePublishHookForTest(void (*fn)(void*), void* ctx) noexcept { prePublishCtx_.store(ctx, std::memory_order_relaxed); prePublishHook_.store(fn, std::memory_order_release); }
private:
    bool enqueue(SynthMidi e, uint64_t gen, uint64_t seq) noexcept {
        e.gen = gen; e.seq = seq;
        const uint32_t t = tail_.load(std::memory_order_relaxed);
        if (t - head_.load(std::memory_order_acquire) >= kCapacity) return false;
        buf_[t % kCapacity] = e;
        tail_.store(t + 1, std::memory_order_release);
        return true;
    }
public:
    // ── consumer ──
    bool peek(SynthMidi& e) const noexcept {
        const uint32_t h = head_.load(std::memory_order_relaxed);
        if (h == tail_.load(std::memory_order_acquire)) return false;
        e = buf_[h % kCapacity];
        return true;
    }
    bool pop(SynthMidi& e) noexcept {
        if (!peek(e)) return false;
        head_.store(head_.load(std::memory_order_relaxed) + 1, std::memory_order_release);
        return true;
    }
    uint32_t tailSnapshot() const noexcept { return tail_.load(std::memory_order_acquire); }
    uint32_t headSnapshot() const noexcept { return head_.load(std::memory_order_relaxed); }   // consumer's own counter (monotonic)
    uint64_t overflowSeq() const noexcept { return overflowSeq_.load(std::memory_order_acquire); }   // seq of the newest dropped event (0 = none)
    // Newest coherent snapshot of the producer's state (wait-free triple buffer; consumer only; never blocks the producer).
    const ShadowState& latestState() noexcept {
        if (mid_.load(std::memory_order_relaxed) & kFresh) read_ = uint8_t(mid_.exchange(read_, std::memory_order_acq_rel) & 3);
        return slots_[read_];
    }
private:
    static constexpr uint8_t kFresh = 0x80;
    void publish() noexcept {                      // producer only: ~200 bytes copy, no lock, no allocation
        slots_[write_] = prod_;
        write_ = uint8_t(mid_.exchange(uint8_t(write_ | kFresh), std::memory_order_acq_rel) & 3);
    }
    std::array<SynthMidi, kCapacity> buf_{};
    std::atomic<uint32_t> head_{0}, tail_{0};
    std::atomic<uint64_t> overflowSeq_{0};
    std::atomic<void (*)(void*)> prePublishHook_{nullptr};
    std::atomic<void*> prePublishCtx_{nullptr};
    std::atomic<uint64_t> toggle_{1};             // gen 0, wanted
    ShadowState prod_{};                          // producer only
    std::array<ShadowState, 3> slots_{};          // triple buffer: write_ (producer), mid_ (hand-over), read_ (consumer)
    std::atomic<uint8_t> mid_{1};
    uint64_t prodSeq_ = 0;                        // producer only
    uint8_t write_ = 0, read_ = 2;
};

// IMidiOutputProvider decorator: forwards to the real provider FIRST (external CoreMIDI is untouched, same return value), then
// ALWAYS mirrors channel messages into the ring (generation-tagged). Whether the internal synth is on is decided by the consumer.
class TapMidiOutputProvider final : public midi::IMidiOutputProvider {
public:
    explicit TapMidiOutputProvider(midi::IMidiOutputProvider& inner) : inner_(inner) {}
    std::vector<midi::MidiOutDeviceInfo> enumerate() override { return inner_.enumerate(); }
    bool select(int i) override { return inner_.select(i); }
    bool selectByUid(int64_t u) override { return inner_.selectByUid(u); }
    int  selected() const override { return inner_.selected(); }
    bool hasLiveDestination() const override { return inner_.hasLiveDestination(); }
    uint64_t dispatchedCount() const override { return inner_.dispatchedCount(); }
    bool send(const uasf::MidiEvent& ev) override {
        const bool ok = inner_.send(ev);
        mirror(ev);
        return ok;
    }
    void mirror(const uasf::MidiEvent& ev) noexcept {
        const uint8_t t = uint8_t(ev.type);
        if (t == uint8_t(uasf::MidiEventType::Stop)) { pushSilence(); return; }
        if (t < 0x80 || t >= 0xF0) return;                       // clock / start / anything not a channel message
        ring_.push({uint8_t(t | (ev.channel & 0x0F)), uint8_t(ev.data1 & 0x7F), uint8_t(ev.data2 & 0x7F)});
    }
    // The engine never emits a Stop MIDI event for a transport Stop / PANIC (it sends Note Offs / CCs), so LiveHostDriver calls this on
    // the producer thread, behind the engine step that executed it. A full ring latches the overflow flag instead, which the consumer
    // answers with the same silence, so it is never dropped.
    void pushSilence() noexcept { ring_.push({kSynthSilenceMarker, 0, 0}); }
    MidiEventRing& ring() noexcept { return ring_; }
private:
    midi::IMidiOutputProvider& inner_;
    MidiEventRing ring_;
};

class MidiSynthBus {
public:
    static constexpr int kChunk = 512;   // largest block rendered at once; the audio callback slices bigger device blocks
    explicit MidiSynthBus(MidiEventRing& ring) : ring_(ring) {}
    ~MidiSynthBus() { shutdown(); }

    // ── off-RT, callback quiesced ─────────────────────────────────────
    void setSynth(std::unique_ptr<IMidiAudioSynth> s) { shutdown(); synth_ = std::move(s); }
    bool hasSynth() const noexcept { return synth_ != nullptr; }
    bool prepare(double sampleRate) {            // safe to call again at a new rate; a failed prepare leaves the bus silent
        ready_.store(false, std::memory_order_release);
        if (!synth_ || !std::isfinite(sampleRate) || sampleRate < 4000.0 || sampleRate > 192000.0) return false;
        synth_->release();
        if (!synth_->prepare(sampleRate, kChunk)) return false;
        l_.fill(0.f); r_.fill(0.f);
        gain_ = target_ = 1.f;
        applied_ = false;                        // the first block restores the voices from the shadow
        ring_.bumpGen();                         // every event queued during the downtime is an older generation: it can never sound
        prepareSnap_ = ring_.latestState();      // the boundary: taken here, before any block runs, so later events are live and replay in order after it
        hasPrepareSnap_ = true;
        ready_.store(true, std::memory_order_release);
        return true;
    }
    void shutdown() {
        ready_.store(false, std::memory_order_release);
        if (synth_) synth_->release();
    }
    void silenceOffRt() {                        // device stopped / output switched: no voice survives
        if (synth_ && ready_.load(std::memory_order_acquire)) synth_->resetOffRt();
        ring_.bumpGen();
        l_.fill(0.f); r_.fill(0.f);
        gain_ = target_ = 0.f;
        applied_ = false;
    }
    bool ready() const noexcept { return ready_.load(std::memory_order_acquire); }
    // any thread: the user's on/off switch. A state change advances the generation; the consumer applies it at its next block.
    void setWanted(bool on) noexcept { ring_.setWanted(on); }
    bool wanted() const noexcept { return MidiEventRing::wantedOf(ring_.toggleState()); }
    // any thread: ask the consumer to drop its queue and silence every voice at the start of its next block
    void requestSilence() noexcept { silenceReq_.store(true, std::memory_order_release); }
    // test seam: runs right after beginBlock() took its toggle snapshot (lets a test toggle / push "during the drain")
    void setSnapshotHookForTest(void (*fn)(void*), void* ctx) noexcept { hookCtx_.store(ctx, std::memory_order_relaxed); hook_.store(fn, std::memory_order_release); }

    // ── RT audio callback ─────────────────────────────────────────────
    // Once per device block, with ONE toggle snapshot and a drain budget fixed up front (entries queued at that moment, <= capacity),
    // so a producer that keeps pushing can neither stretch the callback nor change the rules half-way:
    //   - an entry from a NEWER generation than the snapshot is left in the ring for the next block (it belongs to the next state);
    //   - a state change (generation != applied) folds older entries into the shadow ONLY, silences all voices, and when ON restores
    //     the shadow first;
    //   - an event with g < applied (a producer delayed across a toggle) updates the shadow but never starts a note;
    //   - sync (overflow = overflowSeq_ ahead of the last recovery, or a silence request) is SEQUENCE-BOUND, acquire order: overflow seq,
    //     producer snapshot S, then the toggle, then the ring tail. The first block after prepare() uses the snapshot prepare() took
    //     (events after prepare() stay live, in order) unless a newer overflow happened, which falls into the same recovery. Every entry with seq <= S.seq is then visible and gen <= S.gen <= toggle gen, so those
    //     entries are discarded (never folded back over S, never played after S's later state) and the shadow becomes S; entries with
    //     seq > S.seq continue through the normal drain below, still stopping at the first gen > snapshot gen.
    void beginBlock() noexcept {
        if (!ready_.load(std::memory_order_acquire)) return;
        const uint64_t ovSeq = ring_.overflowSeq();                          // overflow seq, read BEFORE any snapshot (so snap.seq >= ovSeq)
        const bool req = silenceReq_.exchange(false, std::memory_order_acq_rel);
        const ShadowState* snap = nullptr;
        if (hasPrepareSnap_) {                                              // first block after prepare()
            hasPrepareSnap_ = false;
            snap = (ovSeq > prepareSnap_.seq || req) ? &ring_.latestState() : &prepareSnap_;   // a newer overflow: the unified recovery
        } else if (ovSeq > recoveredOv_ || req) snap = &ring_.latestState();   // 1: producer snapshot
        const uint64_t cur = ring_.toggleState(), curGen = MidiEventRing::genOf(cur);   // 2: toggle
        const bool curWanted = MidiEventRing::wantedOf(cur);
        if (auto h = hook_.load(std::memory_order_acquire)) h(hookCtx_.load(std::memory_order_relaxed));
        uint32_t budget = ring_.tailSnapshot() - ring_.headSnapshot();      // 3: tail
        SynthMidi e;
        const bool genChange = !applied_ || curGen != appliedGen_;
        if (snap) {
            while (budget && ring_.peek(e) && e.seq <= snap->seq && e.gen <= curGen) { ring_.pop(e); --budget; }   // covered by the snapshot
            shadow_ = *snap;
            recoveredOv_ = std::max(recoveredOv_, std::max(snap->seq, ovSeq));
        } else if (genChange) {
            while (budget && ring_.peek(e) && e.gen < curGen) { ring_.pop(e); --budget; shadow_.apply(e); }
        }
        if (genChange || snap) {
            if (applied_) allSoundOff();
            appliedGen_ = curGen; appliedWanted_ = curWanted; applied_ = true;
            if (curWanted) replayShadow();
        }
        while (budget && ring_.peek(e)) {
            if (e.gen > curGen) break;           // not this snapshot's business
            ring_.pop(e); --budget;
            if (e.status == kSynthSilenceMarker) { if (e.gen >= appliedGen_ && appliedWanted_) { allSoundOff(); replayShadow(); } continue; }
            shadow_.apply(e);
            if (!appliedWanted_) continue;
            const bool note = (e.status & 0xF0) == 0x90 && e.d2 > 0;
            if (note && e.gen < appliedGen_) continue;          // a stale Note On must never start
            if (note) target_ = 1.f;                            // a new note lifts the mute
            synth_->midi(e.status, e.d1, e.d2);
        }
    }
    // Render n <= kChunk frames into left()/right(); silence when not ready or the synth fails. Never emits NaN/Inf.
    void renderChunk(int n) noexcept {
        n = n < 0 ? 0 : (n > kChunk ? kChunk : n);
        bool ok = ready_.load(std::memory_order_acquire) && synth_->render(l_.data(), r_.data(), n);
        const float g0 = gain_, g1 = target_;
        for (int i = 0; i < n; ++i) {
            const float g = g0 + (g1 - g0) * (float(i + 1) / float(n));   // 1-chunk ramp: no click, exactly 0 by the end of the chunk
            l_[i] = (ok && std::isfinite(l_[i])) ? l_[i] * g : 0.f;
            r_[i] = (ok && std::isfinite(r_[i])) ? r_[i] * g : 0.f;
        }
        gain_ = g1;
    }
    const float* left() const noexcept { return l_.data(); }
    const float* right() const noexcept { return r_.data(); }

private:
    void replayShadow() noexcept {               // committed bank + program first, then the pending bank, then levels, then bend
        for (uint8_t ch = 0; ch < 16; ++ch) {
            const ShadowChannel& c = shadow_.ch[ch];
            const uint8_t cc = uint8_t(0xB0 | ch);
            const auto put = [&](uint8_t num, uint8_t v) { if (v != 0xFF) synth_->midi(cc, num, v); };
            if (c.hasProgram || c.bankSeen) {    // an untouched channel keeps the synth's own defaults (e.g. the drum channel)
                synth_->midi(cc, 0, c.cBankMsb); synth_->midi(cc, 32, c.cBankLsb);
                if (c.hasProgram) synth_->midi(uint8_t(0xC0 | ch), c.cProgram, 0);
                if (c.pBankMsb != c.cBankMsb) synth_->midi(cc, 0, c.pBankMsb);   // selected but not yet committed: no Program Change
                if (c.pBankLsb != c.cBankLsb) synth_->midi(cc, 32, c.pBankLsb);
            }
            put(7, c.volume); put(10, c.pan); put(11, c.expression); put(64, c.sustain);
            if (c.bend != 0xFFFF) synth_->midi(uint8_t(0xE0 | ch), uint8_t(c.bend & 0x7F), uint8_t(c.bend >> 7));
        }
    }
    // CC120 + CC123 on all 16 channels (no CC121: controllers are the shadow's business). Apple's DLS lets released voices and its
    // reverb ring out, so the bus also mutes its own output (ramped, held until the next Note On): silent from the next block on.
    void allSoundOff() noexcept {
        target_ = 0.f;
        for (uint8_t ch = 0; ch < 16; ++ch)
            for (uint8_t cc : {uint8_t(120), uint8_t(123)}) synth_->midi(uint8_t(0xB0 | ch), cc, 0);
    }
    MidiEventRing& ring_;
    std::unique_ptr<IMidiAudioSynth> synth_;
    std::atomic<bool> ready_{false}, silenceReq_{false};
    std::atomic<void (*)(void*)> hook_{nullptr};
    std::atomic<void*> hookCtx_{nullptr};
    std::array<float, kChunk> l_{}, r_{};
    // audio thread only (off-RT paths run with the callback quiesced)
    ShadowState shadow_{}, prepareSnap_{};
    uint64_t recoveredOv_ = 0;
    bool hasPrepareSnap_ = false;
    uint64_t appliedGen_ = 0;
    bool appliedWanted_ = false, applied_ = false;
    float gain_ = 1.f, target_ = 1.f;
};

} // namespace ai_arranger::app
