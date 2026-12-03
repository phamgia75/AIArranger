#pragma once

// AIMT-M4C: in-app MIDI -> stereo audio bus. The engine's outgoing MIDI is mirrored (TapMidiOutputProvider) into a lock-free SPSC
// ring; the audio callback drains it into an IMidiAudioSynth (the real one is Apple's DLSMusicDevice, AuGmSynth.cpp) and hands the
// rendered stereo block to CrossfadePreviewEngine::renderBlock() as its MIDI input. CoreMIDI output is unchanged (the tap forwards first).
//
// Threads: producer = the engine pump (tick thread, or the message thread while the tick is stopped: serialised by the timer stop);
// consumer = the audio callback. prepare()/shutdown()/setSynth()/resetOffRt() are off-RT and need the callback quiesced
// (aboutToStart / stopped / callback removed). Nothing the audio thread calls allocates, locks, or touches AudioUnit properties.
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>

#include "midi/midi_output_provider.h"

namespace ai_arranger::app {

struct SynthMidi { uint8_t status = 0, d1 = 0, d2 = 0; };
inline constexpr uint8_t kSynthSilenceMarker = 0xFF;   // in-band "all sound off now" (Stop / transport reset), ordered with the notes around it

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

// Bounded SPSC ring. A full ring never blocks and never overwrites: it sets overflow_, and the consumer answers with all-sound-off
// (a dropped Note Off can therefore never leave a stuck note).
class MidiEventRing {
public:
    static constexpr uint32_t kCapacity = 1024;   // power of two
    bool push(SynthMidi e) noexcept {             // producer only
        const uint32_t t = tail_.load(std::memory_order_relaxed);
        if (t - head_.load(std::memory_order_acquire) >= kCapacity) { overflow_.store(true, std::memory_order_release); return false; }
        buf_[t % kCapacity] = e;
        tail_.store(t + 1, std::memory_order_release);
        return true;
    }
    bool pop(SynthMidi& e) noexcept {             // consumer only
        const uint32_t h = head_.load(std::memory_order_relaxed);
        if (h == tail_.load(std::memory_order_acquire)) return false;
        e = buf_[h % kCapacity];
        head_.store(h + 1, std::memory_order_release);
        return true;
    }
    uint32_t tailSnapshot() const noexcept { return tail_.load(std::memory_order_acquire); }
    void discardTo(uint32_t tail) noexcept {      // consumer only: drop everything queued before `tail`
        head_.store(tail, std::memory_order_release);   // tail came from tailSnapshot(), so head <= tail
    }
    bool takeOverflow() noexcept { return overflow_.exchange(false, std::memory_order_acq_rel); }
private:
    std::array<SynthMidi, kCapacity> buf_{};
    std::atomic<uint32_t> head_{0}, tail_{0};
    std::atomic<bool> overflow_{false};
};

// IMidiOutputProvider decorator: forwards to the real provider FIRST (external CoreMIDI is untouched, same return value), then
// mirrors channel messages into the ring while the internal synth is enabled. Real-time Stop becomes the in-band silence marker.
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
        if (enabled_.load(std::memory_order_relaxed)) mirror(ev);
        return ok;
    }
    void mirror(const uasf::MidiEvent& ev) noexcept {
        const uint8_t t = uint8_t(ev.type);
        if (t == uint8_t(uasf::MidiEventType::Stop)) { ring_.push({kSynthSilenceMarker, 0, 0}); return; }
        if (t < 0x80 || t >= 0xF0) return;                       // clock / start / anything not a channel message
        ring_.push({uint8_t(t | (ev.channel & 0x0F)), uint8_t(ev.data1 & 0x7F), uint8_t(ev.data2 & 0x7F)});
    }
    MidiEventRing& ring() noexcept { return ring_; }
    void setEnabled(bool e) noexcept { enabled_.store(e, std::memory_order_relaxed); }
    bool enabled() const noexcept { return enabled_.load(std::memory_order_relaxed); }
private:
    midi::IMidiOutputProvider& inner_;
    MidiEventRing ring_;
    std::atomic<bool> enabled_{false};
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
        ring_.takeOverflow();
        ring_.discardTo(ring_.tailSnapshot());   // callback quiesced, so this thread is the only consumer: nothing stale from before
        ready_.store(true, std::memory_order_release);
        return true;
    }
    void shutdown() {
        ready_.store(false, std::memory_order_release);
        if (synth_) synth_->release();
    }
    void silenceOffRt() {                        // device stopped / output switched: no voice survives
        if (synth_ && ready_.load(std::memory_order_acquire)) synth_->resetOffRt();
        ring_.discardTo(ring_.tailSnapshot());
        l_.fill(0.f); r_.fill(0.f);
        gain_ = target_ = 0.f;
    }
    bool ready() const noexcept { return ready_.load(std::memory_order_acquire); }
    // any thread: ask the consumer to drop its queue and silence every voice at the start of its next block
    void requestSilence() noexcept { silenceReq_.store(true, std::memory_order_release); }

    // ── RT audio callback ─────────────────────────────────────────────
    // Once per device block: apply the queued MIDI. Overflow or a silence request = discard + all-sound-off.
    void beginBlock() noexcept {
        if (!ready_.load(std::memory_order_acquire)) return;
        if (ring_.takeOverflow() || silenceReq_.exchange(false, std::memory_order_acq_rel)) {
            ring_.discardTo(ring_.tailSnapshot());
            allSoundOff();
            return;
        }
        SynthMidi e;
        for (uint32_t n = 0; n < 2 * MidiEventRing::kCapacity && ring_.pop(e); ++n) {
            if (e.status == kSynthSilenceMarker) { allSoundOff(); continue; }
            if ((e.status & 0xF0) == 0x90 && e.d2 > 0) target_ = 1.f;   // a new note lifts the mute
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
    // CC120 + CC123 + CC121 on all 16 channels. Apple's DLS lets released voices and its reverb ring out, so the bus also mutes its
    // own output (ramped, held until the next Note On): PANIC / Stop is silent from the next block on, with no AudioUnit call on RT.
    void allSoundOff() noexcept {
        target_ = 0.f;
        for (uint8_t ch = 0; ch < 16; ++ch)
            for (uint8_t cc : {uint8_t(120), uint8_t(123), uint8_t(121)}) synth_->midi(uint8_t(0xB0 | ch), cc, 0);
    }
    MidiEventRing& ring_;
    std::unique_ptr<IMidiAudioSynth> synth_;
    std::atomic<bool> ready_{false}, silenceReq_{false};
    std::array<float, kChunk> l_{}, r_{};
    float gain_ = 1.f, target_ = 1.f;            // audio thread only (off-RT paths run with the callback quiesced)
};

} // namespace ai_arranger::app
