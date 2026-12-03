// AIMT-M4C: the real IMidiAudioSynth, Apple's built-in GM synth (DLSMusicDevice) driven straight through AudioToolbox:
// no plugin scan, no ObjC, works headless. Everything that can block (find/instantiate/format/initialize, loading the sound bank)
// runs in prepare(); midi() and render() only call MusicDeviceMIDIEvent / AudioUnitRender.
#include <AudioToolbox/AudioToolbox.h>

#include <cstring>

#include "MidiSynthBus.h"

namespace ai_arranger::app {
namespace {

class AuGmSynth final : public IMidiAudioSynth {
public:
    ~AuGmSynth() override { release(); }

    bool prepare(double sr, int maxBlock) override {
        release();
        AudioComponentDescription d{kAudioUnitType_MusicDevice, kAudioUnitSubType_DLSSynth, kAudioUnitManufacturer_Apple, 0, 0};
        AudioComponent c = AudioComponentFindNext(nullptr, &d);
        if (!c || AudioComponentInstanceNew(c, &unit_) != noErr) { unit_ = nullptr; return false; }
        AudioStreamBasicDescription f{};
        f.mSampleRate = sr;
        f.mFormatID = kAudioFormatLinearPCM;
        f.mFormatFlags = kAudioFormatFlagsNativeFloatPacked | kAudioFormatFlagIsNonInterleaved;
        f.mBytesPerPacket = f.mBytesPerFrame = sizeof(float);
        f.mFramesPerPacket = 1;
        f.mChannelsPerFrame = 2;
        f.mBitsPerChannel = 32;
        UInt32 frames = UInt32(maxBlock);
        if (AudioUnitSetProperty(unit_, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0, &f, sizeof f) != noErr ||
            AudioUnitSetProperty(unit_, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &frames, sizeof frames) != noErr ||
            AudioUnitInitialize(unit_) != noErr) { release(); return false; }
        maxBlock_ = maxBlock;
        sampleTime_ = 0;
        return true;
    }
    void release() override {
        if (!unit_) return;
        AudioUnitUninitialize(unit_);
        AudioComponentInstanceDispose(unit_);
        unit_ = nullptr;
    }
    void resetOffRt() override { if (unit_) AudioUnitReset(unit_, kAudioUnitScope_Global, 0); }
    void midi(uint8_t s, uint8_t a, uint8_t b) noexcept override { if (unit_) MusicDeviceMIDIEvent(unit_, s, a, b, 0); }
    bool render(float* l, float* r, int n) noexcept override {
        if (!unit_ || n <= 0 || n > maxBlock_) return false;
        abl_.n = 2;
        abl_.b[0] = {1, UInt32(n * int(sizeof(float))), l};
        abl_.b[1] = {1, UInt32(n * int(sizeof(float))), r};
        AudioUnitRenderActionFlags flags = 0;
        AudioTimeStamp ts{};
        ts.mFlags = kAudioTimeStampSampleTimeValid;
        ts.mSampleTime = sampleTime_;
        sampleTime_ += n;
        return AudioUnitRender(unit_, &flags, &ts, 0, UInt32(n), reinterpret_cast<AudioBufferList*>(&abl_)) == noErr;
    }

private:
    struct Abl { UInt32 n; AudioBuffer b[2]; };   // AudioBufferList with two buffers, preallocated: no allocation in render()
    AudioUnit unit_ = nullptr;
    Abl abl_{};
    int maxBlock_ = 0;
    Float64 sampleTime_ = 0;
};

} // namespace

std::unique_ptr<IMidiAudioSynth> makeAppleGmSynth() { return std::make_unique<AuGmSynth>(); }

} // namespace ai_arranger::app
