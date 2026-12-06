#pragma once
#include "media/panative/canonical_style.h"
#include "media/panative/stg_native_writer.h"
namespace ai_arranger::media::panative {
struct SoundTriple { int msb=0, lsb=0, program=0; bool operator==(const SoundTriple&) const = default; };
enum class ResourceStatus { FactoryCatalogMatch, FactoryGm2Fallback, BlockedUserBankHold, InvalidSoundAddress };
struct ReadOnlySlotObservation { SoundTriple triple; std::string slot; };
struct ResourceResolution {
    size_t elementIndex=0, cvPosition=0, trackPosition=0;
    std::string element, role, confidence, epistemicLabel="DOCUMENTED_NOT_HW_VERIFIED", observedSlot;
    int cv=0;
    SoundTriple sourceTriple, resolvedTriple;
    ResourceStatus status=ResourceStatus::InvalidSoundAddress;
    bool hardwareVerified=false, readOnlyObserved=false;
};
struct ResourceDependencyManifest {
    std::vector<ResourceResolution> entries;
    size_t totalActiveTracks=0, factoryCatalogCount=0, gm2FallbackCount=0, blockedUserBankCount=0, invalidCount=0;
    bool canEmitNativeStg=false;
    std::vector<std::string> holdNotices={"NATIVE_SOUND_WRITE_HOLD=ACTIVE", "hardwareVerified=false", "l3Status=NOT_TESTED"};
};
ResourceDependencyManifest resolveResourceDependencies(const CanonicalStyle&, const std::vector<ReadOnlySlotObservation>& inventory={});
std::string formatManifestText(const ResourceDependencyManifest&);
std::string formatManifestJson(const ResourceDependencyManifest&);
bool applyResolvedFactorySounds(CanonicalStyle&, const ResourceDependencyManifest&);
StgBuildResult resolveBeforeWrite(const CanonicalStyle&);
StgBuildResult resolveBeforePatch(const std::string& templateBytes, const CanonicalStyle&, bool strict=true);
}
