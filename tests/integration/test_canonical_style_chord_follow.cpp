// Style-level chord follow (canonical schema 2): CanonicalStyle::chordFollowMask carries Pa5X's per-Style
// ChordFollow value as an opaque 18-bit mask. Schema-1 data loads and serializes exactly as before; a schema-2 style
// round-trips the mask; the structural writer refuses a Known mask instead of dropping it (bit meanings unverified).
#include "media/panative/canonical_style.h"
#include "media/panative/stg_native_writer.h"
#include "media/panative/stg_validator.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <string>
using namespace ai_arranger::media::panative;

namespace {
CanonicalStyle cleanStyle() {
    CanonicalStyle s; s.identity = "synthetic"; s.provenance = "generated";
    for (size_t idx = 0; idx < s.elements.size(); ++idx) {
        auto& e = s.elements[idx];
        e.present = true; e.loop = (idx >= 3 && idx <= 6); e.oneShot = !e.loop; e.bars = 1; e.loopEnd = 1536;
        CanonicalCv cv; CanonicalTrack t; t.role = 4; t.sound.selectionKnown = true;
        CanonicalEvent n; n.tick = 0; n.duration = 384; n.pitch = 60; n.velocity = 90; t.events.push_back(n);
        cv.tracks.push_back(t); e.cvs.push_back(cv);
    }
    return s;
}
bool invalid(const CanonicalStyle& s, const std::string& needle) {
    for (const auto& e : validateCanonicalStyle(s)) if (e.find(needle) != std::string::npos) return true;
    return false;
}
}  // namespace

int main() {
    std::string error;
    // Schema 1 is still the default and its bytes carry no new field.
    const auto v1 = cleanStyle();
    assert(v1.schemaVersion == 1 && v1.chordFollowMask.state == Knowledge::Unknown && validateCanonicalStyle(v1).empty());
    const std::string b1 = serializeCanonicalStyle(v1);
    assert(b1.rfind("AICANON1 1 ", 0) == 0);
    CanonicalStyle back;
    assert(deserializeCanonicalStyle(b1, back, error) && back.schemaVersion == 1 && serializeCanonicalStyle(back) == b1);

    // Schema 2 appends exactly one parameter (state, value) after the schema-1 fields.
    auto v2 = cleanStyle(); v2.schemaVersion = 2;
    const std::string b2unknown = serializeCanonicalStyle(v2);
    assert(b2unknown == "AICANON1 2 " + b1.substr(11) + "0 0 ");
    v2.chordFollowMask = {Knowledge::Known, kChordFollowMaskMax};
    assert(validateCanonicalStyle(v2).empty());
    const std::string b2 = serializeCanonicalStyle(v2);
    assert(deserializeCanonicalStyle(b2, back, error) && back.schemaVersion == 2);
    assert(back.chordFollowMask.state == Knowledge::Known && back.chordFollowMask.value == 262143);
    assert(serializeCanonicalStyle(back) == b2);
    for (int value : {0, 14335, 32767}) {
        v2.chordFollowMask.value = value;
        assert(deserializeCanonicalStyle(serializeCanonicalStyle(v2), back, error) && back.chordFollowMask.value == value);
    }
    { auto s = v2; s.chordFollowMask = {Knowledge::Unsupported, 0};
      assert(deserializeCanonicalStyle(serializeCanonicalStyle(s), back, error) && back.chordFollowMask.state == Knowledge::Unsupported); }

    // Out of range, wrong schema, bad state.
    { auto s = v2; s.chordFollowMask.value = kChordFollowMaskMax + 1; assert(invalid(s, "invalid style chord follow mask")); assert(serializeCanonicalStyle(s).empty()); }
    { auto s = v2; s.chordFollowMask.value = -1; assert(invalid(s, "invalid style chord follow mask")); }
    { auto s = v1; s.chordFollowMask = {Knowledge::Known, 1}; assert(invalid(s, "needs schema version 2")); }
    { auto s = v2; s.chordFollowMask.state = static_cast<Knowledge>(3); assert(invalid(s, "invalid parameter state")); }
    { auto s = v1; s.schemaVersion = 3; assert(invalid(s, "unsupported schema version")); }
    { auto s = v1; s.schemaVersion = 0; assert(invalid(s, "unsupported schema version")); }

    // Malformed bytes: schema-2 header without the field, schema-1 header with it, unknown schema, mask out of range.
    assert(!deserializeCanonicalStyle("AICANON1 2 " + b1.substr(11), back, error));
    assert(!deserializeCanonicalStyle(b1 + "1 5 ", back, error));
    assert(!deserializeCanonicalStyle("AICANON1 3 " + b1.substr(11), back, error));
    assert(!deserializeCanonicalStyle("AICANON1 2 " + b1.substr(11) + "1 262144 ", back, error));
    assert(!deserializeCanonicalStyle("AICANON1 2 " + b1.substr(11) + "1 -1 ", back, error));

    // Writer: an Unknown mask under schema 2 writes the same bytes as schema 1; a Known mask is refused, not dropped.
    const auto w1 = buildStructuralStg(v1);
    assert(w1.ok() && validateNativeStg(w1.bytes).ok());
    { auto s = cleanStyle(); s.schemaVersion = 2; const auto w = buildStructuralStg(s); assert(w.ok() && w.bytes == w1.bytes); }
    { auto s = cleanStyle(); s.schemaVersion = 2; s.chordFollowMask = {Knowledge::Known, 262143};
      const auto w = buildStructuralStg(s);
      assert(w.error == StgBuildError::StrictStructureRejected && w.bytes.empty());
      assert(w.message.find("Style chordFollowMask is set but cannot be written yet") != std::string::npos);
      assert(strictStructuralFindings(s).size() == 1u); }
    { auto s = cleanStyle(); s.schemaVersion = 2; s.chordFollowMask = {Knowledge::Unsupported, 0}; assert(buildStructuralStg(s).ok()); }
    return 0;
}
