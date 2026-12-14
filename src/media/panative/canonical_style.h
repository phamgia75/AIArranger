#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace ai_arranger::exporters::korg { struct Style; }
namespace ai_arranger::media::panative {
enum class SourceKind { YamahaSff, AimtInferred, Synthetic, Unknown };
enum class Knowledge { Unknown, Known, Unsupported };
struct Parameter { Knowledge state = Knowledge::Unknown; int value = 0; };
struct Meter { int numerator = 4; int denominator = 4; };
struct SoundIdentity {
    int bankMsb = 0, bankLsb = 0, program = 0;
    bool selectionKnown = false;
    bool isUserBank = false;
    std::string mappingConfidence, soundLabel;
};
enum class EventKind { Note, Keyswitch, ControlChange, PitchBend, Sustain, Expression, Mix };
struct CanonicalEvent {
    EventKind kind = EventKind::Note;
    int64_t tick = 0, duration = 0;
    int channel = 1, pitch = 0, velocity = 0, value = 0, controller = 0;
    std::string articulation;
};
struct CanonicalTrack {
    int role = 1;
    SoundIdentity sound;
    // chordFollow here is the schema-1 per-track field, kept so existing data still loads. A survey of 12 real Pa5X
    // Styles found no per-track chord-follow setting; Pa5X stores it once per Style (CanonicalStyle::chordFollowMask).
    Parameter chordFollow, ntr, ntt, limitLow, limitHigh, wrap, bassInv, guitarMode, retrigger;
    std::vector<CanonicalEvent> events;
};
struct CanonicalCv {
    int cvIndex = 1;
    int referenceRoot = 0;
    std::string referenceChord = "Major7";
    Knowledge applicabilityState = Knowledge::Unknown;
    uint64_t applicabilityMask = 0;
    Knowledge chordTableState = Knowledge::Unknown;
    std::vector<int> chordTable;
    std::vector<CanonicalTrack> tracks;
};
struct CanonicalElement {
    bool present = false;
    Meter meter;
    bool oneShot = false, loop = false;
    int bars = 0;
    int64_t loopStart = 0, loopEnd = 0;
    std::vector<CanonicalCv> cvs;
};
struct ElementMapping { const char* name; int role; int scene; };
inline constexpr std::array<ElementMapping, 15> kElementMappings = {{{"Intro1",4,1},{"Intro2",5,2},{"CountIn",11,3},{"Var1",0,4},{"Var2",1,5},{"Var3",2,6},{"Var4",3,7},{"Fill1",6,8},{"Fill2",7,9},{"Fill3",13,10},{"Fill4",14,11},{"Break",10,12},{"End1",8,13},{"End2",9,14},{"End3",12,15}}};
// Schema 1: the original format. Schema 2 adds CanonicalStyle::chordFollowMask; schema-1 input still loads.
inline constexpr int kCanonicalSchemaVersionMax = 2;
// Pa5X stores chord following once per Style, as the raw value of StyleClip PARAMS/ChordFollow@value. Values seen
// in 12 real Styles: 262143 (all 18 low bits), 32767, 14335, 0. What each bit controls is UNVERIFIED, so the value
// is carried as an opaque 18-bit mask and nothing interprets or writes it yet.
inline constexpr int kChordFollowMaskMax = (1 << 18) - 1;
struct CanonicalStyle {
    int schemaVersion = 1;
    std::string identity, provenance;
    SourceKind source = SourceKind::Synthetic;
    double tempoBpm = 120;
    Meter defaultMeter;
    int ppqn = 384;
    std::array<CanonicalElement, 15> elements;
    Parameter chordFollowMask;  // Style-level; schema 2 only. See kChordFollowMaskMax.
    std::vector<std::string> diagnostics;
    bool hardwareVerified = false;
    std::string l3Status = "NOT_TESTED";
    std::string epistemicLabel = "STRUCTURALLY_VALID_UNVERIFIED_ON_PA5X";
};
std::vector<std::string> validateCanonicalStyle(const CanonicalStyle& style);
// Deterministic text interchange; decoding is bounded and validates the result.
std::string serializeCanonicalStyle(const CanonicalStyle& style);
bool deserializeCanonicalStyle(const std::string& bytes, CanonicalStyle& style, std::string& error);
bool fromKorgStyle(const exporters::korg::Style& source, CanonicalStyle& style, std::string& error);
}
