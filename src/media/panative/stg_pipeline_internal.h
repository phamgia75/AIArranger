#pragma once

#include "media/panative/canonical_style.h"
#include "media/panative/root_tree.h"
#include "media/panative/stg_native_writer.h"
#include "media/panative/stg_template_audit.h"
#include "media/panative/stg_validator.h"

#include <string>
#include <utility>

// Private internal header for panative .cpp translation units ONLY
// (stg_validator.cpp, stg_template_audit.cpp, stg_native_writer.cpp, ccr_canonical_stg_bridge.cpp).
// Do NOT include this header from any public panative header or external caller.

namespace ai_arranger::media::panative::detail {

// Runs the exact same unconditional validation (including NATIVE_SOUND_WRITE_HOLD and
// forbidden native sound artifact scanning) as validateNativeStg(). When validation
// succeeds and parsedRootOut is non-null, moves the parsed RootTree into *parsedRootOut
// so internal pipeline stages can audit/patch without re-parsing or re-scanning.
StgValidationResult validateNativeStgWithTree(
    const std::string& bytes,
    roottree::Node* parsedRootOut);

class ValidatedTemplateAudit;

// Single-pass template validation + NF-12A compatibility audit: parses RootTree ONCE,
// enforces unconditional validateNativeStg() (including NATIVE_SOUND_WRITE_HOLD and
// forbidden sound artifact scanning) ONCE, and audits the parsed tree ONCE.
ValidatedTemplateAudit validateAndAuditStgTemplate(
    const std::string& templateBytes,
    const CanonicalStyle& style,
    const StgTemplateAuditOptions& options = {});

// Builds a structural .stg and reports the single mandatory post-emit validateNativeStg() result.
StgBuildResult buildStructuralStgValidated(
    const CanonicalStyle& style,
    StgValidationResult& postEmitValidationOut,
    bool& postEmitValidatedOut);

// Patches a template already validated+audited via validateAndAuditStgTemplate().
// Fails closed if audited did not pass both structural/HOLD validation and NF-12A compatibility,
// and unconditionally runs post-emit validateNativeStg(..., true) + verifyOpaqueLeavesPreserved().
StgBuildResult patchAuditedStgTemplate(
    const std::string& templateBytes,
    ValidatedTemplateAudit&& audited,
    const CanonicalStyle& style,
    StgValidationResult& postEmitValidationOut,
    bool& postEmitValidatedOut);

// Single-use capability token carrying the validated+audited template RootTree.
// Constructor and all state are strictly private so only validateAndAuditStgTemplate()
// can produce an instance (compile-time impossible to forge an unverified audit).
class ValidatedTemplateAudit {
public:
    ValidatedTemplateAudit(const ValidatedTemplateAudit&) = delete;
    ValidatedTemplateAudit& operator=(const ValidatedTemplateAudit&) = delete;

    ValidatedTemplateAudit(ValidatedTemplateAudit&& other)
        : baseValidation_(std::move(other.baseValidation_)),
          compatibility_(std::move(other.compatibility_)),
          parsedRoot_(std::move(other.parsedRoot_)),
          hasParsedRoot_(other.hasParsedRoot_) {
        other.hasParsedRoot_ = false;
        other.compatibility_.compatible = false;
    }

    ValidatedTemplateAudit& operator=(ValidatedTemplateAudit&& other) {
        if (this != &other) {
            baseValidation_ = std::move(other.baseValidation_);
            compatibility_ = std::move(other.compatibility_);
            parsedRoot_ = std::move(other.parsedRoot_);
            hasParsedRoot_ = other.hasParsedRoot_;
            other.hasParsedRoot_ = false;
            other.compatibility_.compatible = false;
        }
        return *this;
    }

    ~ValidatedTemplateAudit() = default;

    const StgValidationResult& baseValidation() const noexcept { return baseValidation_; }
    const StgTemplateCompatibilityReport& compatibility() const noexcept { return compatibility_; }
    bool hasParsedRoot() const noexcept { return hasParsedRoot_; }

private:
    ValidatedTemplateAudit() = default;

    StgValidationResult baseValidation_;
    StgTemplateCompatibilityReport compatibility_;
    roottree::Node parsedRoot_;
    bool hasParsedRoot_ = false;

    friend ValidatedTemplateAudit validateAndAuditStgTemplate(
        const std::string& templateBytes,
        const CanonicalStyle& style,
        const StgTemplateAuditOptions& options);

    friend StgBuildResult patchAuditedStgTemplate(
        const std::string& templateBytes,
        ValidatedTemplateAudit&& audited,
        const CanonicalStyle& style,
        StgValidationResult& postEmitValidationOut,
        bool& postEmitValidatedOut);

    friend StgTemplateCompatibilityReport ai_arranger::media::panative::auditStgTemplateCompatibility(
        const std::string& templateBytes,
        const CanonicalStyle& style,
        const StgTemplateAuditOptions& options);
};

} // namespace ai_arranger::media::panative::detail
