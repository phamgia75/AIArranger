cmake_minimum_required(VERSION 3.20)
# OBJC/OBJCXX are required by the JUCE macOS app (.m/.mm); the engine itself is
# pure C++. They are enabled on Apple only, so the portable core (and its tests)
# also configures with a plain C/C++ toolchain (e.g. the Linux CI job).
project(ai-arranger-engine VERSION 0.2.0 LANGUAGES C CXX)
if(APPLE)
    enable_language(OBJC OBJCXX)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(APPLE)
    find_library(COREAUDIO CoreAudio REQUIRED)
    find_library(AUDIOUNIT AudioUnit REQUIRED)
    find_library(COREMIDI CoreMIDI REQUIRED)
    find_library(COREFOUNDATION CoreFoundation REQUIRED)
    find_library(AUDIOTOOLBOX AudioToolbox REQUIRED)
endif()
find_package(Threads REQUIRED)

# ── Engine library (vendor-agnostic runtime) ──────────────────────────
file(GLOB_RECURSE ENGINE_SRC
    src/engine/realtime/*.cpp
    src/engine/midi/*.cpp
    src/engine/trace/*.cpp
    src/engine/arranger/*.cpp
    src/engine/uasf/*.cpp
    src/engine/music/*.cpp
    src/engine/articulation/*.cpp
    src/engine/performance/*.cpp
    src/engine/control/*.cpp
    src/engine/chord/*.cpp
    src/engine/integration/*.cpp
    src/session/*.cpp
    src/control/*.cpp
    src/ui/*.cpp
    src/midi/*.cpp
    src/performance/*.cpp
)

# Split the Apple-framework I/O adapters out of the portable core so the core
# links NO Apple framework (iOS-first portability — see
# docs/gate-plans/IOS_THIN_VERTICAL_SLICE_PLAN.md §1). The target boundary is what
# matters; physical relocation into src/platform/apple/ is a cosmetic follow-up.
set(PLATFORM_APPLE_SRC
    ${CMAKE_SOURCE_DIR}/src/engine/midi/coremidi_out.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/midi/coremidi_in.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/realtime/coreaudio_driver.cpp
)
list(REMOVE_ITEM ENGINE_SRC ${PLATFORM_APPLE_SRC})

# ── Portable core (NO Apple framework) ────────────────────────────────
add_library(arranger-engine STATIC ${ENGINE_SRC})
target_include_directories(arranger-engine PUBLIC src)
target_link_libraries(arranger-engine PUBLIC Threads::Threads)
# GCC/Linux: std::atomic of a non-lock-free size (e.g. std::atomic<EngineSnapshot>)
# lowers to libatomic's __atomic_load/__atomic_store. Apple's toolchain resolves
# these from the system runtime, so only non-Apple hosts link libatomic.
if(NOT APPLE AND NOT MSVC)
    target_link_libraries(arranger-engine PUBLIC atomic)
endif()

# ── Gate 3 latency trace harness (default OFF — production zero-overhead) ──
# When OFF, every AIARR_TRACE_* macro compiles to nothing, no ring is allocated,
# and no trace symbols are emitted. Turn on for measurement with:
#     cmake -DAIARR_LATENCY_TRACE=ON ...
# PUBLIC so the platform layer, tests, tools, and the app all see the same gate.
option(AIARR_LATENCY_TRACE "Enable Gate 3 RT-safe latency trace harness" OFF)
if(AIARR_LATENCY_TRACE)
    target_compile_definitions(arranger-engine PUBLIC AIARR_LATENCY_TRACE)
    message(STATUS "AIArranger: latency trace harness ENABLED (AIARR_LATENCY_TRACE)")
endif()

# ── Apple platform layer (CoreMIDI / CoreAudio adapters) ──────────────
# Isolates every direct Apple-framework dependency. The core sees only the
# vendor-neutral interfaces (IMidiOutputProvider, IRealtimeClock, ...).
# On non-Apple hosts the layer does not exist: PLATFORM_LIBS is empty and every
# target that genuinely needs CoreMIDI/CoreAudio is skipped (APPLE_ONLY_TESTS).
if(APPLE)
    add_library(platform-apple STATIC ${PLATFORM_APPLE_SRC})
    target_include_directories(platform-apple PUBLIC src)
    target_link_libraries(platform-apple PUBLIC arranger-engine
        ${COREAUDIO} ${AUDIOUNIT} ${COREMIDI} ${COREFOUNDATION} ${AUDIOTOOLBOX})
    set(PLATFORM_LIBS platform-apple)
else()
    set(PLATFORM_LIBS "")
    message(STATUS "AIArranger: non-Apple host — building the portable core only "
                   "(no platform-apple, no CoreMIDI/CoreAudio tests/tools)")
endif()

# Tests that exercise the Apple platform layer directly (CoreMidiOut /
# CoreMidiOutputProvider / mach host time). Built and run on Apple only.
# Genos style corpus for the private acceptance run. The files are user-owned Yamaha
# content and are not in this repository (issue #27): point this at a private copy
# outside the repo. Each test below that uses it is registered as `test_x` (public
# checks, run everywhere) and `test_x_corpus` (the corpus checks): with no corpus the
# `_corpus` entries print CORPUS UNAVAILABLE and are reported as Skipped, never passed.
set(AIARR_GENOS_CORPUS_DIR "" CACHE PATH
    "Directory holding the private Genos .sty acceptance corpus (issue #27)")
# Public checks plus corpus checks (tests/support/genos_corpus.h).
set(GENOS_CORPUS_TESTS
    test_aiarranger_convert_cli test_auto_fill test_genos_facade_runtime test_korg_sound_map
    test_scheduler_timing test_section_lifecycle test_sff1_mapper_casm_ntr test_sff1_smf_decode
    test_sff1_tempo test_style_load_safety test_time_signature test_uasf_deterministic_init
    test_uasf_golden test_uasf_tempo)
# Corpus checks only: registered as `test_x_corpus` alone (their public mirror is
# tests/exporters/test_synthetic_corpus.cpp on the CC0 fixtures/synthetic styles).
set(GENOS_CORPUS_ONLY_TESTS
    test_corpus_split_validation test_korg_corpus_conversion test_per_channel_split
    test_sff1_load_and_play_e2e test_sty_to_uasf_roundtrip)
function(aiarr_add_test name)
    if(NOT name IN_LIST GENOS_CORPUS_ONLY_TESTS)
        add_test(NAME ${name} COMMAND ${name})
    endif()
    if(name IN_LIST GENOS_CORPUS_TESTS OR name IN_LIST GENOS_CORPUS_ONLY_TESTS)
        add_test(NAME ${name}_corpus COMMAND ${name} --corpus)
        set_tests_properties(${name}_corpus PROPERTIES SKIP_RETURN_CODE 77 LABELS private-corpus)
    endif()
endfunction()
file(GLOB _genos_sty "${AIARR_GENOS_CORPUS_DIR}/*.sty")
if(AIARR_GENOS_CORPUS_DIR AND _genos_sty)
    message(STATUS "AIArranger: private Genos corpus at ${AIARR_GENOS_CORPUS_DIR}")
else()
    message(STATUS "AIArranger: no private Genos corpus; the *_corpus tests will report Skipped (issue #27)")
endif()

set(APPLE_ONLY_TESTS test_coremidi_out test_latency_stability test_midi_output_provider test_coremidi_reinit test_midi_output_safety)

# ── Importer library (vendor SFF1/SFF2 isolation) ─────────────────────
file(GLOB_RECURSE IMPORTER_SFF1_SRC
    src/importers/sff1/*.cpp
)

add_library(importer-sff1 STATIC ${IMPORTER_SFF1_SRC})
target_include_directories(importer-sff1 PUBLIC src)
target_link_libraries(importer-sff1 arranger-engine)

# ── Korg Pa5X style exporter (UASF -> Korg Style SMF separated by markers) ──
# Depends on the portable core only; the SFF1 routing helper is header-only.
add_library(exporter-korg STATIC
    src/exporters/korg/korg_style_smf.cpp
    src/exporters/korg/genos_to_korg.cpp
    src/exporters/korg/sound_map.cpp)
target_include_directories(exporter-korg PUBLIC src)
target_link_libraries(exporter-korg PUBLIC arranger-engine)

# ── Style Studio editing core (non-real-time UASF edits, undo, SMF import/export) ──
add_library(style-edit STATIC src/style_edit/style_editor.cpp)
target_include_directories(style-edit PUBLIC src)
target_link_libraries(style-edit PUBLIC exporter-korg arranger-engine)

# ── Tests ─────────────────────────────────────────────────────────────
# Each test file is a standalone program with its own main(). We build
# one executable per file and register it with CTest, rather than linking
# them all into a single binary (which would collide on main()).
find_package(Threads REQUIRED)
enable_testing()

file(GLOB TEST_SRC tests/engine/*.cpp)
foreach(test_file ${TEST_SRC})
    get_filename_component(test_name ${test_file} NAME_WE)
    if(NOT APPLE AND test_name IN_LIST APPLE_ONLY_TESTS)
        continue()
    endif()
    add_executable(${test_name} ${test_file})
    target_link_libraries(${test_name} importer-sff1 ${PLATFORM_LIBS} arranger-engine Threads::Threads)
    target_compile_definitions(${test_name} PRIVATE
        CORPUS_DIR="${AIARR_GENOS_CORPUS_DIR}"
        REPO_DIR="${CMAKE_SOURCE_DIR}")
    aiarr_add_test(${test_name})
endforeach()

# ── Gate 12 realtime performer-layer tests ────────────────────────────
file(GLOB REALTIME_TEST_SRC tests/realtime/*.cpp)
foreach(test_file ${REALTIME_TEST_SRC})
    get_filename_component(test_name ${test_file} NAME_WE)
    if(NOT APPLE AND test_name IN_LIST APPLE_ONLY_TESTS)
        continue()
    endif()
    add_executable(${test_name} ${test_file})
    target_link_libraries(${test_name} ${PLATFORM_LIBS} arranger-engine Threads::Threads)
    target_compile_definitions(${test_name} PRIVATE
        REALTIME_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/fixtures/realtime")
    add_test(NAME ${test_name} COMMAND ${test_name})
endforeach()

# ── Gate 14 headless app-shell tests (session/control/ui/midi) ────────
file(GLOB SHELL_TEST_SRC tests/integration/*.cpp tests/ui/*.cpp tests/midi/*.cpp tests/performance/*.cpp)
foreach(test_file ${SHELL_TEST_SRC})
    get_filename_component(test_name ${test_file} NAME_WE)
    if(NOT APPLE AND test_name IN_LIST APPLE_ONLY_TESTS)
        continue()
    endif()
    add_executable(${test_name} ${test_file})
    target_link_libraries(${test_name} ${PLATFORM_LIBS} arranger-engine Threads::Threads)
    add_test(NAME ${test_name} COMMAND ${test_name})
endforeach()
if(TARGET test_ccr_reference_translator)
    target_link_libraries(test_ccr_reference_translator style-edit panative-ccr-stg-bridge exporter-korg importer-sff1)
    target_compile_definitions(test_ccr_reference_translator PRIVATE REPO_DIR="${CMAKE_SOURCE_DIR}")
    if(APPLE)
        target_link_libraries(test_ccr_reference_translator ${AUDIOTOOLBOX} ${AUDIOUNIT} ${COREAUDIO})
    endif()
endif()
target_sources(test_nf_canonical PRIVATE src/media/panative/canonical_style.cpp)
target_link_libraries(test_nf_canonical exporter-korg)
target_sources(test_nf_native_stg PRIVATE src/media/panative/canonical_style.cpp src/media/panative/stg_template_audit.cpp src/media/panative/stg_native_writer.cpp src/media/panative/stg_validator.cpp)
target_link_libraries(test_nf_native_stg exporter-korg)
target_sources(test_nf_resource_resolver PRIVATE src/media/panative/canonical_style.cpp src/media/panative/stg_template_audit.cpp src/media/panative/stg_native_writer.cpp src/media/panative/stg_validator.cpp src/media/panative/stg_resource_resolver.cpp)
target_link_libraries(test_nf_resource_resolver exporter-korg)
add_library(panative-ccr-stg-bridge STATIC
    src/media/panative/canonical_style.cpp
    src/media/panative/stg_template_audit.cpp
    src/media/panative/stg_native_writer.cpp
    src/media/panative/stg_validator.cpp
    src/media/panative/stg_resource_resolver.cpp
    src/media/panative/ccr_canonical_stg_bridge.cpp)
target_include_directories(panative-ccr-stg-bridge PUBLIC src)
target_link_libraries(panative-ccr-stg-bridge PUBLIC exporter-korg)
set_source_files_properties(
    src/media/panative/stg_template_audit.cpp
    src/media/panative/stg_native_writer.cpp
    src/media/panative/stg_validator.cpp
    src/media/panative/ccr_canonical_stg_bridge.cpp
    PROPERTIES
    COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall;-Wextra;-Wpedantic;-Wsign-compare;-Werror>")
if(TARGET test_nf12a_template_hardening)
    target_link_libraries(test_nf12a_template_hardening panative-ccr-stg-bridge importer-sff1 arranger-engine Threads::Threads)
    target_compile_options(test_nf12a_template_hardening PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic -Wsign-compare -Werror>
        $<$<CXX_COMPILER_ID:GNU>:-Wno-free-nonheap-object>)
    target_compile_definitions(test_nf12a_template_hardening PRIVATE
        REPO_DIR="${CMAKE_SOURCE_DIR}"
        CONVERT_BIN="$<TARGET_FILE:aiarranger-convert>")
    add_dependencies(test_nf12a_template_hardening aiarranger-convert)
endif()
if(TARGET test_ccr_canonical_stg_bridge)
    target_link_libraries(test_ccr_canonical_stg_bridge panative-ccr-stg-bridge importer-sff1)
    target_compile_options(test_ccr_canonical_stg_bridge PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic -Werror>
        $<$<CXX_COMPILER_ID:GNU>:-Wno-free-nonheap-object>)
    target_compile_definitions(test_ccr_canonical_stg_bridge PRIVATE REPO_DIR="${CMAKE_SOURCE_DIR}")
endif()
add_library(panative-stg-diff STATIC
    src/media/panative/stg_differential_analyzer.cpp)
target_include_directories(panative-stg-diff PUBLIC src)
target_link_libraries(panative-stg-diff PUBLIC panative-ccr-stg-bridge)
target_compile_options(panative-stg-diff PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic -Wsign-compare -Werror>
    $<$<CXX_COMPILER_ID:GNU>:-Wno-free-nonheap-object>)
if(TARGET test_nf12a_stg_diff)
    target_link_libraries(test_nf12a_stg_diff panative-stg-diff Threads::Threads)
    target_compile_options(test_nf12a_stg_diff PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic -Wsign-compare -Werror>
        $<$<CXX_COMPILER_ID:GNU>:-Wno-free-nonheap-object>)
    target_compile_definitions(test_nf12a_stg_diff PRIVATE
        STG_DIFF_BIN="$<TARGET_FILE:aiarranger-stg-diff>")
    add_dependencies(test_nf12a_stg_diff aiarranger-stg-diff)
endif()
if(TARGET test_nf09_nf10_native_export)
    target_link_libraries(test_nf09_nf10_native_export panative-ccr-stg-bridge importer-sff1 arranger-engine Threads::Threads)
    target_compile_options(test_nf09_nf10_native_export PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic -Werror>
        $<$<CXX_COMPILER_ID:GNU>:-Wno-free-nonheap-object>)
    target_compile_definitions(test_nf09_nf10_native_export PRIVATE
        REPO_DIR="${CMAKE_SOURCE_DIR}"
        CONVERT_BIN="$<TARGET_FILE:aiarranger-convert>")
    add_dependencies(test_nf09_nf10_native_export aiarranger-convert)
endif()
if(TARGET test_native_kst_resource_graph_integration)
    # GCC 15 libstdc++ emits a known false-positive -Wfree-nonheap-object when inlining
    # std::vector<Edge> destructors from resource_graph.h under -O2 (GCC PR 104336 / 114329).
    target_compile_options(test_native_kst_resource_graph_integration PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic -Werror>
        $<$<CXX_COMPILER_ID:GNU>:-Wno-free-nonheap-object>)
endif()
if(TARGET test_native_kst_closure_manifest)
    target_compile_options(test_native_kst_closure_manifest PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic -Werror>
        $<$<CXX_COMPILER_ID:GNU>:-Wno-free-nonheap-object>)
endif()
if(TARGET test_selective_conflicts)
    target_compile_options(test_selective_conflicts PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic -Werror>
        $<$<CXX_COMPILER_ID:GNU>:-Wno-free-nonheap-object>)
endif()
if(TARGET test_selective_collector)
    target_compile_options(test_selective_collector PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic -Werror>
        $<$<CXX_COMPILER_ID:GNU>:-Wno-free-nonheap-object>)
endif()
if(TARGET test_smf_remap)
    target_compile_options(test_smf_remap PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic -Werror>
        $<$<CXX_COMPILER_ID:GNU>:-Wno-free-nonheap-object>)
endif()
if(TARGET test_selective_plan_cli)
    target_compile_options(test_selective_plan_cli PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic -Werror>
        $<$<CXX_COMPILER_ID:GNU>:-Wno-free-nonheap-object>)
    target_compile_definitions(test_selective_plan_cli PRIVATE
        RESOURCES_BIN="$<TARGET_FILE:aiarranger-resources>")
    add_dependencies(test_selective_plan_cli aiarranger-resources)
endif()
if(TARGET test_selective_sub_kst)
    target_compile_options(test_selective_sub_kst PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic -Werror>
        $<$<CXX_COMPILER_ID:GNU>:-Wno-free-nonheap-object>)
    target_compile_definitions(test_selective_sub_kst PRIVATE
        RESOURCES_BIN="$<TARGET_FILE:aiarranger-resources>")
    add_dependencies(test_selective_sub_kst aiarranger-resources)
endif()
if(TARGET test_userdk_reader)
    target_compile_options(test_userdk_reader PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic -Werror>
        $<$<CXX_COMPILER_ID:GNU>:-Wno-free-nonheap-object>)
endif()
if(TARGET test_drumkit_profile)
    target_compile_options(test_drumkit_profile PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic -Werror>
        $<$<CXX_COMPILER_ID:GNU>:-Wno-free-nonheap-object>)
endif()

# ── Korg exporter tests (format, mapper, Genos corpus conversion) ─────
file(GLOB EXPORTER_TEST_SRC tests/exporters/*.cpp)
foreach(test_file ${EXPORTER_TEST_SRC})
    get_filename_component(test_name ${test_file} NAME_WE)
    add_executable(${test_name} ${test_file})
    target_link_libraries(${test_name} panative-ccr-stg-bridge exporter-korg importer-sff1 arranger-engine Threads::Threads)
    target_compile_definitions(${test_name} PRIVATE
        CORPUS_DIR="${AIARR_GENOS_CORPUS_DIR}"
        REPO_DIR="${CMAKE_SOURCE_DIR}"
        CONVERT_BIN="$<TARGET_FILE:aiarranger-convert>"
        SMF_VALIDATE_BIN="$<TARGET_FILE:aiarranger-smf-validate>")
    add_dependencies(${test_name} aiarranger-convert aiarranger-smf-validate)   # the CLI tests run them
    aiarr_add_test(${test_name})
endforeach()
if(TARGET test_style_correction_proposer)
    target_compile_options(test_style_correction_proposer PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic -Wsign-compare -Wmisleading-indentation -Werror>
        $<$<CXX_COMPILER_ID:GNU>:-Wno-free-nonheap-object>)
endif()

# ── Style Studio editing core tests (synthetic styles built in-test) ──
file(GLOB STYLE_EDIT_TEST_SRC tests/style_edit/*.cpp)
foreach(test_file ${STYLE_EDIT_TEST_SRC})
    get_filename_component(test_name ${test_file} NAME_WE)
    add_executable(${test_name} ${test_file})
    target_link_libraries(${test_name} style-edit importer-sff1 Threads::Threads)   # importer-sff1: the studio model opens .sty
    target_compile_definitions(${test_name} PRIVATE STYLE_BIN="$<TARGET_FILE:aiarranger-style>" REPO_DIR="${CMAKE_SOURCE_DIR}")
    add_dependencies(${test_name} aiarranger-style)   # the CLI test runs it
    add_test(NAME ${test_name} COMMAND ${test_name})
endforeach()
if(TARGET test_selective_import_kit)
    target_compile_options(test_selective_import_kit PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic -Werror>
        $<$<CXX_COMPILER_ID:GNU>:-Wno-free-nonheap-object>)
endif()
if(TARGET test_style_quality_bench)
    target_compile_options(test_style_quality_bench PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic -Werror>
        $<$<CXX_COMPILER_ID:GNU>:-Wno-free-nonheap-object>)
    target_compile_definitions(test_style_quality_bench PRIVATE
        BENCH_BIN="$<TARGET_FILE:aiarranger-style-bench>")
    add_dependencies(test_style_quality_bench aiarranger-style-bench)
endif()
# SET -> KST phase 1 private oracle: a local copy of an owner SET vs the Pa5X's own conversion of it
# (AIARR_SET_ORACLE_SET / AIARR_SET_ORACLE_KST); counts only, Skipped (77) without them.
add_test(NAME test_set_to_kst_oracle COMMAND test_set_to_kst --oracle)
set_tests_properties(test_set_to_kst_oracle PROPERTIES SKIP_RETURN_CODE 77 LABELS private-corpus)

# ── Gate 3 latency trace harness tests ────────────────────────────────
# The MPSC ring is a generic container and is exercised in BOTH build modes;
# tracer/collector assertions are guarded by AIARR_TRACE_ENABLED inside the test
# so the suite passes whether the harness is compiled in or out.
file(GLOB TRACE_TEST_SRC tests/trace/*.cpp)
foreach(test_file ${TRACE_TEST_SRC})
    get_filename_component(test_name ${test_file} NAME_WE)
    add_executable(${test_name} ${test_file})
    target_link_libraries(${test_name} arranger-engine Threads::Threads)
    add_test(NAME ${test_name} COMMAND ${test_name})
endforeach()

# ── Gate 4 engine/product contract tests ──────────────────────────────
# The contract layer (engine_contract.h, engine_lifecycle, facade queries) is
# portable. These tests link the core ONLY (arranger-engine + Threads, NO
# platform-apple / NO Apple framework) — a link-time assertion of the platform
# boundary: if any contract code reached for CoreMIDI/CoreAudio, these would fail
# to link. Keep this list free of platform-apple.
file(GLOB CONTRACT_TEST_SRC tests/session/*.cpp)
foreach(test_file ${CONTRACT_TEST_SRC})
    get_filename_component(test_name ${test_file} NAME_WE)
    add_executable(${test_name} ${test_file})
    target_link_libraries(${test_name} arranger-engine Threads::Threads)
    add_test(NAME ${test_name} COMMAND ${test_name})
endforeach()

# ── Gate 4 C ABI product bridge (opaque handle) ───────────────────────
# The single surface the Gate 5 product host (iPad SwiftUI) links against. Pure C
# API over the portable facade; links the core ONLY (NO platform-apple / NO Apple
# framework), so the bridge is provably platform-neutral. Public include dir holds
# the C header a Swift module map will import.
add_library(arranger-bridge STATIC src/bridge/aiarranger_bridge.cpp)
target_include_directories(arranger-bridge PUBLIC include src)
target_link_libraries(arranger-bridge PUBLIC arranger-engine Threads::Threads)

file(GLOB BRIDGE_TEST_SRC tests/bridge/*.cpp)
foreach(test_file ${BRIDGE_TEST_SRC})
    get_filename_component(test_name ${test_file} NAME_WE)
    add_executable(${test_name} ${test_file})
    target_link_libraries(${test_name} arranger-bridge arranger-engine Threads::Threads)
    add_test(NAME ${test_name} COMMAND ${test_name})
endforeach()

# Pure-C consumer: compiles the public header as strict C11 and links through the
# C ABI only — machine-checks that nothing C++ leaks across the bridge. The C++
# runtime comes from the static bridge, so the final link uses the C++ driver.
add_executable(test_bridge_c_consumer tests/bridge/test_bridge_c_consumer.c)
set_target_properties(test_bridge_c_consumer PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF LINKER_LANGUAGE CXX)
target_compile_options(test_bridge_c_consumer PRIVATE
    $<$<C_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -pedantic -Werror>)
target_link_libraries(test_bridge_c_consumer arranger-bridge arranger-engine Threads::Threads)
add_test(NAME test_bridge_c_consumer COMMAND test_bridge_c_consumer)

# KST test-dataset input samples (docs/research/KST_TEST_DATASET_SPEC.md): generator self-test.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    add_test(NAME test_kst_copy
             COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/tools/kst_copy.py --self-test)
    # The app's backup and kst_copy.py share one manifest format: each verifies the other's copy.
    add_test(NAME test_kst_backup_manifest_interop
             COMMAND sh -c "T=$(mktemp -d) && mkdir -p \"$T/src/STYLE\" \"$T/src/PCM/empty\" && printf x > \"$T/src/STYLE/A B.STY\" && head -c 300000 /dev/urandom > \"$T/src/SOUND.PCG\" && $<TARGET_FILE:kst-backup> \"$T/src\" \"$T/app\" && ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/tools/kst_copy.py --verify \"$T/app\" && ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/tools/kst_copy.py \"$T/src\" \"$T/py\" && $<TARGET_FILE:kst-backup> --verify \"$T/py\"; rc=$?; rm -rf \"$T\"; exit $rc")
    add_test(NAME test_make_kst_test_samples
             COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/tools/make_kst_test_samples.py --self-test)
    add_test(NAME test_make_synthetic_kst_library
             COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/tools/make_synthetic_kst_library.py --self-test)
    # E8: the generator follows the observed layout, so `validate` reports only its placeholder bytes (R-10, exit 3)
    add_test(NAME test_validate_cli
             COMMAND sh ${CMAKE_SOURCE_DIR}/tests/tools/test_validate_cli.sh ${CMAKE_BINARY_DIR} ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR})
    add_test(NAME test_validate_sound_package
             COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/tools/validate_sound_package.py --self-test)
    # Rule-based Style generator (Korg SMF with markers): own checks, then the KSV-001..020 validator on 9 Styles.
    add_test(NAME test_style_gen
             COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/tools/aiarranger_style_gen.py --self-test)
    add_test(NAME test_style_gen_korg_validate
             COMMAND sh -c "T=$(mktemp -d); rc=0; for g in bolero slow_rock rumba; do for s in 1 2 3; do ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/tools/aiarranger_style_gen.py --genre $g --seed $s --out \"$T/$g$s.mid\" > /dev/null && $<TARGET_FILE:aiarranger-smf-validate> \"$T/$g$s.mid\" --json \"$T/v.json\" || rc=1; done; done; rm -rf \"$T\"; exit $rc")
endif()

# The Apple-only tests talk to the system CoreMIDI server. Under a full
# parallel ctest run, client creation occasionally fails (MIDIClientCreate
# OSStatus -304) and keeps failing in that process for over a second, while the
# same tests pass every time run alone (Issue #21: 30/30 and 50/50 serial).
# Run them serially so they never compete with the rest of the suite.
if(APPLE)
    set_tests_properties(${APPLE_ONLY_TESTS} PROPERTIES RUN_SERIAL TRUE)
    # Re-init test: exit 77 = first CoreMIDI client creation failed (environment,
    # #21) -> reported as Skipped; first init itself is covered by the other tests.
    set_tests_properties(test_coremidi_reinit PROPERTIES SKIP_RETURN_CODE 77)
endif()

# ── Gate 3 latency report tool (Python, stdlib only) ──────────────────
# Synthetic-data unit test for tools/latency_report; registered so CTest/CI run
# it alongside the C++ suites instead of it being a manual-only check.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME test_latency_report_py
             COMMAND Python3::Interpreter test_latency_report.py
             WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/tools/latency_report)
endif()

# ── SFF1 parser CLI tool ──────────────────────────────────────────────
add_executable(sff1-parser tools/sff1_parser_cli.cpp)
target_link_libraries(sff1-parser importer-sff1 arranger-engine)

# ── Genos -> Pa5X converter CLI ───────────────────────────────────────
add_executable(aiarranger-convert tools/aiarranger_convert.cpp)
target_link_libraries(aiarranger-convert panative-ccr-stg-bridge exporter-korg importer-sff1 arranger-engine)

# ── NF-12A controlled Pa5X .stg differential analyzer CLI ─────────────
add_executable(aiarranger-stg-diff tools/aiarranger_stg_diff.cpp)
target_link_libraries(aiarranger-stg-diff PRIVATE panative-stg-diff)
target_compile_options(aiarranger-stg-diff PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic -Wsign-compare -Werror>
    $<$<CXX_COMPILER_ID:GNU>:-Wno-free-nonheap-object>)

# ── Independent Pa5X SMF validator CLI (P7-M8, KSV-001..020) ─────────
add_executable(aiarranger-smf-validate tools/pa5x_smf_validate.cpp)
target_include_directories(aiarranger-smf-validate PRIVATE src)

# ── Offline Style Quality Benchmark CLI (Track B Q1) ──────────────────
add_executable(aiarranger-style-bench tools/aiarranger_style_bench.cpp)
target_link_libraries(aiarranger-style-bench exporter-korg importer-sff1 arranger-engine)
target_compile_options(aiarranger-style-bench PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic -Werror>
    $<$<CXX_COMPILER_ID:GNU>:-Wno-free-nonheap-object>)

# ── Style Studio CLI: inspect / edit / export-smf ──────────────────────
add_executable(aiarranger-style tools/aiarranger_style.cpp)
target_link_libraries(aiarranger-style style-edit)

# ── KST inventory CLI (P1.9, read-only report) ─────────────────────────
add_executable(kst-inventory tools/kst_inventory.cpp)
target_include_directories(kst-inventory PRIVATE src)
add_executable(kst-diff tools/kst_diff.cpp)   # read-only folder comparison (P2)
target_include_directories(kst-diff PRIVATE src)
add_executable(kst-merge-plan tools/kst_merge_plan.cpp)   # read-only load/merge prediction (P2)
target_include_directories(kst-merge-plan PRIVATE src)
add_executable(kst-backup tools/kst_backup.cpp)   # verified backup copy into a new folder (K1)
target_include_directories(kst-backup PRIVATE src)
add_test(NAME test_kst_cli_exit COMMAND sh ${CMAKE_SOURCE_DIR}/tests/tools/test_kst_cli_exit.sh ${CMAKE_BINARY_DIR})
add_executable(sf2-check tools/sf2_check.cpp)   # P3.5, read-only
target_include_directories(sf2-check PRIVATE src)
add_executable(aiarranger-resources tools/aiarranger_resources.cpp)   # resource graph + memory budget, read-only
target_include_directories(aiarranger-resources PRIVATE src)
target_link_libraries(aiarranger-resources style-edit importer-sff1)   # kst-native from-set runs the SET -> KST export job
add_executable(aiarranger-sound tools/aiarranger_sound.cpp)   # Sound conversion S4, writes only to a new folder
target_include_directories(aiarranger-sound PRIVATE src)
add_test(NAME test_kmp_cli   # EXPERIMENTAL KMP/KSF writer: demo -> KMP folder -> back through the kronos route; drums refused
         COMMAND sh -c "rm -rf kmp-demo kmp-back && $<TARGET_FILE:aiarranger-sound> kmp --source demo --out kmp-demo | grep -q 'EXPERIMENTAL. Verification level L1' && $<TARGET_FILE:aiarranger-sound> kronos --in kmp-demo --name 'AIA Demo Organ' --layers 'AIA Organ Soft,AIA Organ Bright' --splits 90 --out kmp-back >/dev/null && ! $<TARGET_FILE:aiarranger-sound> kmp --source drums --out kmp-drums 2>/dev/null && test ! -e kmp-drums"
         WORKING_DIRECTORY ${CMAKE_BINARY_DIR})
add_test(NAME test_sound_cli_volumes COMMAND sh ${CMAKE_SOURCE_DIR}/tests/tools/test_sound_cli_volumes.sh ${CMAKE_BINARY_DIR})   # mounted volumes refused by every writer
add_executable(aiarranger-kit tools/aiarranger_kit.cpp)   # Pa5X Import Kit E9: documented imports into a new folder
target_link_libraries(aiarranger-kit style-edit importer-sff1)
add_test(NAME test_kit_cli COMMAND sh ${CMAKE_SOURCE_DIR}/tests/tools/test_kit_cli.sh ${CMAKE_BINARY_DIR} ${CMAKE_SOURCE_DIR})
add_executable(aiarranger-samplelab tools/aiarranger_samplelab.cpp)   # Sample Lab E4, offline; writes only to a new folder
target_include_directories(aiarranger-samplelab PRIVATE src)
add_test(NAME test_samplelab_cli COMMAND sh ${CMAKE_SOURCE_DIR}/tests/tools/test_samplelab_cli.sh ${CMAKE_BINARY_DIR})
if(Python3_Interpreter_FOUND)   # independent Python check of the demo Drum Kit package (docs/research/TXPERF_DRUMKIT_NOTES.md)
    add_test(NAME test_drumkit_package_independent
             COMMAND sh -c "rm -rf drumkit-pkg && $<TARGET_FILE:aiarranger-sound> drums --out drumkit-pkg >/dev/null && ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/tools/validate_drumkit_package.py drumkit-pkg"
             WORKING_DIRECTORY ${CMAKE_BINARY_DIR})
    add_test(NAME test_validate_drumkit_negative   # every mutation of a valid package must FAIL
             COMMAND sh -c "rm -rf drumkit-neg && $<TARGET_FILE:aiarranger-sound> drums --out drumkit-neg >/dev/null && ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/tests/tools/test_validate_drumkit.py drumkit-neg"
             WORKING_DIRECTORY ${CMAKE_BINARY_DIR})
    add_test(NAME test_resources_cli COMMAND sh ${CMAKE_SOURCE_DIR}/tests/tools/test_resources_cli.sh ${CMAKE_BINARY_DIR} ${Python3_EXECUTABLE})
endif()

# ── Korg playback CLI (Gate 9 manual Musical Review driver) ───────────
if(APPLE)
    add_executable(korg-playback tools/korg_playback_cli.cpp)
    target_link_libraries(korg-playback platform-apple arranger-engine Threads::Threads)
endif()

# ── KORG validation harness (Gate 11) ─────────────────────────────────
# Pre-hardware, CI-safe measurement tooling. Its CTest targets aggregate into
# the top-level test run (scripts/run_tests.sh + CI).
add_subdirectory(tools/korg_validation)

# ── AIMT-M1 offline zero-ML DSP analyzer (Zone B; default OFF) ─────────
# Nothing here is reachable from a default build. aimt-dsp has no dependencies, and no
# Zone A target may depend on it (checked below at configure time and by AIMT_ZONE_A_PURITY).
option(AIARR_ENABLE_AIMT "Build offline AIMT (Acoustic Intelligence & Music Transcription) libraries and CLI tools" OFF)
if(AIARR_ENABLE_AIMT)
    add_library(aimt-dsp STATIC src/aimt/dsp/wav_reader.cpp src/aimt/dsp/audio_analyzer.cpp src/aimt/dsp/report_json.cpp src/aimt/dsp/beat_tracker.cpp src/aimt/dsp/percussion_decomposer.cpp)
    target_include_directories(aimt-dsp PUBLIC src/aimt)
    target_compile_options(aimt-dsp PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic -Wsign-compare -Wmisleading-indentation -Werror>)
    # GCC 15 diagnoses the analyzer's bounded middle-envelope slice after vector inlining.
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 15
       AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 16)
        set_property(SOURCE src/aimt/dsp/audio_analyzer.cpp APPEND PROPERTY COMPILE_OPTIONS -Wno-free-nonheap-object)
    endif()
    # AIMT-M2 ingest seam: one-way dependency aimt-ingest -> exporter-korg (never the reverse).
    add_library(aimt-ingest STATIC src/aimt/ingest/transcription_parser.cpp src/aimt/ingest/style_ingester.cpp
        src/aimt/ingest/reliability_calibrator.cpp src/aimt/ingest/groove_extractor.cpp)
    target_include_directories(aimt-ingest PUBLIC src/aimt)
    target_link_libraries(aimt-ingest PUBLIC exporter-korg)
    target_compile_options(aimt-ingest PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic -Werror>)
    add_executable(aimt-ingest-cli tools/aimt_ingest.cpp)
    set_target_properties(aimt-ingest-cli PROPERTIES OUTPUT_NAME aimt-ingest)
    target_link_libraries(aimt-ingest-cli PRIVATE aimt-ingest aimt-dsp)
    add_executable(aimt-audio-to-stg tools/aimt_audio_to_stg.cpp)
    target_link_libraries(aimt-audio-to-stg PRIVATE aimt-dsp aimt-ingest panative-ccr-stg-bridge)
    add_executable(test_aimt_audio_to_stg tests/aimt/test_aimt_audio_to_stg.cpp)
    target_link_libraries(test_aimt_audio_to_stg PRIVATE aimt-dsp panative-ccr-stg-bridge)
    add_dependencies(test_aimt_audio_to_stg aimt-audio-to-stg)
    add_executable(test_aimt_m2 tests/aimt/test_aimt_m2.cpp)
    target_link_libraries(test_aimt_m2 PRIVATE aimt-ingest aimt-dsp)
    add_executable(test_aimt_m4 tests/aimt/test_aimt_m4.cpp)
    target_link_libraries(test_aimt_m4 PRIVATE aimt-ingest)
    add_executable(aimt-analyze tools/aimt_analyze.cpp)
    target_link_libraries(aimt-analyze PRIVATE aimt-dsp)
    add_executable(test_aimt_dsp tests/aimt/test_aimt_dsp.cpp)
    target_link_libraries(test_aimt_dsp PRIVATE aimt-dsp)
    add_executable(test_aimt_percussion_decomposer tests/aimt/test_aimt_percussion_decomposer.cpp)
    target_link_libraries(test_aimt_percussion_decomposer PRIVATE aimt-dsp aimt-ingest)
    add_executable(aimt_odr_check tests/aimt/odr_tu1.cpp tests/aimt/odr_tu2.cpp)
    target_link_libraries(aimt_odr_check PRIVATE aimt-dsp aimt-ingest)
    foreach(t test_aimt_dsp test_aimt_percussion_decomposer aimt-analyze aimt_odr_check test_aimt_m2 test_aimt_m4 aimt-ingest-cli
              aimt-audio-to-stg test_aimt_audio_to_stg)
        target_compile_options(${t} PRIVATE
            $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic -Wsign-compare -Wmisleading-indentation -Werror>)
    endforeach()
    add_test(NAME test_aimt_dsp COMMAND test_aimt_dsp $<TARGET_FILE:aimt-analyze>)
    add_test(NAME test_aimt_percussion_decomposer COMMAND test_aimt_percussion_decomposer)
    add_test(NAME test_aimt_m2 COMMAND test_aimt_m2 $<TARGET_FILE:aimt-ingest-cli>)
    add_test(NAME test_aimt_audio_to_stg COMMAND test_aimt_audio_to_stg $<TARGET_FILE:aimt-audio-to-stg>)
    add_test(NAME test_aimt_m4 COMMAND test_aimt_m4)
    add_test(NAME test_aimt_odr_two_tu COMMAND aimt_odr_check)
    add_test(NAME AIMT_ZONE_A_PURITY COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_SOURCE_DIR}
             -P ${CMAKE_SOURCE_DIR}/tests/aimt/zone_a_purity.cmake)

    foreach(probe none:pass link:fail include:fail source:fail scan:fail genex:fail genexop:fail incgenex:fail
                  panative_link:fail panative_include:fail panative_source:fail panative_scan:fail)
        string(REPLACE ":" ";" pr ${probe})
        list(GET pr 0 inj)
        list(GET pr 1 exp)
        add_test(NAME AIMT_ZONE_A_PURITY_probe_${inj} COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_SOURCE_DIR}
                 -DBIN=${CMAKE_BINARY_DIR}/aimt_purity_probe_${inj} -DINJECT=${inj} -DEXPECT=${exp}
                 -P ${CMAKE_SOURCE_DIR}/tests/aimt/run_purity_probe.cmake)
    endforeach()
endif()

# ── Gate 14 macOS app shell (JUCE) — CI-optional ──────────────────────
# The headless app-shell modules (src/session|control|ui|midi) are always built
# into arranger-engine and CI-tested above. The JUCE GUI app is built ONLY when
# BUILD_MACOS_APP=ON (default OFF) so CI stays fast and needs no JUCE fetch.
option(BUILD_MACOS_APP "Build the JUCE macOS app shell (Gate 14)" OFF)
if(BUILD_MACOS_APP AND NOT APPLE)
    message(FATAL_ERROR "BUILD_MACOS_APP=ON requires an Apple host")
endif()
if(BUILD_MACOS_APP)
    add_subdirectory(apps/macos)
endif()

# ── Hardware-transmission guard for every registered test ─────────────
# Software tests must never drive a real MIDI device (a regression run once sent
# notes to an attached Korg Pa5X). CoreMidiOut blocks every MIDISend when
# AIARR_MIDI_HW_TX=0. Each CTestTestfile includes this script, which sets the
# variable in the ctest process itself, so every test in every directory —
# including subdirectories and tests added later — inherits it. Verified by
# test_midi_hw_guard_env (tools/korg_validation). Intentional hardware tests run
# outside CTest.
# Applied to this directory and, recursively, to every subdirectory, so running
# ctest from a subdirectory's build tree is guarded too.
file(WRITE ${CMAKE_BINARY_DIR}/aiarr_midi_hw_guard.cmake "set(ENV{AIARR_MIDI_HW_TX} 0)\n")
function(aiarr_guard_midi_tests dir)
    set_property(DIRECTORY ${dir} APPEND PROPERTY TEST_INCLUDE_FILES ${CMAKE_BINARY_DIR}/aiarr_midi_hw_guard.cmake)
    get_property(subdirs DIRECTORY ${dir} PROPERTY SUBDIRECTORIES)
    foreach(sub ${subdirs})
        aiarr_guard_midi_tests(${sub})
    endforeach()
endfunction()
aiarr_guard_midi_tests(${CMAKE_CURRENT_SOURCE_DIR})

# ── Windows-only: real MSVC/NTFS execution of the CLI publish/probe primitives ──
# Compiles only the sources the header's publisher odr-uses (validateStgBytes) instead of linking arranger-engine,
# whose portable core uses GCC/Clang builtins and is not an MSVC target.
if(WIN32)
    add_executable(test_win32_name_alias
        tests/win32/test_win32_name_alias.cpp
        src/media/panative/canonical_style.cpp
        src/media/panative/stg_template_audit.cpp
        src/media/panative/stg_native_writer.cpp
        src/media/panative/stg_validator.cpp
        src/media/panative/stg_resource_resolver.cpp
        src/media/panative/ccr_canonical_stg_bridge.cpp
        src/exporters/korg/korg_style_smf.cpp
        src/exporters/korg/genos_to_korg.cpp
        src/exporters/korg/sound_map.cpp)
    target_include_directories(test_win32_name_alias PRIVATE src)
    target_compile_options(test_win32_name_alias PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8 /EHsc /permissive->)
    add_test(NAME test_win32_name_alias COMMAND test_win32_name_alias)
endif()

# ── AIMT_ZONE_A_PURITY (configure-time): final transitive graph of the Zone A targets ──
# Must stay at the very end so every target and property has been set.
if(AIARR_ENABLE_AIMT)
    include(${CMAKE_SOURCE_DIR}/tests/aimt/zone_a_purity_graph.cmake)
    get_property(_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    list(FILTER _targets INCLUDE REGEX "^panative")
    aimt_zone_a_violations(_aimt_zone_bad arranger-engine exporter-korg importer-sff1 style-edit ${_targets})
    if(_aimt_zone_bad)
        message(FATAL_ERROR "AIMT_ZONE_A_PURITY: ${_aimt_zone_bad}")
    endif()
    get_target_property(_aimt_deps aimt-dsp LINK_LIBRARIES)
    if(_aimt_deps)
        message(FATAL_ERROR "AIMT_ZONE_A_PURITY: aimt-dsp must have no link dependencies: ${_aimt_deps}")
    endif()
endif()
