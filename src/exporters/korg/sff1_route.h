#ifndef AI_ARRANGER_EXPORTERS_KORG_SFF1_ROUTE_H
#define AI_ARRANGER_EXPORTERS_KORG_SFF1_ROUTE_H

#include "engine/uasf/types.h"
#include "importers/sff1/sff1_types.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <set>
#include <utility>
#include <vector>

namespace ai_arranger::exporters::korg {

// CASM source -> destination channel routing (Ctb2 byte 9).
// Flat global fallback map (first config per source channel wins); callers that
// have per-section `TrackDefinition::articulation.dest_channel` populated by
// Sff1ToUasfMapper MUST prefer per-section `dest_channel` over this flat map
// so section-specific SFF2 CASM routing is never clobbered.
inline std::map<uint8_t, uint8_t> routeFromCasm(const importers::sff1::ParseResult& p) {
    std::map<uint8_t, uint8_t> route;
    for (const auto& c : p.casm_configs)
        if (c.source_channel <= 15 && c.dest_channel <= 15) route.emplace(c.source_channel, c.dest_channel);
    return route;
}

// Per-section CASM routing map: (SectionType, src_ch) -> dest_ch, honoring
// comma-separated Sdec section declarations cleanly.
inline std::map<std::pair<uasf::SectionType, uint8_t>, uint8_t>
sectionRoutesFromCasm(const importers::sff1::ParseResult& p) {
    std::map<std::pair<uasf::SectionType, uint8_t>, uint8_t> routes;
    using T = uasf::SectionType;
    auto labelToType = [](const std::string& m, T& t) -> bool {
        static const struct { const char* name; T type; } kMap[] = {
            {"Intro A", T::Intro1}, {"Intro B", T::Intro2}, {"Intro C", T::Intro3},
            {"Main A", T::Main1}, {"Main B", T::Main2}, {"Main C", T::Main3}, {"Main D", T::Main4},
            {"Fill In AA", T::Fill1}, {"Fill In BB", T::Fill2},
            {"Fill In CC", T::Fill3}, {"Fill In DD", T::Fill4},
            {"Fill In BA", T::Break},
            {"Ending A", T::Ending1}, {"Ending B", T::Ending2}, {"Ending C", T::Ending3},
        };
        for (const auto& e : kMap) if (m == e.name) { t = e.type; return true; }
        return false;
    };

    for (const auto& cs : p.casm_sections) {
        std::vector<std::string> names = cs.section_names;
        if (names.empty() && !cs.name.empty()) {
            size_t start = 0;
            while (start <= cs.name.size()) {
                const size_t comma = cs.name.find(',', start);
                const size_t end = (comma == std::string::npos) ? cs.name.size() : comma;
                size_t s = start;
                size_t e = end;
                while (s < e && static_cast<uint8_t>(cs.name[s]) <= 32) ++s;
                while (e > s && static_cast<uint8_t>(cs.name[e - 1]) <= 32) --e;
                if (e > s) names.push_back(cs.name.substr(s, e - s));
                if (comma == std::string::npos) break;
                start = comma + 1;
            }
        }
        for (const auto& sn : names) {
            T st{};
            if (!labelToType(sn, st)) continue;
            for (const auto& c : cs.tracks) {
                if (c.source_channel <= 15 && c.dest_channel <= 15) {
                    routes.emplace(std::make_pair(st, c.source_channel), c.dest_channel);
                }
            }
        }
    }
    return routes;
}

// Extract per-section FF 51 Set Tempo maps (relative source ticks -> mpqn)
// aligned with Sff1ToUasfMapper's marker ranges for opt-in --bake-rubato (P1-W3).
inline std::map<uasf::SectionType, std::vector<std::pair<uint32_t, uint32_t>>>
sectionTemposFromSff1(const importers::sff1::ParseResult& p) {
    std::map<uasf::SectionType, std::vector<std::pair<uint32_t, uint32_t>>> out;
    if (p.tempos.empty()) return out;

    using T = uasf::SectionType;
    auto markerToType = [](const std::string& m, T& t) -> bool {
        static const struct { const char* name; T type; } kMap[] = {
            {"Intro A", T::Intro1}, {"Intro B", T::Intro2}, {"Intro C", T::Intro3},
            {"Main A", T::Main1}, {"Main B", T::Main2}, {"Main C", T::Main3}, {"Main D", T::Main4},
            {"Fill In AA", T::Fill1}, {"Fill In BB", T::Fill2},
            {"Fill In CC", T::Fill3}, {"Fill In DD", T::Fill4},
            {"Fill In BA", T::Break},
            {"Ending A", T::Ending1}, {"Ending B", T::Ending2}, {"Ending C", T::Ending3},
        };
        for (const auto& e : kMap) if (m == e.name) { t = e.type; return true; }
        return false;
    };

    uint32_t lastTick = p.end_of_track_tick;
    for (const auto& sec : p.sections) {
        for (const auto& tr : sec.tracks) {
            for (const auto& ev : tr.events) lastTick = std::max(lastTick, ev.tick);
        }
    }
    for (const auto& tm : p.tempos) lastTick = std::max(lastTick, tm.tick);

    auto tempos = p.tempos;
    std::stable_sort(tempos.begin(), tempos.end(),
                     [](const importers::sff1::SmfTempo& a, const importers::sff1::SmfTempo& b) {
                         return a.tick < b.tick;
                     });

    // Compute the style's base tempo (same earliest-tick rule as Sff1ToUasfMapper)
    // so a section inheriting a single non-base tempo (e.g., 120->90 BPM right before
    // an Intro/Ending marker) is preserved rather than dropped.
    uint32_t baseMpqn = 500000u;
    if (!tempos.empty() && tempos.front().mpqn > 0) {
        const uint64_t bpm = (60'000'000ull + tempos.front().mpqn / 2) / tempos.front().mpqn;
        if (bpm >= uasf::kMinTempoBpm && bpm <= uasf::kMaxTempoBpm) {
            baseMpqn = static_cast<uint32_t>((60'000'000ull + bpm / 2) / bpm);
        }
    }
    auto tempoDiffers = [](uint32_t a, uint32_t b) {
        if (a == 0u || b == 0u || a == b) return false;
        const double bpmA = 60'000'000.0 / static_cast<double>(a);
        const double bpmB = 60'000'000.0 / static_cast<double>(b);
        return std::abs(bpmA - bpmB) > 0.01;
    };

    auto isValidTempo = [](uint32_t mpqn) {
        if (mpqn == 0u) return false;
        const uint64_t bpm = (60'000'000ull + mpqn / 2) / mpqn;
        return bpm >= uasf::kMinTempoBpm && bpm <= uasf::kMaxTempoBpm;
    };

    std::set<T> seen;
    for (size_t i = 0; i < p.markers.size(); ++i) {
        T st{};
        if (!markerToType(p.markers[i].name, st)) continue;
        uint32_t end = lastTick;
        for (size_t j = i + 1; j < p.markers.size(); ++j) {
            if (p.markers[j].tick > p.markers[i].tick) { end = p.markers[j].tick; break; }
        }
        const uint32_t start = p.markers[i].tick;
        if (end <= start) continue;
        if (!seen.insert(st).second) continue;

        // SMF standard default is 120 BPM (500000 us/quarter) until a Set Tempo
        // event occurs at or before start; never pull a future tempo backward.
        uint32_t activeAtStart = 500000u;
        for (const auto& tm : tempos) {
            if (tm.tick <= start && isValidTempo(tm.mpqn)) activeAtStart = tm.mpqn;
        }
        std::vector<std::pair<uint32_t, uint32_t>> secList;
        if (activeAtStart > 0) secList.emplace_back(0u, activeAtStart);
        for (const auto& tm : tempos) {
            if (tm.tick > start && tm.tick < end && isValidTempo(tm.mpqn)) {
                secList.emplace_back(tm.tick - start, tm.mpqn);
            }
        }
        bool hasDistinct = false;
        for (size_t k = 1; k < secList.size(); ++k) {
            if (secList[k].second != secList[0].second) { hasDistinct = true; break; }
        }
        const bool differsFromBase = !secList.empty() && tempoDiffers(secList[0].second, baseMpqn);
        if (hasDistinct || differsFromBase) {
            out.emplace(st, std::move(secList));
        }
    }
    return out;
}

} // namespace ai_arranger::exporters::korg

#endif // AI_ARRANGER_EXPORTERS_KORG_SFF1_ROUTE_H
