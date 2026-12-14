#include "strict_preflight.h"

#include <algorithm>
#include <map>

namespace research::phase1 {
using namespace ai_arranger::media::panative;

std::vector<std::string> strictPreflight(const CanonicalStyle& s) {
    std::vector<std::string> f;
    if (!s.elements[3].present) f.push_back("S1 Var1 missing");
    for (size_t i = 0; i < s.elements.size(); ++i) {
        const auto& el = s.elements[i];
        if (!el.present) continue;
        for (const auto& cv : el.cvs)
            for (const auto& t : cv.tracks) {
                const std::string where = std::string(kElementMappings[i].name) + " role " + std::to_string(t.role);
                const std::pair<const char*, const Parameter*> params[] = {
                    {"chordFollow", &t.chordFollow}, {"ntr", &t.ntr}, {"ntt", &t.ntt}, {"limitLow", &t.limitLow}, {"limitHigh", &t.limitHigh},
                    {"wrap", &t.wrap}, {"bassInv", &t.bassInv}, {"guitarMode", &t.guitarMode}, {"retrigger", &t.retrigger}};
                for (const auto& [name, p] : params)
                    if (p->state == Knowledge::Known) f.push_back("S3 " + where + ": " + name + " is set but cannot be written (NF-12A pending)");
            }
    }
    return f;
}

std::vector<std::string> strictWarnings(const CanonicalStyle& s) {
    std::vector<std::string> w;
    for (size_t i = 0; i < s.elements.size(); ++i) {
        const auto& el = s.elements[i];
        if (!el.present) continue;
        for (const auto& cv : el.cvs)
            for (const auto& t : cv.tracks) {
                std::map<int, int64_t> soundingUntil;
                for (const auto& e : t.events) {
                    if (e.kind != EventKind::Note) continue;
                    auto it = soundingUntil.find(e.pitch);
                    if (it != soundingUntil.end() && e.tick < it->second) {
                        w.push_back("S2 " + std::string(kElementMappings[i].name) + " role " + std::to_string(t.role) + ": pitch " +
                                    std::to_string(e.pitch) + " re-struck at tick " + std::to_string(e.tick) + " while sounding");
                        break;
                    }
                    soundingUntil[e.pitch] = std::max(soundingUntil[e.pitch], e.tick + e.duration);
                }
            }
    }
    return w;
}
}  // namespace research::phase1
