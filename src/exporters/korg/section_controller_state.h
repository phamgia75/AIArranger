#ifndef AI_ARRANGER_EXPORTERS_KORG_SECTION_CONTROLLER_STATE_H
#define AI_ARRANGER_EXPORTERS_KORG_SECTION_CONTROLLER_STATE_H

// P7-M6: section-aware controller state model for the final Korg Style (all modes).
//
// Pa5X plays a Style section either sequentially (Format-0 SMF import order) or by random
// access (the player jumps to a section and uses only that element's own header/tick-0 state).
// This pass makes both reads agree:
//   1. Same-tick differing CC7/CC10/CC11/CC64/CC91/CC93/Bank/PC on one channel: last value wins
//      (the effective behavior), earlier ones are removed. Nothing else is rewritten.
//   2. Same-tick ordering NoteOff -> controllers -> NoteOn (only when a controller trails a NoteOn).
//   3. Every note-bearing track whose element has no tick-0 CC7/CC11 gets explicit ones (CC10 only when the
//      previous element left a pan that differs from the style's own), so random-access entry never inherits a
//      neighbour's state. The value is the style's most common non-silent tick-0 value for that channel (never
//      a blind 127); existing tick-0 values and intentional in-section fades are untouched.
//   4. A sustain/bend left open by the previous element is released at tick 0 of the next one, and
//      any element that still ends open is closed on its last tick.
// Inserted events are tagged NoteProvenance::Synthesized so the fidelity ledger can account for them.
// Idempotent; offline; no realtime/JUCE dependency; hardwareVerified=false.

#include "exporters/korg/korg_style_smf.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace ai_arranger::exporters::korg::quality {

// P7.1-M4: per (element marker, target channel) source-owner levels. Lets the entry pass initialise a note-bearing
// element from the ACTIVE source owner's own CC7/CC11 instead of the style-wide mode of every owner that ever shared
// the target channel. -1 = the owner never sets the controller (CC11 then defaults to 127 per MIDI; CC7 to the
// existing default). `conflict` = several simultaneously active owners disagree (first owner is used, diagnosed).
struct OwnerLevel {
    int cc7 = -1;
    int cc11 = -1;
    bool conflict = false;
};
using ControllerOwnerHints = std::map<std::pair<std::string, int>, OwnerLevel>;

struct SectionControllerStats {
    uint32_t owner_levels_applied = 0;          // synthesized CC7/CC11 taken from the source owner (not style-wide mode)
    uint32_t owner_conflicts = 0;               // elements/channels with incompatible simultaneous owner levels
    uint32_t same_tick_note_order_adapted = 0;  // groups where a controller was moved before a same-tick NoteOn
    uint32_t same_tick_events_removed = 0;      // total removed (source + synthesized)
    uint32_t removed_source_events = 0;         // removed events that carried source provenance
    uint32_t removed_synthesized_events = 0;
    uint32_t order_fixed_groups = 0;
    uint32_t tick0_cc7_added = 0, tick0_cc10_added = 0, tick0_cc11_added = 0;
    uint32_t entry_sustain_releases = 0, entry_pitchbend_centers = 0;
    uint32_t end_sustain_closes = 0, end_pitchbend_closes = 0;
    uint32_t synthesizedEvents() const noexcept {
        return tick0_cc7_added + tick0_cc10_added + tick0_cc11_added + entry_sustain_releases +
               entry_pitchbend_centers + end_sustain_closes + end_pitchbend_closes;
    }
    bool changedAnything() const noexcept { return synthesizedEvents() + same_tick_events_removed + order_fixed_groups > 0; }
};

namespace section_ctl_detail {

inline bool isNoteOn(const Event& e) noexcept { return (e.status & 0xF0u) == 0x90u && e.d2 > 0u; }
inline bool isNoteOff(const Event& e) noexcept {
    return (e.status & 0xF0u) == 0x80u || ((e.status & 0xF0u) == 0x90u && e.d2 == 0u);
}
inline bool isRpnOrData(uint8_t cc) noexcept { return cc == 6u || cc == 38u || cc == 98u || cc == 99u || cc == 100u || cc == 101u; }
// Controllers whose same-tick differing values are a defect (RPN/NRPN data sequences are exempt).
inline bool isStatefulKey(const Event& e, int& key) noexcept {
    const uint8_t hi = e.status & 0xF0u;
    if (hi == 0xC0u) { key = 1000; return true; }
    if (hi != 0xB0u) return false;
    switch (e.d1) {
        case 0: case 32: case 7: case 10: case 11: case 64: case 91: case 93: key = e.d1; return true;
        default: return false;
    }
}
inline bool isControllerLike(const Event& e) noexcept {
    const uint8_t hi = e.status & 0xF0u;
    return hi == 0xB0u || hi == 0xC0u || hi == 0xE0u;
}

}  // namespace section_ctl_detail

inline SectionControllerStats normalizeSectionControllerState(Style& style, const ControllerOwnerHints* owners = nullptr) {
    using namespace section_ctl_detail;
    SectionControllerStats st;
    constexpr int kDefault7 = 100, kDefault10 = 64, kDefault11 = 127;

    // ---- style-wide "home" levels from explicit tick-0 values (silent/zero values never become home) ----
    std::map<std::pair<int, int>, std::map<int, uint32_t>> home;   // (ch,cc) -> value histogram
    for (const auto& el : style.elements)
        for (const auto& e : el.events)
            if (e.tick == 0 && (e.status & 0xF0u) == 0xB0u && (e.d1 == 7 || e.d1 == 10 || e.d1 == 11) && e.d2 > 0)
                ++home[{e.status & 0x0F, e.d1}][e.d2];
    auto homeValue = [&](int ch, int cc, int fallback) {
        const auto it = home.find({ch, cc});
        if (it == home.end()) return fallback;
        int best = fallback;
        uint32_t bestN = 0;
        for (const auto& [v, n] : it->second)
            if (n > bestN || (n == bestN && v > best)) { best = v; bestN = n; }
        return best;
    };

    std::array<int, 16> sustain{}, bend{};   // end-of-previous-element state
    bend.fill(8192);
    std::array<int, 16> prev7, prev10, prev11;   // end-of-previous-element levels (-1 = never set explicitly)
    prev7.fill(-1); prev10.fill(-1); prev11.fill(-1);

    for (auto& el : style.elements) {
        // ---- 1. same-tick differing stateful controllers: last wins ----------------------------------
        {
            std::map<std::tuple<uint32_t, int, int>, std::vector<size_t>> groups;   // (tick,ch,key) -> indexes
            for (size_t i = 0; i < el.events.size(); ++i) {
                int key;
                if (isStatefulKey(el.events[i], key)) groups[{el.events[i].tick, el.events[i].status & 0x0F, key}].push_back(i);
            }
            std::set<size_t> drop;
            for (const auto& [k, idx] : groups) {
                if (idx.size() < 2) continue;
                const Event& last = el.events[idx.back()];
                for (size_t j = 0; j + 1 < idx.size(); ++j) {
                    const Event& e = el.events[idx[j]];
                    const bool differs = e.d1 != last.d1 || e.d2 != last.d2 || e.status != last.status;
                    // identical duplicates are harmless except Bank/PC, where KSV-012 forbids duplicates
                    const bool bankPc = std::get<2>(k) == 0 || std::get<2>(k) == 32 || std::get<2>(k) == 1000;
                    if (differs || bankPc) drop.insert(idx[j]);
                }
            }
            if (!drop.empty()) {
                std::vector<Event> kept;
                kept.reserve(el.events.size());
                for (size_t i = 0; i < el.events.size(); ++i) {
                    if (drop.count(i) == 0) { kept.push_back(el.events[i]); continue; }
                    ++st.same_tick_events_removed;
                    if (el.events[i].provenance_bucket == static_cast<uint8_t>(NoteProvenance::Synthesized)) ++st.removed_synthesized_events;
                    else ++st.removed_source_events;
                }
                el.events.swap(kept);
            }
        }
        // ---- 2. NoteOff -> controllers -> NoteOn within one tick (only if a controller trails a NoteOn) ----
        {
            std::map<std::pair<uint32_t, int>, bool> sawNoteOn;
            std::set<std::pair<uint32_t, int>> bad;
            for (const auto& e : el.events) {
                const std::pair<uint32_t, int> k{e.tick, e.status & 0x0F};
                if (isNoteOn(e)) sawNoteOn[k] = true;
                else if (isControllerLike(e) && sawNoteOn[k]) bad.insert(k);
            }
            if (!bad.empty()) {
                st.order_fixed_groups += static_cast<uint32_t>(bad.size());
                st.same_tick_note_order_adapted += static_cast<uint32_t>(bad.size());
                // Reorder only inside each bad (tick,channel) group, reusing that group's own slots.
                std::map<std::pair<uint32_t, int>, std::vector<size_t>> slots;
                for (size_t i = 0; i < el.events.size(); ++i) {
                    const std::pair<uint32_t, int> k{el.events[i].tick, el.events[i].status & 0x0F};
                    if (bad.count(k)) slots[k].push_back(i);
                }
                for (const auto& [k, idx] : slots) {
                    std::vector<Event> g;
                    for (size_t i : idx) g.push_back(el.events[i]);
                    std::stable_sort(g.begin(), g.end(), [&](const Event& a, const Event& b) {
                        auto cls = [&](const Event& e) { return isNoteOff(e) ? 0 : (isNoteOn(e) ? 2 : 1); };
                        return cls(a) < cls(b);
                    });
                    for (size_t j = 0; j < idx.size(); ++j) el.events[idx[j]] = g[j];
                }
            }
        }
        // ---- 3 + 4. tick-0 init, entry release, end close -------------------------------------------------
        std::array<bool, 16> hasNote{};
        std::array<std::set<int>, 16> tick0Cc;
        std::array<std::map<int, int>, 16> tick0CcVal;
        std::array<bool, 16> hasTick0Pb{};
        for (const auto& e : el.events) {
            const int ch = e.status & 0x0F;
            const uint8_t hi = e.status & 0xF0u;
            if (isNoteOn(e)) hasNote[ch] = true;
            if (hi == 0xB0u) {
                if (e.tick == 0) {
                    tick0Cc[ch].insert(e.d1);
                    tick0CcVal[ch][e.d1] = e.d2;
                }
            } else if (hi == 0xE0u) {
                if (e.tick == 0) hasTick0Pb[ch] = true;
            }
        }
        // Compute section-local median active CC11 across note-bearing channels that set CC11 > 0
        // so missing CC11 inherits the section's musical expression baseline instead of slamming 127.
        std::vector<int> secActiveCc11;
        for (int ch = 8; ch < 16; ++ch) {
            if (!hasNote[ch]) continue;
            if (const auto vit = tick0CcVal[ch].find(11); vit != tick0CcVal[ch].end() && vit->second > 0) {
                secActiveCc11.push_back(vit->second);
            } else if (owners) {
                if (const auto oit = owners->find({el.marker, ch}); oit != owners->end() && oit->second.cc11 > 0) {
                    secActiveCc11.push_back(oit->second.cc11);
                }
            }
        }
        int sectionMedianCc11 = kDefault11;
        if (!secActiveCc11.empty()) {
            std::sort(secActiveCc11.begin(), secActiveCc11.end());
            sectionMedianCc11 = secActiveCc11[secActiveCc11.size() / 2];
        }
        std::vector<Event> tick0Adds;
        auto synth = [](uint8_t status, uint8_t d1, uint8_t d2, uint32_t tick) {
            Event e{};
            e.tick = tick; e.status = status; e.d1 = d1; e.d2 = d2;
            e.provenance_id = 0;
            e.provenance_bucket = static_cast<uint8_t>(NoteProvenance::Synthesized);
            return e;
        };
        for (int ch = 8; ch < 16; ++ch) {
            const uint8_t sb = static_cast<uint8_t>(0xB0u | ch);
            if (hasNote[ch]) {
                int h7 = homeValue(ch, 7, kDefault7);
                const int h10 = homeValue(ch, 10, kDefault10);
                int h11 = homeValue(ch, 11, sectionMedianCc11);
                if (owners) {
                    if (const auto oit = owners->find({el.marker, ch}); oit != owners->end()) {
                        h7 = oit->second.cc7 >= 0 ? oit->second.cc7 : kDefault7;
                        h11 = oit->second.cc11 >= 0 ? oit->second.cc11 : sectionMedianCc11;
                        if (oit->second.conflict) ++st.owner_conflicts;
                        if (!tick0Cc[ch].count(7) || !tick0Cc[ch].count(11)) ++st.owner_levels_applied;
                    }
                }
                // random access (Pa5X jumps straight into any element) must never depend on the previous element in file
                // order: every note-bearing track gets explicit audible tick-0 CC7/CC11 unless the source already has them
                if (!tick0Cc[ch].count(7)) { tick0Adds.push_back(synth(sb, 7, static_cast<uint8_t>(h7), 0)); ++st.tick0_cc7_added; }
                if (!tick0Cc[ch].count(10) && prev10[ch] >= 0 && prev10[ch] != h10) { tick0Adds.push_back(synth(sb, 10, static_cast<uint8_t>(h10), 0)); ++st.tick0_cc10_added; }
                if (!tick0Cc[ch].count(11)) { tick0Adds.push_back(synth(sb, 11, static_cast<uint8_t>(h11), 0)); ++st.tick0_cc11_added; }
            }
            if (hasNote[ch] || tick0Cc[ch].count(64) || hasTick0Pb[ch]) {
                if (sustain[ch] >= 64 && !tick0Cc[ch].count(64)) { tick0Adds.push_back(synth(sb, 64, 0, 0)); ++st.entry_sustain_releases; }
                if (bend[ch] != 8192 && !hasTick0Pb[ch]) {
                    tick0Adds.push_back(synth(static_cast<uint8_t>(0xE0u | ch), 0x00, 0x40, 0));
                    ++st.entry_pitchbend_centers;
                }
            }
        }
        if (!tick0Adds.empty()) {
            // after tick-0 Bank/PC, before anything that sounds
            size_t pos = 0;
            while (pos < el.events.size() && el.events[pos].tick == 0) {
                const uint8_t hi = el.events[pos].status & 0xF0u;
                const bool voiceSel = hi == 0xC0u || (hi == 0xB0u && (el.events[pos].d1 == 0 || el.events[pos].d1 == 32));
                if (!voiceSel) break;
                ++pos;
            }
            el.events.insert(el.events.begin() + static_cast<std::ptrdiff_t>(pos), tick0Adds.begin(), tick0Adds.end());
            // same canonical tick-0 order the exporter uses (Bank/PC, then controllers grouped by channel in source
            // order, then notes) so a reopened export re-exports byte-identically
            auto rank = [](const Event& e) {
                const uint8_t hi = e.status & 0xF0u;
                if (hi == 0xB0u && e.d1 == 0) return 0;
                if (hi == 0xB0u && e.d1 == 32) return 1;
                if (hi == 0xC0u) return 2;
                if (hi == 0x80u) return 4;
                if (hi == 0x90u) return 5;
                return 3;
            };
            auto end0 = el.events.begin();
            while (end0 != el.events.end() && end0->tick == 0) ++end0;
            std::stable_sort(el.events.begin(), end0, [&](const Event& a, const Event& b) {
                const int ra = rank(a), rb = rank(b);
                return std::make_tuple(ra, a.status, ra == 3 ? uint8_t{0} : a.d1) < std::make_tuple(rb, b.status, rb == 3 ? uint8_t{0} : b.d1);
            });
        }
        // recompute end state from the final stream (entry releases included) and close what is still open
        std::array<int, 16> fs{}, fb{};
        fb.fill(8192);
        for (int ch = 0; ch < 16; ++ch) { fs[ch] = sustain[ch]; fb[ch] = bend[ch]; }
        for (const auto& e : el.events) {
            const int ch = e.status & 0x0F;
            if ((e.status & 0xF0u) == 0xB0u) {
                if (e.d1 == 64) fs[ch] = e.d2;
                else if (e.d1 == 7) prev7[ch] = e.d2;
                else if (e.d1 == 10) prev10[ch] = e.d2;
                else if (e.d1 == 11) prev11[ch] = e.d2;
            } else if ((e.status & 0xF0u) == 0xE0u) fb[ch] = e.d1 | (e.d2 << 7);
        }
        if (el.length > 0) {
            const uint32_t last = el.length - 1;
            std::vector<Event> closes;
            for (int ch = 8; ch < 16; ++ch) {
                if (fs[ch] >= 64) {
                    // an existing CC64 on this exact tick is turned off in place (a 2nd same-tick CC64 would be a KSV-013 conflict)
                    bool replaced = false;
                    for (auto& e : el.events)
                        if (e.tick == last && (e.status & 0xF0u) == 0xB0u && (e.status & 0x0Fu) == static_cast<unsigned>(ch) && e.d1 == 64 && e.d2 != 0) {
                            // ledger: the original event is replaced by a synthesized close
                            ++st.same_tick_events_removed;
                            if (e.provenance_bucket == static_cast<uint8_t>(NoteProvenance::Synthesized)) ++st.removed_synthesized_events;
                            else ++st.removed_source_events;
                            e.d2 = 0; e.provenance_id = 0; e.provenance_bucket = static_cast<uint8_t>(NoteProvenance::Synthesized);
                            replaced = true;
                        }
                    if (!replaced) closes.push_back(synth(static_cast<uint8_t>(0xB0u | ch), 64, 0, last));
                    ++st.end_sustain_closes;
                    fs[ch] = 0;
                }
                if (fb[ch] != 8192) { closes.push_back(synth(static_cast<uint8_t>(0xE0u | ch), 0x00, 0x40, last)); ++st.end_pitchbend_closes; fb[ch] = 8192; }
            }
            if (!closes.empty()) {
                // keep sorted: insert after the last event at tick <= last but before NoteOffs at `last`? NoteOns are
                // forbidden at `last`; append then stable-sort by tick only.
                el.events.insert(el.events.end(), closes.begin(), closes.end());
                std::stable_sort(el.events.begin(), el.events.end(), [](const Event& a, const Event& b) { return a.tick < b.tick; });
            }
        }
        sustain = fs;
        bend = fb;
    }
    return st;
}

}  // namespace ai_arranger::exporters::korg::quality

#endif  // AI_ARRANGER_EXPORTERS_KORG_SECTION_CONTROLLER_STATE_H
