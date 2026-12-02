#ifndef AI_ARRANGER_EXPORTERS_KORG_SAME_PITCH_LIFECYCLE_H
#define AI_ARRANGER_EXPORTERS_KORG_SAME_PITCH_LIFECYCLE_H

// P7.1-M2: deterministic same-pitch retrigger lifecycle closure for one (element, channel).
// A STAGGERED retrigger (prior.on < T < prior.off) keeps both NoteOns, pitches, velocities and onsets; only the prior
// note's NoteOff moves to T (the writer orders NoteOff before NoteOn on a tick). An EQUAL-TICK duplicate cannot be
// closed without a zero-length note, which KSV-010 rejects, so it is counted and left for diagnosis; the validators
// (KSV-010/018) are never weakened. Notes keep their vector order (only off_tick/provenance bucket change).

#include "exporters/korg/korg_style_smf.h"
#include "exporters/korg/megavoice_sanitizer.h"

#include <algorithm>
#include <cstdint>
#include <numeric>
#include <vector>

namespace ai_arranger::exporters::korg::quality {

struct LifecycleClosureStats {
    uint32_t closed = 0;                       // prior notes shortened to the retrigger tick
    uint32_t closed_preserved_to_adapted = 0;  // of those, notes that were SourcePreserved (now SourceAdapted)
    uint32_t unrepresentable_same_tick = 0;    // equal-tick same-pitch duplicates left untouched
};

inline LifecycleClosureStats closeSamePitchRetriggers(std::vector<NoteSpan>& notes) {
    LifecycleClosureStats st;
    std::vector<size_t> idx(notes.size());
    std::iota(idx.begin(), idx.end(), size_t{0});
    std::stable_sort(idx.begin(), idx.end(), [&](size_t a, size_t b) {
        return notes[a].pitch != notes[b].pitch ? notes[a].pitch < notes[b].pitch : notes[a].on_tick < notes[b].on_tick;
    });
    for (size_t k = 1; k < idx.size(); ++k) {
        NoteSpan& prev = notes[idx[k - 1]];
        const NoteSpan& next = notes[idx[k]];
        if (prev.pitch != next.pitch || prev.off_tick <= next.on_tick) continue;
        if (prev.on_tick == next.on_tick) { ++st.unrepresentable_same_tick; continue; }
        prev.off_tick = next.on_tick;
        ++st.closed;
        if (prev.provenance_bucket == static_cast<uint8_t>(NoteProvenance::SourcePreserved)) {
            prev.provenance_bucket = static_cast<uint8_t>(NoteProvenance::SourceAdapted);
            ++st.closed_preserved_to_adapted;
        }
    }
    return st;
}

}  // namespace ai_arranger::exporters::korg::quality

#endif  // AI_ARRANGER_EXPORTERS_KORG_SAME_PITCH_LIFECYCLE_H
