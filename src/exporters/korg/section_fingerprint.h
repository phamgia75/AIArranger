#ifndef AI_ARRANGER_EXPORTERS_KORG_SECTION_FINGERPRINT_H
#define AI_ARRANGER_EXPORTERS_KORG_SECTION_FINGERPRINT_H

// P7-M5: musical fingerprints per section (note density, rhythmic onset histogram, active track mask,
// register span, dynamic energy, pitch-class content) for the PARSED SOURCE and for the converted Korg
// style, and an anti-collapse comparison: distinct source sections must stay distinct after conversion.
// Channel-agnostic features on purpose (the allocator may move/merge tracks), so a legitimate re-allocation
// is not reported as collapse. Deterministic, offline, header-only.

#include "engine/uasf/types.h"
#include "exporters/korg/cv_splitter.h"
#include "exporters/korg/korg_style_smf.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace ai_arranger::exporters::korg::quality {

struct SectionFingerprint {
    std::string base;                       // "i1","v2","f3","e1","br"
    std::string marker;                     // converted marker used (cv1) or source section name
    uint32_t note_count = 0;
    double notes_per_bar = 0.0;
    std::array<double, 16> onset_all{};     // normalized onset histogram over one bar (16 slots)
    std::array<double, 16> onset_low{};     // same, notes below C3 (48): bass/foundation pulse
    std::array<double, 12> pitch_class{};   // normalized
    uint16_t channel_mask = 0;              // channels 8..15 -> bits 0..7 (Korg), source: dest or own channel
    uint8_t pitch_lo = 127, pitch_hi = 0;
    double mean_velocity = 0.0;
    // P7.1-M1: condition this fingerprint was measured under (0 = unconditioned / all tracks) and what the
    // conditioning kept or set aside, so nothing is silently discarded from a baseline.
    uint8_t cv_index = 0;
    uint32_t tracks_total = 0;            // source tracks carrying notes in the section
    uint32_t tracks_selected = 0;         // active under this CV's chord family
    uint32_t tracks_excluded_by_mask = 0; // set aside because their chord mask excludes this CV's family
    uint32_t tracks_mask_absent = 0;      // no CASM metadata: mask unknown, treated as all-chords (explicit)
    uint32_t channel_mask_conflicts = 0;  // destination channels holding chord-disjoint alternatives (kept apart)
};

inline std::string fingerprintBaseOfMarker(const std::string& m) {
    return m == "br" ? std::string("br") : (m.size() >= 2 ? m.substr(0, 2) : m);
}

inline std::string fingerprintBaseOfSection(uasf::SectionType t) {
    using ST = uasf::SectionType;
    switch (t) {
        case ST::Intro1: return "i1"; case ST::Intro2: return "i2"; case ST::Intro3: return "i3";
        case ST::Main1: return "v1";  case ST::Main2: return "v2";  case ST::Main3: return "v3"; case ST::Main4: return "v4";
        case ST::Fill1: return "f1";  case ST::Fill2: return "f2";  case ST::Fill3: return "f3"; case ST::Fill4: return "f4";
        case ST::Ending1: return "e1"; case ST::Ending2: return "e2"; case ST::Ending3: return "e3";
        case ST::Break: return "br";
    }
    return "";
}

namespace fingerprint_detail {
struct Acc {
    SectionFingerprint f;
    uint64_t vel_sum = 0;
    void note(uint64_t tickInBar, uint64_t barTicks, uint8_t pitch, uint8_t vel, int ch) {
        ++f.note_count;
        const size_t slot = barTicks ? static_cast<size_t>((tickInBar % barTicks) * 16u / barTicks) : 0u;
        f.onset_all[std::min<size_t>(slot, 15)] += 1.0;
        if (pitch < 48) f.onset_low[std::min<size_t>(slot, 15)] += 1.0;
        f.pitch_class[pitch % 12] += 1.0;
        if (ch >= 8 && ch <= 15) f.channel_mask = static_cast<uint16_t>(f.channel_mask | (1u << (ch - 8)));
        f.pitch_lo = std::min(f.pitch_lo, pitch);
        f.pitch_hi = std::max(f.pitch_hi, pitch);
        vel_sum += vel;
    }
    SectionFingerprint finish(uint32_t bars) {
        auto norm = [](auto& a) {
            double s = 0;
            for (double v : a) s += v;
            if (s > 0) for (double& v : a) v /= s;
        };
        norm(f.onset_all); norm(f.onset_low); norm(f.pitch_class);
        f.notes_per_bar = bars ? double(f.note_count) / double(bars) : 0.0;
        f.mean_velocity = f.note_count ? double(vel_sum) / double(f.note_count) : 0.0;
        if (f.note_count == 0) { f.pitch_lo = 0; f.pitch_hi = 0; }
        return f;
    }
};
inline int popcount16(uint16_t v) { int c = 0; while (v) { c += v & 1u; v >>= 1u; } return c; }
inline double cosine(const double* a, const double* b, size_t n) {
    double dot = 0, na = 0, nb = 0;
    for (size_t i = 0; i < n; ++i) { dot += a[i] * b[i]; na += a[i] * a[i]; nb += b[i] * b[i]; }
    return (na > 0 && nb > 0) ? dot / std::sqrt(na * nb) : (na == nb ? 1.0 : 0.0);
}
}  // namespace fingerprint_detail

// Converted style: one fingerprint per base section, taken from its cv1 element (or `br`).
inline std::vector<SectionFingerprint> fingerprintKorgStyle(const Style& s) {
    std::vector<SectionFingerprint> out;
    for (const auto& el : s.elements) {
        const std::string base = fingerprintBaseOfMarker(el.marker);
        if (el.marker != "br" && el.marker.substr(2) != "cv1") continue;
        const uint64_t bar = s.ppqn ? uint64_t{s.ppqn} * 4u * el.num / std::max<uint8_t>(el.den, 1) : 0;
        fingerprint_detail::Acc a;
        for (const auto& e : el.events)
            if ((e.status & 0xF0u) == 0x90u && e.d2 > 0) a.note(e.tick, bar, e.d1, e.d2, e.status & 0x0F);
        auto f = a.finish(bar ? static_cast<uint32_t>(el.length / bar) : 0);
        f.base = base;
        f.marker = el.marker;
        out.push_back(f);
    }
    return out;
}

// Parsed source style (UASF): one fingerprint per section type.
inline std::vector<SectionFingerprint> fingerprintSource(const uasf::StyleDefinition& st) {
    std::vector<SectionFingerprint> out;
    for (const auto& sec : st.sections) {
        const uint32_t res = sec.resolution ? sec.resolution : (st.resolution ? st.resolution : 480);
        const uint64_t bar = uint64_t{res} * 4u * std::max<uint32_t>(sec.beats_per_bar, 1) / std::max<uint32_t>(sec.beat_note, 1);
        fingerprint_detail::Acc a;
        for (const auto& t : sec.tracks) {
            const int ch = t.articulation.dest_channel <= 15 ? t.articulation.dest_channel : t.midi_channel;
            for (const auto& e : t.events)
                if (e.type == uasf::MidiEventType::NoteOn && e.data2 > 0) a.note(e.tick, bar, e.data1, e.data2, ch);
        }
        auto f = a.finish(sec.bars);
        f.base = fingerprintBaseOfSection(sec.type);
        f.marker = sec.name;
        out.push_back(f);
    }
    return out;
}

// P7.1-M1: CV-condition-matched SOURCE fingerprint. The emitted CV `cv_index` of a section only plays the tracks whose
// CASM chord-mute mask is active under that CV's chord family (CV1 Major, CV2 Minor, ...; on 2-CV sections non-Major/Minor
// families fold into CV1 and Dim-only into CV2, exactly as planSectionCvs does). Comparing that against an unconditioned
// all-track source mixes Major and Minor alternatives with a CV1-only output. Tracks are never altered; the ones set
// aside are counted in the fingerprint so the baseline stays honest. cv_index 0 = unconditioned (all tracks).
inline bool sourceTrackActiveInCv(uint64_t chord_mask, uint8_t cv_index, uint8_t max_cv) {
    chord_mask &= kMaskAllChords;
    if (cv_index == 0) return true;
    if (max_cv == 0) return cv_index == 1 ? true : false;           // Break: single "br" element, Major-preferred
    if (cv_index > max_cv) return false;
    const auto& slot = cv_detail::kCvSlots[cv_index - 1];
    if ((chord_mask & slot.family_mask) != 0) return true;
    if (max_cv == 2) {
        // 2-CV sections: tracks with no Major/Minor bit fold (Dim-only -> cv2, everything else -> cv1)
        if ((chord_mask & (kMaskMajor | kMaskMinor)) != 0) return false;
        const bool dim_only = (chord_mask & kMaskDim) != 0 && (chord_mask & (kMaskDom7 | kMaskSus | kMaskOther)) == 0;
        return chord_mask != 0 && ((dim_only ? 2 : 1) == cv_index);
    }
    return false;
}

inline std::vector<SectionFingerprint> fingerprintSourceConditioned(const uasf::StyleDefinition& st, uint8_t cv_index = 1) {
    std::vector<SectionFingerprint> out;
    for (const auto& sec : st.sections) {
        const uint32_t res = sec.resolution ? sec.resolution : (st.resolution ? st.resolution : 480);
        const uint64_t bar = uint64_t{res} * 4u * std::max<uint32_t>(sec.beats_per_bar, 1) / std::max<uint32_t>(sec.beat_note, 1);
        const uint8_t maxCv = maxCvCountFor(sec.type);
        const uint8_t want = sec.type == uasf::SectionType::Break ? uint8_t{1} : cv_index;
        fingerprint_detail::Acc a;
        uint32_t total = 0, selected = 0, excluded = 0, absent = 0;
        std::map<int, std::vector<uint64_t>> masksByDest;
        for (const auto& t : sec.tracks) {
            bool hasNote = false;
            for (const auto& e : t.events) if (e.type == uasf::MidiEventType::NoteOn && e.data2 > 0) { hasNote = true; break; }
            if (!hasNote) continue;
            ++total;
            if (!t.articulation.has_casm_meta) ++absent;
            const int ch = t.articulation.dest_channel <= 15 ? t.articulation.dest_channel : t.midi_channel;
            const uint64_t cm = t.articulation.has_casm_meta ? t.articulation.chord_mute_mask : kMaskAllChords;
            masksByDest[ch].push_back(cm & kMaskAllChords);
            if (!sourceTrackActiveInCv(cm, want, maxCv)) { ++excluded; continue; }
            ++selected;
            for (const auto& e : t.events)
                if (e.type == uasf::MidiEventType::NoteOn && e.data2 > 0) a.note(e.tick, bar, e.data1, e.data2, ch);
        }
        uint32_t conflicts = 0;
        for (const auto& [ch, masks] : masksByDest) {
            (void)ch;
            bool disjoint = false;
            for (size_t i = 0; i < masks.size() && !disjoint; ++i)
                for (size_t j = i + 1; j < masks.size(); ++j) if ((masks[i] & masks[j]) == 0) { disjoint = true; break; }
            if (disjoint) ++conflicts;
        }
        auto f = a.finish(sec.bars);
        f.base = fingerprintBaseOfSection(sec.type);
        f.marker = sec.name;
        f.cv_index = want;
        f.tracks_total = total; f.tracks_selected = selected; f.tracks_excluded_by_mask = excluded;
        f.tracks_mask_absent = absent; f.channel_mask_conflicts = conflicts;
        out.push_back(f);
    }
    return out;
}

// Weighted components (each already multiplied by its weight; they sum to the total).
struct FingerprintComponents {
    double onset = 0, low_onset = 0, pitch_class = 0, density = 0, channel_count = 0, total = 0;
};

inline FingerprintComponents fingerprintComponents(const SectionFingerprint& a, const SectionFingerprint& b) {
    using namespace fingerprint_detail;
    FingerprintComponents c;
    if (a.note_count == 0 || b.note_count == 0) { c.total = a.note_count == b.note_count ? 1.0 : 0.0; return c; }
    c.onset = 0.30 * cosine(a.onset_all.data(), b.onset_all.data(), 16);
    c.low_onset = 0.15 * cosine(a.onset_low.data(), b.onset_low.data(), 16);
    c.pitch_class = 0.25 * cosine(a.pitch_class.data(), b.pitch_class.data(), 12);
    c.density = 0.20 * (1.0 - std::min(1.0, std::fabs(a.notes_per_bar - b.notes_per_bar) / std::max(1.0, std::max(a.notes_per_bar, b.notes_per_bar))));
    c.channel_count = 0.10 * (1.0 - std::fabs(popcount16(a.channel_mask) - popcount16(b.channel_mask)) / 8.0);
    c.total = c.onset + c.low_onset + c.pitch_class + c.density + c.channel_count;
    return c;
}

// Similarity in [0,1]: rhythm (all + low onsets), harmony (pitch classes), density and voice-count agreement.
inline double fingerprintSimilarity(const SectionFingerprint& a, const SectionFingerprint& b) {
    return fingerprintComponents(a, b).total;
}

struct SectionCollapseFinding {
    std::string a, b;               // base sections, e.g. "v3","v4"
    double source_similarity = 0.0;
    double output_similarity = 0.0;
    bool collapsed = false;
};

struct SectionCollapseReport {
    std::vector<SectionCollapseFinding> pairs;
    uint32_t collapsed_pairs = 0;
    uint32_t compared_pairs = 0;
    std::vector<std::string> missing_in_output;     // source sections with notes that have no converted element
    double max_delta = 0.0;
};

struct CollapseOptions {
    double min_output_similarity = 0.93;   // collapse requires the output pair to be this alike ...
    double min_delta = 0.04;               // ... AND this much more alike than the same pair in the source
};

// Same-family pairs only (Main/Main, Intro/Intro, Fill/Fill, Ending/Ending), plus Intro/Main and Fill/Main which
// are the owner-reported collapse cases ("Variation, Intro and Fill sound excessively similar").
inline SectionCollapseReport compareSectionDistinction(const std::vector<SectionFingerprint>& src,
                                                       const std::vector<SectionFingerprint>& out,
                                                       const CollapseOptions& opt = {}) {
    SectionCollapseReport r;
    std::map<std::string, const SectionFingerprint*> S, O;
    for (const auto& f : src) if (!S.count(f.base)) S[f.base] = &f;
    for (const auto& f : out) if (!O.count(f.base)) O[f.base] = &f;
    for (const auto& [base, f] : S)
        if (f->note_count > 0 && !O.count(base)) r.missing_in_output.push_back(base);
    auto family = [](const std::string& b) { return b.empty() ? '?' : b[0]; };
    for (auto ia = S.begin(); ia != S.end(); ++ia) {
        for (auto ib = std::next(ia); ib != S.end(); ++ib) {
            const char fa = family(ia->first), fb = family(ib->first);
            const bool related = fa == fb || (fa == 'f' && fb == 'v') || (fa == 'i' && fb == 'v') || (fa == 'v' && fb == 'f') || (fa == 'v' && fb == 'i');
            if (!related || ia->second->note_count == 0 || ib->second->note_count == 0) continue;
            const auto oa = O.find(ia->first), ob = O.find(ib->first);
            if (oa == O.end() || ob == O.end()) continue;
            SectionCollapseFinding c;
            c.a = ia->first; c.b = ib->first;
            c.source_similarity = fingerprintSimilarity(*ia->second, *ib->second);
            c.output_similarity = fingerprintSimilarity(*oa->second, *ob->second);
            c.collapsed = c.output_similarity >= opt.min_output_similarity && (c.output_similarity - c.source_similarity) >= opt.min_delta;
            r.max_delta = std::max(r.max_delta, c.output_similarity - c.source_similarity);
            ++r.compared_pairs;
            if (c.collapsed) ++r.collapsed_pairs;
            r.pairs.push_back(std::move(c));
        }
    }
    return r;
}

}  // namespace ai_arranger::exporters::korg::quality

#endif  // AI_ARRANGER_EXPORTERS_KORG_SECTION_FINGERPRINT_H
