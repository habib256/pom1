# Smoke tests for POM1. Enabled by default on native builds; skipped for
# Emscripten (ctest runs the executable on the host, not in the browser).

# assert() must stay LIVE in every test. The top-level Release build compiles
# with -DNDEBUG (CMAKE_CXX_FLAGS_RELEASE), which silently turned every
# <cassert>-based pin in this directory into a no-op — the binaries ran and
# "passed" while checking nothing (discovered juillet 2026 via the convert
# smoke tests). Directory-level compile options are emitted AFTER the
# per-config flags on the compiler command line, so the undef wins for the
# test translation units only; the emulator itself keeps its NDEBUG Release
# build. (Tests using custom must()/mustBeTrue() helpers were never affected.)
if(MSVC)
    add_compile_options(/UNDEBUG)
else()
    add_compile_options(-UNDEBUG)
endif()

# Same warning flags as the emulator (set in the top-level CMakeLists). Nothing
# vendored is compiled in this directory, so unlike the main target these can be
# applied directory-wide rather than per source file.
add_compile_options(${POM1_WARNING_FLAGS})

# ...with one exception, and it is not "nothing vendored is compiled here" after
# all: AudioDevice.cpp #includes the vendored stb_vorbis.c textually, and that
# trips C4701. MSVC decides 4700+ warnings during code generation, so no pragma
# in the source can suppress them — see the twin block in the top-level
# CMakeLists.txt, repeated here because source properties are directory-scoped.
if(MSVC)
    set_source_files_properties(${CMAKE_SOURCE_DIR}/src/AudioDevice.cpp
                                PROPERTIES COMPILE_OPTIONS "/wd4701")
endif()

# Tests compiling AudioDevice.cpp (miniaudio, via POM1_TEST_CORE_SOURCES) need
# libdl + libpthread. The main app gets both transitively from the glfw target;
# tests don't link glfw. Modern glibc (>= 2.34) folds them into libc so the
# omission was invisible — bionic's glibc 2.27 (the AppImage release container,
# run 29919749167) links them as separate libraries. Directory-scoped so every
# test target defined below picks them up.
if(UNIX)
    find_package(Threads REQUIRED)
    link_libraries(Threads::Threads ${CMAKE_DL_LIBS})
endif()

# Portability macros, directory-scoped so pom1_test_devices and every test target below
# compiles POM1's sources under the SAME macro set as the app. Defined as an
# INTERFACE target in the top-level CMakeLists; see the long note there for why
# a per-target copy is not good enough (C2589 on RewindBuffer.cpp, 22 août
# 2026: the app built, three test binaries did not).
link_libraries(pom1_build_flags)

# Apple deprecated the whole OpenGL API in 10.14. The peripheral .cpp files
# transitively include it, so every test target needs the silencer — it used to
# be a four-line `if(APPLE)` block repeated verbatim 50 times below, once per
# target. Directory-scoped, it is stated once and a new test target cannot
# forget it. (The app's own copy stays per-target and conditional: there it is
# deliberately applied only on the legacy POM1_RENDERER=opengl macOS path.)
if(APPLE)
    add_compile_definitions(GL_SILENCE_DEPRECATION)
endif()

# -- Klaus Dormann 6502 functional test ---------------------------------------
# Downloads the pre-assembled test binary once at configure time, builds a
# minimal runner that links against POM1's M6502 + Memory + peripheral core,
# and registers it with ctest.

set(POM1_KLAUS_BIN "${CMAKE_CURRENT_BINARY_DIR}/klaus_6502_functional_test.bin"
    CACHE FILEPATH "Path to Klaus Dormann's 6502 functional-test binary")
get_filename_component(KLAUS_BIN "${POM1_KLAUS_BIN}" ABSOLUTE
                       BASE_DIR "${CMAKE_BINARY_DIR}")
set(KLAUS_URL "https://raw.githubusercontent.com/Klaus2m5/6502_65C02_functional_tests/master/bin_files/6502_functional_test.bin")
set(KLAUS_SHA256 "fa12bfc761e6f9057e4cc01a665a7b800ff01ae91f598af1e39a1201d01953fd")
set(KLAUS_AVAILABLE FALSE)
set(KLAUS_DOWNLOADED FALSE)

if(NOT EXISTS "${KLAUS_BIN}")
    message(STATUS "Downloading Klaus 6502 functional test binary (~64 KB)...")
    get_filename_component(KLAUS_BIN_DIR "${KLAUS_BIN}" DIRECTORY)
    file(MAKE_DIRECTORY "${KLAUS_BIN_DIR}")
    file(DOWNLOAD "${KLAUS_URL}" "${KLAUS_BIN}"
         TIMEOUT 30
         STATUS DOWNLOAD_STATUS)
    list(GET DOWNLOAD_STATUS 0 DOWNLOAD_CODE)
    if(NOT DOWNLOAD_CODE EQUAL 0)
        list(GET DOWNLOAD_STATUS 1 DOWNLOAD_MSG)
        message(WARNING "Klaus test binary download failed: ${DOWNLOAD_MSG} — "
                        "klaus_6502_functional will not be registered. "
                        "Provide it with -DPOM1_KLAUS_BIN=/path/to/6502_functional_test.bin")
        file(REMOVE "${KLAUS_BIN}")  # leave no truncated file behind
    else()
        set(KLAUS_DOWNLOADED TRUE)
    endif()
endif()

# Hash only a complete local file. CMake's EXPECTED_HASH makes a network error
# look like a checksum error and can abort configuration before the test can be
# disabled cleanly.
if(EXISTS "${KLAUS_BIN}")
    file(SHA256 "${KLAUS_BIN}" KLAUS_ACTUAL_SHA256)
    if(KLAUS_ACTUAL_SHA256 STREQUAL KLAUS_SHA256)
        set(KLAUS_AVAILABLE TRUE)
    else()
        message(WARNING
            "Klaus binary at ${KLAUS_BIN} has SHA-256 ${KLAUS_ACTUAL_SHA256}; "
            "expected ${KLAUS_SHA256}. klaus_6502_functional will not be registered.")
        if(KLAUS_DOWNLOADED)
            file(REMOVE "${KLAUS_BIN}")
        endif()
    endif()
endif()

# The test links a subset of POM1 — exactly what Memory's constructor pulls
# in. UI (Screen_ImGui, MainWindow_*, EmulationController) is deliberately
# left out: the Klaus test drives the CPU directly, no ImGui context needed.
#
# These files are compiled ONCE, into the `pom1_test_devices` OBJECT library
# below, and
# every test binary consumes the resulting objects. They used to be listed as
# plain sources in each add_executable, so each of the 50 test targets compiled
# all 24 of them from scratch: a full build ran 1435 compilations, 1300 of them
# for tests, and 1154 of those (93 %) were the same handful of files over and
# over — TMS9918.cpp alone was compiled 53 times, at -O3. Nothing about WHAT is
# compiled changes here; only how many times.
#
# The object library is deliberately declared in THIS directory so it inherits
# the -UNDEBUG above: these sources carry assert()s of their own, and compiling
# them once with NDEBUG live would silently disarm every one of them for the
# whole suite — the exact failure mode that -UNDEBUG exists to prevent.
#
# It cannot be shared with the main POM1 target for the same reason: the app is
# built with NDEBUG, the tests without, so the two really are different objects.
set(POM1_TEST_CORE_FILES
    ${CMAKE_SOURCE_DIR}/src/M6502.cpp
    ${CMAKE_SOURCE_DIR}/src/Memory.cpp
    ${CMAKE_SOURCE_DIR}/src/MemoryImageLoader.cpp
    ${CMAKE_SOURCE_DIR}/src/PcmFile.cpp
    ${CMAKE_SOURCE_DIR}/src/TapeExport.cpp
    ${CMAKE_SOURCE_DIR}/src/TapePulseDecoder.cpp
    ${CMAKE_SOURCE_DIR}/src/ResourceLocator.cpp
    ${CMAKE_SOURCE_DIR}/src/MemorySnapshot.cpp
    ${CMAKE_SOURCE_DIR}/src/CardTopology.cpp
    ${CMAKE_SOURCE_DIR}/src/MachineCoordinator.cpp
    ${CMAKE_SOURCE_DIR}/src/RomLoader.cpp
    ${CMAKE_SOURCE_DIR}/src/PeripheralBus.cpp
    ${CMAKE_SOURCE_DIR}/src/SnapshotIO.cpp
    ${CMAKE_SOURCE_DIR}/src/Logger.cpp
    ${CMAKE_SOURCE_DIR}/src/CassetteDevice.cpp
    ${CMAKE_SOURCE_DIR}/src/AudioDevice.cpp
    ${CMAKE_SOURCE_DIR}/src/TMS9918.cpp
    ${CMAKE_SOURCE_DIR}/src/SID.cpp
    ${CMAKE_SOURCE_DIR}/src/MicroSD.cpp
    ${CMAKE_SOURCE_DIR}/src/IECCard.cpp
    ${CMAKE_SOURCE_DIR}/src/Drive1541.cpp
    ${CMAKE_SOURCE_DIR}/src/D64Image.cpp
    ${CMAKE_SOURCE_DIR}/src/WiFiModem.cpp
    ${CMAKE_SOURCE_DIR}/src/TerminalCard.cpp
    ${CMAKE_SOURCE_DIR}/src/TelemetryPort.cpp
    ${CMAKE_SOURCE_DIR}/src/A1IO_RTC.cpp
    ${CMAKE_SOURCE_DIR}/src/CFFA1.cpp
    ${CMAKE_SOURCE_DIR}/src/JukeBox.cpp
    ${CMAKE_SOURCE_DIR}/src/CodeTank.cpp
    ${CMAKE_SOURCE_DIR}/src/PR40Printer.cpp
    ${CMAKE_SOURCE_DIR}/src/GT6144.cpp
    ${CMAKE_SOURCE_DIR}/src/Gen2VideoScanner.cpp
    ${CMAKE_SOURCE_DIR}/src/Apple1Terminal.cpp
)

add_library(pom1_test_devices OBJECT ${POM1_TEST_CORE_FILES})
# SID.cpp includes third_party/libresidfp/src/SID.h; the target exports that
# directory PUBLIC, so linking it here is how the object library gets the path.
# An OBJECT library takes the usage requirements without producing a link step.
target_link_libraries(pom1_test_devices PRIVATE pom1_devices)

# Every `add_executable(... ${POM1_TEST_CORE_SOURCES})` below is unchanged — the
# variable now expands to the compiled objects instead of the source paths.
set(POM1_TEST_CORE_SOURCES $<TARGET_OBJECTS:pom1_test_devices>)

# Common wiring for tests that exercise the shared device object set. Optional
# ARGS are appended after the executable and TIMEOUT defaults to 30 seconds.
function(pom1_add_smoke_test TARGET SOURCE TEST_NAME)
    cmake_parse_arguments(SMOKE "" "TIMEOUT" "ARGS" ${ARGN})
    if(NOT SMOKE_TIMEOUT)
        set(SMOKE_TIMEOUT 30)
    endif()
    add_executable(${TARGET} ${SOURCE} ${POM1_TEST_CORE_SOURCES})
    target_link_libraries(${TARGET} PRIVATE pom1_devices)
    add_test(NAME ${TEST_NAME} COMMAND ${TARGET} ${SMOKE_ARGS})
    set_tests_properties(${TEST_NAME} PROPERTIES TIMEOUT ${SMOKE_TIMEOUT})
endfunction()

# ── Test lanes: `emulator` and `devtools` ────────────────────────────────────
# `ctest -L emulator` is the emulator's release gate. It must be green on a
# machine with no cc65 toolchain, and — once TODO.md chantier 1 lands — on a
# tree configured with -DPOM1_DEVTOOLS=OFF. `ctest -L devtools` is the
# development environment's own lane: the editors, the DevBench/cc65 pipeline,
# the BASIC compilers and their 6502 runtime.
#
# The list below IS the lane assignment — data, reviewable line by line like
# kMachinePresets[]. The rule: a test is `devtools` when its SUBJECT is the
# tooling, i.e. it compiles a source from the devtools set that
# tools/check_architecture.py guards (src/{bench,hgrpaint,hgrsprite,tmspaint,
# tmssprite,sfxbeep,sidtrack}/, the Pom1*Host files, the BASIC compilers, the
# .dbg reader), or it drives the cc65 pipeline. Tests that merely RUN shipped
# software on the emulated machine stay in the emulator lane even when their
# name starts with bench_ — applesoft_gen2_smoke, bench_basic_inject_smoke,
# bench_logo_inject_smoke, codetank_claudio_gate, lib_micro_tests and the dev/
# assembly lints all assert emulator behaviour, not tooling behaviour.
#
# Anything NOT listed is labelled `emulator`, and that default is the safe
# direction: an unlabelled devtools test lands in the release gate and turns it
# red on a cc65-less machine, which is visible. Defaulting the other way would
# let a test drop out of the gate in silence.
set(POM1_DEVTOOLS_TESTS
    # BASIC compilers and tokenisers (src/Basic{Compiler,Tokeniser}*.cpp)
    basic_compiler_smoke
    basic_compiler_tokenize
    basic_native_bench
    basic_native_codegen
    basic_native_run
    basic_tokenise_integer
    basic_float_runtime               # dev/lib/basicrt, the native compiler's runtime
    bench_basic_native_smoke
    bench_basic_native_lores_smoke
    bench_basic_native_lores_tms_smoke
    bench_basic_tokenize_smoke
    bench_basic_tokenize_integer_smoke
    # DevBench: cc65 pipeline, source-level debugging, process plumbing
    bench_cc65_smoke
    bench_debug_protocol_smoke
    bench_debug_session_smoke
    dbgfile_smoke
    process_util_smoke
    size_report_smoke                 # tools/size_report.py + the archive link model
    # Graphics and audio editors (src/hgrpaint, hgrsprite, tmspaint, tmssprite,
    # sfxbeep, sidtrack)
    hgr_convert_smoke
    hgr_inflate_x2_smoke
    hgr_paint_plot_smoke
    hgr_sprite_blit_smoke
    sfx_asm_export_smoke
    sid_song_asm_export_smoke
    sprite_asm_export_smoke
    tms_convert_smoke
    tms_paint_plot_smoke
    tms_sprite_plot_smoke
)

add_executable(test_klaus_6502
    klaus_6502_functional_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_klaus_6502 PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    # GraphicsCard.h / Screen_ImGui.h are still reachable transitively via
    # Memory's peripheral unique_ptrs. Just headers — no ImGui symbols are
    # called from the test runner, so we don't link ImGui. (TMS9918.h no longer
    # needs this: its colour constants are plain uint32_t now, so the chip model
    # itself is ImGui-free.)
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_klaus_6502 PRIVATE libresidfp_static)

if(WIN32)
    target_link_libraries(test_klaus_6502 PRIVATE ws2_32)
endif()

if(KLAUS_AVAILABLE)
    add_test(NAME klaus_6502_functional
             COMMAND test_klaus_6502 "${KLAUS_BIN}")
    set_tests_properties(klaus_6502_functional PROPERTIES
        TIMEOUT 30 # wallclock cap; the CPU-bound inner loop usually completes in 2-4 s
    )
else()
    message(STATUS "Klaus functional test disabled (no verified binary available)")
endif()

# -- Tom Harte 65x02 cycle-exact oracle (Route B) -----------------------------
# Replays the committed Harte fixture (tests/cpu/harte_6502.bin, built once by
# tools/gen_harte_fixture.py from SingleStepTests/ProcessorTests) one instruction
# per case: seed CPU + RAM, step, compare final regs + RAM + cycle count. Same
# POM1 core as the Klaus runner.
pom1_add_smoke_test(test_cpu_harte cpu_harte_test.cpp cpu_harte_smoke
    TIMEOUT 60 ARGS "${CMAKE_SOURCE_DIR}/tests/cpu/harte_6502.bin")

# -- IRQ/NMI line-timing oracle (Route A) -------------------------------------
# Self-contained: pins the interrupt entry sequence (7-cycle cost, vectors,
# pushed-P B bit, NMI non-maskable + edge-cleared, RTI) that Harte's opcode
# cases can't reach. Same POM1 core as the Klaus/Harte runners.
pom1_add_smoke_test(test_cpu_interrupt cpu_interrupt_test.cpp
    cpu_interrupt_smoke)

# -- Undocumented-opcode PC-length oracle -------------------------------------
# Pins the PC advance of all 105 illegal opcodes (Harte covers only the 151
# documented ones) so a multi-byte undocumented opcode can never silently
# regress to the 1-byte fallback that once desynced the stream.
pom1_add_smoke_test(test_cpu_pc_length cpu_pc_length_test.cpp
    cpu_pc_length_smoke)

# -- Undocumented-opcode cycle oracle -----------------------------------------
pom1_add_smoke_test(test_cpu_illegal_cycles cpu_illegal_cycles_test.cpp
    cpu_illegal_cycles_smoke)

# Stable card identities + descriptor registry + compact CardSet semantics.
# Uses Memory::cardSlots() directly so no second descriptor table can drift.
pom1_add_smoke_test(test_card_registry card_registry_smoke_test.cpp
    card_registry_smoke)

pom1_add_smoke_test(test_card_topology card_topology_smoke_test.cpp
    card_topology_smoke)
target_sources(test_card_topology PRIVATE
    ${CMAKE_SOURCE_DIR}/src/MachinePresets.cpp)

# Real-time source registry: removeSource is the lifetime fence for a callback
# already pinned to the retired immutable list. Hardware output is disabled;
# the test drives mixSources from a synthetic callback thread.
pom1_add_smoke_test(test_audio_source_lifetime audio_source_lifetime_test.cpp
    audio_source_lifetime_smoke)

# -- PeripheralBus dispatch smoke test ----------------------------------------
# Self-contained: the bus has no dependency on Memory, peripherals, or
# libresidfp. The test registers a handful of fake handlers and asserts the
# dispatch invariants that Klaus can't reach (pageMask fast-path, priority
# ordering, enable/disable round-trip, sniffer pass-through semantics).
add_executable(test_peripheral_bus
    peripheral_bus_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/PeripheralBus.cpp
)
target_include_directories(test_peripheral_bus PRIVATE ${CMAKE_SOURCE_DIR}/src)

add_test(NAME peripheral_bus_smoke
         COMMAND test_peripheral_bus)
set_tests_properties(peripheral_bus_smoke PROPERTIES TIMEOUT 5)

# -- Symbol table + symbolic disassembly --------------------------------------
# Self-contained: SymbolTable + the disassembler have no Memory/ImGui/residfp
# dependency. Pins the built-in Apple-1 defaults, operand symbolisation, and
# the tolerant .sym/.lbl file parser.
add_executable(test_symbols
    symbols_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/Symbols.cpp
    ${CMAKE_SOURCE_DIR}/src/Disassembler6502.cpp
)
target_include_directories(test_symbols PRIVATE ${CMAKE_SOURCE_DIR}/src)

add_test(NAME symbols_smoke COMMAND test_symbols)
set_tests_properties(symbols_smoke PROPERTIES TIMEOUT 5)

# ── Development-environment tests (POM1_DEVTOOLS) ───────────────────────────
# Not declared at all in an emulator-only build: -DPOM1_DEVTOOLS=OFF leaves
# these sources out of POM1 itself, so building them here would defeat the
# point. `ctest -L emulator` is unaffected either way — the lanes and this
# guard partition the same set, from the two ends.
if(POM1_DEVTOOLS)
# -- HGR paint editor model ---------------------------------------------------
# Pure bit-plotting logic of the HGR Paint editor (column-parity snapping,
# per-byte shared high-bit palette behaviour, addressing). No GL/ImGui.
add_executable(test_hgr_paint_plot
    hgr_paint_plot_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/hgrpaint/HgrPaintModel.cpp
    ${CMAKE_SOURCE_DIR}/src/hgrpaint/HgrFont.cpp
    ${CMAKE_SOURCE_DIR}/src/GraphicsCard.cpp
    ${CMAKE_SOURCE_DIR}/src/Gen2VideoScanner.cpp
    ${CMAKE_SOURCE_DIR}/src/ResourceLocator.cpp
)
target_include_directories(test_hgr_paint_plot PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/src/hgrpaint)

add_test(NAME hgr_paint_plot_smoke
         COMMAND test_hgr_paint_plot)
set_tests_properties(hgr_paint_plot_smoke PROPERTIES TIMEOUT 5)

# -- HGR image converter (ii-pix-style: CAM16-UCS + NTSC analysis-by-synthesis) --
# Pins CAM16-UCS, the NTSC decode == GraphicsCard, and Floyd-Steinberg tone
# conservation. No GL/ImGui; image decoding (stb) is excluded so it stays pure.
add_executable(test_hgr_convert
    hgr_convert_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/hgrpaint/Cam16.cpp
    ${CMAKE_SOURCE_DIR}/src/hgrpaint/HgrConvert.cpp
    ${CMAKE_SOURCE_DIR}/src/hgrpaint/HgrPaintModel.cpp
    ${CMAKE_SOURCE_DIR}/src/GraphicsCard.cpp
    ${CMAKE_SOURCE_DIR}/src/Gen2VideoScanner.cpp
    ${CMAKE_SOURCE_DIR}/src/ResourceLocator.cpp
)
target_include_directories(test_hgr_convert PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/src/hgrpaint)

add_test(NAME hgr_convert_smoke
         COMMAND test_hgr_convert)
set_tests_properties(hgr_convert_smoke PROPERTIES TIMEOUT 15)

# -- bench process helpers (toolchain discovery) ------------------------------
# Self-contained: executableDir() + whichExe(name, extraDirs) underpin the
# exe-relative / POM1_CC65_DIR cc65 probe a packaged DevBench relies on.
add_executable(test_process_util
    process_util_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/bench/ProcessUtil.cpp
)
target_include_directories(test_process_util PRIVATE ${CMAKE_SOURCE_DIR}/src/bench
                                                     ${CMAKE_SOURCE_DIR}/src)   # Utf8Path.h

add_test(NAME process_util_smoke COMMAND test_process_util)
set_tests_properties(process_util_smoke PROPERTIES TIMEOUT 5)

# -- ld65 --dbgfile parser (DevBench source-level debugging) ------------------
# Self-contained: pom1::parseDbgFile is pure strings-in/structs-out. Pins the
# address<->line maps, comment-line snap-forward, label harvest and refusal
# paths on a hand-written miniature; bench_cc65_smoke (POSIX, cc65-gated)
# re-pins the same parser against REAL ca65 -g / ld65 --dbgfile output.
add_executable(test_dbgfile
    dbgfile_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/DbgFile.cpp
)
target_include_directories(test_dbgfile PRIVATE ${CMAKE_SOURCE_DIR}/src)

add_test(NAME dbgfile_smoke COMMAND test_dbgfile)
set_tests_properties(dbgfile_smoke PROPERTIES TIMEOUT 5)

# -- DevBench debugging state machine (toggle / ownership / rebuild) ----------
# BenchDebugSession is the logic extracted OUT of Pom1BenchHost so it can be
# tested at all — the host needs a live MainWindow, and this is where most of
# the source-level-debugging defects lived (each caught by reading only).
# Pins the arm/rebuild/re-arm loop, snapping, and the rule that the Debug
# window's own breakpoint is never claimed, cleared or resurrected.
add_executable(test_bench_debug_session
    bench_debug_session_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/BenchDebugSession.cpp
    ${CMAKE_SOURCE_DIR}/src/DbgFile.cpp
)
target_include_directories(test_bench_debug_session PRIVATE ${CMAKE_SOURCE_DIR}/src)

add_test(NAME bench_debug_session_smoke COMMAND test_bench_debug_session)
set_tests_properties(bench_debug_session_smoke PROPERTIES TIMEOUT 5)

# -- GEN2 release video scanner / floating bus --------------------------------
endif()  # POM1_DEVTOOLS

# Self-contained: Gen2VideoScanner has no dependency on Memory, peripherals, or
# libresidfp. Pins the MAME scanner_address oracle for known (cycle, mode)
# tuples — HGR page1/2 bases, mixed bottom-4-rows text fallback, the text
# H-blank phantom row — plus the floating-bus byte read against a stub 64 KB.
add_executable(test_gen2_floatingbus
    gen2_floatingbus_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/Gen2VideoScanner.cpp
)
target_include_directories(test_gen2_floatingbus PRIVATE ${CMAKE_SOURCE_DIR}/src)

add_test(NAME gen2_floatingbus_smoke
         COMMAND test_gen2_floatingbus)
set_tests_properties(gen2_floatingbus_smoke PROPERTIES TIMEOUT 5)

# -- GEN2 beam-accuracy Phase A: frame-atomic framebuffer latch ----------------
# Pins that the renderer sources the framebuffer from a copy FROZEN at the
# V-blank rollover, not the async dirty-page mirror -- so single-buffer XOR
# animation is flicker-free. Needs full Memory (the latch lives in advanceCycles).
add_executable(test_gen2_frame_latch
    gen2_frame_latch_smoke_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_gen2_frame_latch PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui)
target_link_libraries(test_gen2_frame_latch PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_gen2_frame_latch PRIVATE ws2_32)
endif()

add_test(NAME gen2_frame_latch_smoke
         COMMAND test_gen2_frame_latch)
set_tests_properties(gen2_frame_latch_smoke PROPERTIES TIMEOUT 10)

# -- GEN2 beam-accuracy Phase B: per-scanline beam-time latch ------------------
# Pins that each scanline is latched at its own beam-crossing cycle, so a
# mid-frame framebuffer change renders per-line-correct (real beam racing).
add_executable(test_gen2_beam_scanline
    gen2_beam_scanline_smoke_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_gen2_beam_scanline PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui)
target_link_libraries(test_gen2_beam_scanline PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_gen2_beam_scanline PRIVATE ws2_32)
endif()

add_test(NAME gen2_beam_scanline_smoke
         COMMAND test_gen2_beam_scanline)
set_tests_properties(gen2_beam_scanline_smoke PROPERTIES TIMEOUT 10)

# -- GEN2 release soft switches + HST0 MSB blank flag --------------------------
# Phase 2 pin: $C250-$C257 read-only semantics (read toggles + returns HST0
# in D7, writes blocked), Bernie's decode mask (mirrors across
# $C2/$C3/$C6/$C7xx where A4=1; $C4xx/$C5xx stay RAM), the verbatim
# hst0_state model (burst notch, HBL, VBL, 50 Hz), journal publication at
# the video-frame rollover, and RESET leaving the latch alone. Needs the
# full Memory core; runs from the repo root for roms/.
add_executable(test_gen2_softswitch_msb
    gen2_softswitch_msb_smoke_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_gen2_softswitch_msb PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_gen2_softswitch_msb PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_gen2_softswitch_msb PRIVATE ws2_32)
endif()

add_test(NAME gen2_softswitch_msb_smoke
         COMMAND test_gen2_softswitch_msb
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(gen2_softswitch_msb_smoke PROPERTIES TIMEOUT 10)

# -- GEN2 beam-raced rendering: vertical splits + display modes ----------------
# Phase 3 pin (port of POM2 beam_race_composite, LUT path): TEXT / LORES /
# HIRES / MIXED / PAGE2 mode renders, a TEXT_ON flip at scanline 96 splitting
# the frame into HGR top + TEXT bottom, the one-direction PAGE2 double-buffer
# heuristic, and VBL events leaving the visible frame alone. Self-contained:
# GraphicsCard + Gen2VideoScanner only.
add_executable(test_gen2_beam_race
    gen2_beam_race_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/GraphicsCard.cpp
    ${CMAKE_SOURCE_DIR}/src/Gen2VideoScanner.cpp
    ${CMAKE_SOURCE_DIR}/src/ResourceLocator.cpp
)
target_include_directories(test_gen2_beam_race PRIVATE ${CMAKE_SOURCE_DIR}/src)

add_test(NAME gen2_beam_race_smoke COMMAND test_gen2_beam_race)
set_tests_properties(gen2_beam_race_smoke PROPERTIES TIMEOUT 5)

# -- GEN2 adopts the shared beam clock -----------------------------------------
# The two cycle-accurate video engines each had their own cycle->(line,x): the
# TMS9918 through pom1::beamPosAt, the GEN2 through a private formula ported
# from POM2. GraphicsCard::frameCycleToPos now routes through the shared clock,
# and the claim is EXACT equivalence -- so the test sweeps every cycle of a
# whole 262-line frame and a whole 312-line one against the historical formula
# re-derived inside the test. Asking the new code to agree with itself would
# prove nothing.
add_executable(test_gen2_beam_geometry
    gen2_beam_geometry_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/GraphicsCard.cpp
    ${CMAKE_SOURCE_DIR}/src/Gen2VideoScanner.cpp
    ${CMAKE_SOURCE_DIR}/src/ResourceLocator.cpp
)
target_include_directories(test_gen2_beam_geometry PRIVATE ${CMAKE_SOURCE_DIR}/src)

add_test(NAME gen2_beam_geometry_smoke COMMAND test_gen2_beam_geometry)
set_tests_properties(gen2_beam_geometry_smoke PROPERTIES TIMEOUT 10)

# -- Does a rewind actually replay the beam? -----------------------------------
# The GEN2 journal is serialised into the snapshot (GEN2VID, v5+) precisely so a
# restore keeps a frame's mid-line flips. Nothing tested that: the snapshot tests
# check the section EXISTS, the beam tests render splits but never save one. This
# saves a split frame, restores it, and compares the rendered pixels -- with a
# control that drops the journal and asserts the picture changes, so the test
# cannot pass against a snapshot that lost it.
pom1_add_smoke_test(test_gen2_journal_snapshot gen2_journal_snapshot_smoke_test.cpp
    gen2_journal_snapshot_smoke)
target_sources(test_gen2_journal_snapshot PRIVATE
    ${CMAKE_SOURCE_DIR}/src/GraphicsCard.cpp)

# -- GEN2 character generator: Table 2 on both paths ---------------------------
# Every screen byte shows the glyph Bernie's Table 2 promises, through the IIe
# char ROM AND through the built-in 5x7 fallback. The fallback drew $80-$9F as
# hollow boxes -- his "block of 'O' looking characters" -- and the ROM path drew
# the IIe's MouseText for $40-$7F. Pure header; runs from the source tree for
# roms/apple2e_char.rom.
add_executable(test_gen2_chargen gen2_chargen_smoke_test.cpp)
target_include_directories(test_gen2_chargen PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME gen2_chargen_smoke COMMAND test_gen2_chargen
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(gen2_chargen_smoke PROPERTIES TIMEOUT 5)

# -- A GEN2 program gets the GEN2, from wherever it is loaded -----------------
# Dropping vsplits.apl from outside software/Graphic HGR/ ran it on a machine
# with no graphics card, where it waited forever for HST0. ProgramCardSniff.h
# reads the code: absolute accesses to $C250-$C257 name the GEN2. Pins the
# pattern, Bernie's file, and no false positive across the shipped corpus.
add_executable(test_program_card_sniff program_card_sniff_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/MemoryImageLoader.cpp)
target_include_directories(test_program_card_sniff PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME program_card_sniff_smoke COMMAND test_program_card_sniff
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(program_card_sniff_smoke PROPERTIES TIMEOUT 10)

# -- GEN2: one emulated field per refresh -------------------------------------
# The GEN2 window shows the NEXT field from a ring of recent ones instead of the
# latest, which is what made Bernie's one-line-per-field scroll stagger. Pins the
# pacer's policy and, by a deterministic simulation of both clocks, the claim:
# only the unavoidable clock-drift skips remain. Pure header, no core.
add_executable(test_gen2_field_pacer gen2_field_pacer_smoke_test.cpp)
target_include_directories(test_gen2_field_pacer PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME gen2_field_pacer_smoke COMMAND test_gen2_field_pacer)
set_tests_properties(gen2_field_pacer_smoke PROPERTIES TIMEOUT 10)

# -- Uncle Bernie's vertical-split demo, on the real core ----------------------
# software/Graphic HGR/vsplits.apl, Bernie's program bytes as sent: HST0-synchronised TEXT/LORES
# splits, a 32-line text window moving one scanline per field. 200 fields must
# each show one band exactly one line below the last, and the top text row must
# read @ABCDEFGH... when the window reaches it.
pom1_add_smoke_test(test_gen2_vsplits gen2_vsplits_smoke_test.cpp gen2_vsplits_smoke)
target_sources(test_gen2_vsplits PRIVATE ${CMAKE_SOURCE_DIR}/src/GraphicsCard.cpp
                                         ${CMAKE_SOURCE_DIR}/src/SnapshotPublisher.cpp)
set_tests_properties(gen2_vsplits_smoke PROPERTIES WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# -- GEN2 horizontal mid-scanline splits ---------------------------------------
# Bernie's flagship release-card feature (port of POM2 horizontal_split):
# TEXT columns alternating with HGR columns on the SAME scanline at the
# byte-column boundary, the repeating per-line "color peg" pattern, and the
# full-line-decode/clipped-write invariant that keeps the NTSC artifact
# context intact at the split boundary.
add_executable(test_gen2_horizontal_split
    gen2_horizontal_split_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/GraphicsCard.cpp
    ${CMAKE_SOURCE_DIR}/src/Gen2VideoScanner.cpp
    ${CMAKE_SOURCE_DIR}/src/ResourceLocator.cpp
)
target_include_directories(test_gen2_horizontal_split PRIVATE ${CMAKE_SOURCE_DIR}/src)

add_test(NAME gen2_horizontal_split_smoke COMMAND test_gen2_horizontal_split)
set_tests_properties(gen2_horizontal_split_smoke PROPERTIES TIMEOUT 5)

# -- GEN2 composite OpenEmulator CPU demodulator -------------------------------
# Pins RenderMode::CompositeOECpu (port of POM2 renderCompositeOeCpu): the
# 17-tap FIR NTSC demod + OpenEmulator YUV→RGB matrix produce achromatic white,
# genuinely chromatic artifact colour, black-on-empty, output distinct from the
# MAME LUT, and a repaint on mode toggle. Self-contained: GraphicsCard only.
add_executable(test_gen2_composite
    gen2_composite_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/GraphicsCard.cpp
    ${CMAKE_SOURCE_DIR}/src/Gen2VideoScanner.cpp
    ${CMAKE_SOURCE_DIR}/src/ResourceLocator.cpp
)
target_include_directories(test_gen2_composite PRIVATE ${CMAKE_SOURCE_DIR}/src)

add_test(NAME gen2_composite_smoke COMMAND test_gen2_composite)
set_tests_properties(gen2_composite_smoke PROPERTIES TIMEOUT 5)

# -- Preset RAM profile invariant ---------------------------------------------
# All real-hardware presets use Parmigiani's standard 8 KB dual-bank map
# ($0000-$0FFF + $E000-$EFFF), except the pre-ACI Bare Apple-1 which remains
# the July-1976 4 KB baseline. Emulator-only Fantasy presets opt out with flat
# 64 KB.
add_executable(test_preset_ram_profiles
    preset_ram_profiles_smoke_test.cpp
)
target_include_directories(test_preset_ram_profiles PRIVATE ${CMAKE_SOURCE_DIR}/src)

# argv[1] is the file the kMachinePresets[] TABLE lives in — MachinePresets.cpp
# since the UI-free split, not MainWindow_Presets.cpp (which kept only the
# ImGui-side apply/persist code). The test parses it as TEXT, so moving the
# table without moving this path makes it abort on "table not found" rather
# than silently pass — which is how the split was caught.
add_test(NAME preset_ram_profiles_smoke
         COMMAND test_preset_ram_profiles
                 "${CMAKE_SOURCE_DIR}/src/MachinePresets.cpp"
                 "${CMAKE_SOURCE_DIR}/README.md"
                 "${CMAKE_SOURCE_DIR}/src/MainWindow_Menu.cpp")
set_tests_properties(preset_ram_profiles_smoke PROPERTIES TIMEOUT 5)

# -- Standard 8 KB dual-bank Memory mapping ------------------------------------
# Pins the meaning of presetRamKB == 8: it is not contiguous $0000-$1FFF RAM,
# but the Apple-1/Replica dual-bank layout used by the presets above.
add_executable(test_memory_dualram
    memory_dualram_smoke_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_memory_dualram PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_memory_dualram PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_memory_dualram PRIVATE ws2_32)
endif()

add_test(NAME memory_dualram_smoke COMMAND test_memory_dualram)
set_tests_properties(memory_dualram_smoke PROPERTIES TIMEOUT 10)

# -- Reset vector scope -------------------------------------------------------
# Pins that configureResetVectors only sets $FFFC/$FFFD (RESET), leaving the
# WozMonitor.rom NMI ($0F00) and IRQ ($0000) intact. P-LAB IRQ-driven programs
# that install a trampoline at $0000 break if IRQ is overwritten.
# ── ROM fallback: POM1 outside its own folder ────────────────────────────────
# Launched from anywhere but its directory, POM1 used to log "Cannot find ROM
# file: WozMonitor.rom" and boot a machine with $FF00 empty — a black window
# whose only explanation sat in a log file. The Monitor now has a compiled-in
# fallback like the ACI already had; this pins that the copy is byte-identical
# to roms/WozMonitor.rom (drift guard) and that the substitution is reported
# through romFallbacksUsed(), which is what the UI banner reads.
add_executable(test_rom_fallback
    rom_fallback_smoke_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_rom_fallback PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_rom_fallback PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_rom_fallback PRIVATE ws2_32)
endif()
add_test(NAME rom_fallback_smoke COMMAND test_rom_fallback
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(rom_fallback_smoke PROPERTIES TIMEOUT 30)

add_executable(test_reset_vectors
    reset_vectors_smoke_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_reset_vectors PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_reset_vectors PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_reset_vectors PRIVATE ws2_32)
endif()
add_test(NAME reset_vectors_smoke COMMAND test_reset_vectors
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(reset_vectors_smoke PROPERTIES TIMEOUT 10)

# -- DevBench BASIC injection smoke test --------------------------------------
# Pins the Bench "BASIC" language path (Pom1BenchHost::injectBasic, mode 4):
# cold-start the in-ROM interpreter through WOZ and TYPE the listing at the
# prompt over the keyboard FIFO, then RUN — no compiler, so it runs on WASM too.
# Boots WOZ, injects "E000R"/"6000R" + a listing + RUN for Integer BASIC ($E000)
# and Applesoft Lite ($6000), and asserts the COMPUTED PRINT result reaches the
# $D012 display (proving the interpreter executed, not just echoed, the source).
# Needs roms/ -> WORKING_DIRECTORY is the repo root.
add_executable(test_bench_basic_inject
    bench_basic_inject_smoke_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_bench_basic_inject PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_bench_basic_inject PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_bench_basic_inject PRIVATE ws2_32)
endif()
add_test(NAME bench_basic_inject_smoke COMMAND test_bench_basic_inject
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(bench_basic_inject_smoke PROPERTIES TIMEOUT 60)

# -- Bench LOGO injection smoke test -----------------------------------------
# Pins the Bench "LOGO" language path (Pom1BenchHost::injectLogo, mode 6): the
# LogoProgramLoader pokes a TO … END procedure into the resident interpreter's
# proc_table + feeds the call line, on BOTH LOGO cards (TMS9918 CodeTank $4000,
# GEN2 HGR $6000), asserting the turtle draws into each framebuffer. Pins the
# proc_table / n_procs addresses (fail on an interpreter relink). Needs roms/ ->
# WORKING_DIRECTORY is the repo root.
add_executable(test_bench_logo_inject
    bench_logo_inject_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/LogoProgramLoader.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_bench_logo_inject PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_bench_logo_inject PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_bench_logo_inject PRIVATE ws2_32)
endif()
add_test(NAME bench_logo_inject_smoke COMMAND test_bench_logo_inject
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
# 120 s covered the two mechanism runs; the shipped-catalogue block adds ten
# more cold starts (~8 s here, and this suite also runs under -O0
# instrumentation in the coverage job, where everything is an order of
# magnitude slower).
set_tests_properties(bench_logo_inject_smoke PROPERTIES TIMEOUT 300)

# -- Applesoft GEN2 interpreter smoke test -----------------------------------
# Boots the sketchs/gen2/applesoft_gen2 ROM and checks the renumbered core runs
# (PRINT 1000+7 -> 1007) plus HGR/HPLOT and GR/PLOT draw into the framebuffers.
add_executable(test_applesoft_gen2
    applesoft_gen2_smoke_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_applesoft_gen2 PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_applesoft_gen2 PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_applesoft_gen2 PRIVATE ws2_32)
endif()
add_test(NAME applesoft_gen2_smoke COMMAND test_applesoft_gen2
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(applesoft_gen2_smoke PROPERTIES TIMEOUT 120)

# -- Applesoft TMS9918 interpreter smoke test --------------------------------
# Boots the sketchs/tms9918/applesoft_tms9918 CodeTank ROM (4000R) with the
# TMS9918 card PLUGGED and checks the renumbered core runs (APRINT 1000+7 ->
# 1007) plus PRINT->TMS text, HGR/HPLOT, GR/PLOT, HOME/HTAB/VTAB and SCRN draw
# into / read back the VDP's private VRAM (inspected via copySnapshot).
add_executable(test_applesoft_tms9918
    applesoft_tms9918_smoke_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_applesoft_tms9918 PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_applesoft_tms9918 PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_applesoft_tms9918 PRIVATE ws2_32)
endif()
add_test(NAME applesoft_tms9918_smoke COMMAND test_applesoft_tms9918
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(applesoft_tms9918_smoke PROPERTIES TIMEOUT 120)

# -- BASIC compiler smoke test -----------------------------------------------
# Compiles sketchs/basic_applesoft/3DHat.apf ahead of time (tokenized image +
# launcher, no keyboard injection), loads it into RAM and runs it on BOTH the
# TMS9918 (CodeTank ROM, VRAM inspected) and the GEN2 HGR card (page-2 RAM),
# asserting the floating-point 3D plot fills the framebuffer. Skips (77) if a ROM
# ── Development-environment tests (POM1_DEVTOOLS) ───────────────────────────
# Not declared at all in an emulator-only build: -DPOM1_DEVTOOLS=OFF leaves
# these sources out of POM1 itself, so building them here would defeat the
# point. `ctest -L emulator` is unaffected either way — the lanes and this
# guard partition the same set, from the two ends.
if(POM1_DEVTOOLS)
# or the source sketch is absent.
add_executable(test_basic_compiler
    basic_compiler_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/BasicTokeniserApplesoft.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_basic_compiler PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_basic_compiler PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_basic_compiler PRIVATE ws2_32)
endif()
add_test(NAME basic_compiler_smoke COMMAND test_basic_compiler
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(basic_compiler_smoke PROPERTIES TIMEOUT 180 SKIP_RETURN_CODE 77)

# -- DevBench tokenizer launch path (GEN2) -----------------------------------
# Pins the data path Pom1BenchHost::injectBasic uses for the GEN2/TMS Applesoft
# targets: compile -> cold-start -> Memory::loadHexDump(prog.hex) -> jump to the
# launcher, asserting the program plots into the GEN2 page-2 framebuffer. Skips
# (77) if roms/applesoft-gen2.rom is absent.
add_executable(test_bench_basic_tokenize
    bench_basic_tokenize_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/BasicTokeniserApplesoft.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_bench_basic_tokenize PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_bench_basic_tokenize PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_bench_basic_tokenize PRIVATE ws2_32)
endif()
add_test(NAME bench_basic_tokenize_smoke COMMAND test_bench_basic_tokenize
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(bench_basic_tokenize_smoke PROPERTIES TIMEOUT 120 SKIP_RETURN_CODE 77)

# -- Integer BASIC tokeniser RUN path (idx 7) --------------------------------
# Drives the injectBasic idx-7 sequence at the Memory level: cold-start the $E000
# ROM, poke the tokenised image at pp, set pp, enter the RUN handler ($EFEC), and
# assert a compiled PRINT reaches the display. Skips (77) if roms/basic.rom absent.
add_executable(test_bench_basic_tokenize_integer
    bench_basic_tokenize_integer_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/BasicTokeniserInteger.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_bench_basic_tokenize_integer PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_bench_basic_tokenize_integer PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_bench_basic_tokenize_integer PRIVATE ws2_32)
endif()
add_test(NAME bench_basic_tokenize_integer_smoke COMMAND test_bench_basic_tokenize_integer
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(bench_basic_tokenize_integer_smoke PROPERTIES TIMEOUT 120 SKIP_RETURN_CODE 77)

# -- Integer BASIC DE-tokeniser (dev tool, not a ctest) ----------------------
# Loads software/Integer_basic/*.apl.txt into the real $E000 ROM, LISTs each, and
# writes the source back to sketchs/basic_integer/*.bas. Run from the repo root.
add_executable(test_integer_detok EXCLUDE_FROM_ALL
    integer_detok_dump.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_integer_detok PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_integer_detok PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_integer_detok PRIVATE ws2_32)
endif()

# -- Integer BASIC tokeniser ROUND-TRIP (dev tool, not a ctest) --------------
# Tokenises each sketchs/basic_integer/*.bas and compares to the matching .apl's
# program image — "test blackjack.bas with the tokeniser" + guide for extending it.
add_executable(test_integer_roundtrip EXCLUDE_FROM_ALL
    integer_roundtrip_dump.cpp
    ${CMAKE_SOURCE_DIR}/src/BasicTokeniserInteger.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_integer_roundtrip PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_integer_roundtrip PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_integer_roundtrip PRIVATE ws2_32)
endif()

# -- Integer BASIC tokenisation ORACLE (dev dumper, not a ctest) -------------
# Tokenises sample programs through the real $E000 ROM and prints the byte-exact
# image — ground truth for the BasicTokeniserInteger port. Built but not added as
# a test; run ./tests/test_integer_oracle by hand.
add_executable(test_integer_oracle EXCLUDE_FROM_ALL
    integer_oracle_dump.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_integer_oracle PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_integer_oracle PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_integer_oracle PRIVATE ws2_32)
endif()

# -- BASIC compiler tokenizer unit test --------------------------------------
# Byte-exact pin for the tokenizer + image layout. Pure (only BasicTokeniserApplesoft.cpp,
# no emulator core / ROM), so it always runs and is fast.
add_executable(test_basic_compiler_tokenize
    basic_compiler_tokenize_test.cpp
    ${CMAKE_SOURCE_DIR}/src/BasicTokeniserApplesoft.cpp
)
target_include_directories(test_basic_compiler_tokenize PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME basic_compiler_tokenize COMMAND test_basic_compiler_tokenize
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(basic_compiler_tokenize PROPERTIES TIMEOUT 30)

# -- Integer BASIC (Woz) tokeniser unit test ---------------------------------
# Byte-exact pin for src/BasicTokeniserInteger.cpp against the $E000 ROM oracle.
# Pure (only BasicTokeniserInteger.cpp, no emulator core / ROM), so it always runs.
add_executable(test_basic_tokenise_integer
    basic_tokenise_integer_test.cpp
    ${CMAKE_SOURCE_DIR}/src/BasicTokeniserInteger.cpp
)
target_include_directories(test_basic_tokenise_integer PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME basic_tokenise_integer COMMAND test_basic_tokenise_integer
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(basic_tokenise_integer PROPERTIES TIMEOUT 30)

# -- Native BASIC compiler: codegen unit test --------------------------------
# Pure asm-text assertions on BasicCompilerApplesoft (strength reduction, FOR/NEXT,
# GOTO/GOSUB, graphics ABI). No cc65, no emulator -> always runs, fast.
add_executable(test_basic_native_codegen
    basic_native_codegen_test.cpp
    ${CMAKE_SOURCE_DIR}/src/BasicCompilerApplesoft.cpp
)
target_include_directories(test_basic_native_codegen PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME basic_native_codegen COMMAND test_basic_native_codegen
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(basic_native_codegen PROPERTIES TIMEOUT 30)

# The cc65-gated tests below drive ca65/ld65 through mkdtemp()/<unistd.h> —
# POSIX-only, no MSVC equivalent. They exercise the BASIC->6502 compiler and
# the DevBench toolchain layer (platform-independent 6502 output already
# pinned on Linux/macOS CI), so skip building them on Windows instead of
# porting the temp-dir plumbing.
if(NOT WIN32)

# -- DevBench cc65 layer: pure parsers + real --dbgfile output ----------------
# First test on Pom1BenchCc65.cpp — like cli_dispatcher_smoke, half the
# assertion is that the TU LINKS with no MainWindow/EmulationController/ImGui.
# Part A pins the Makefile/.sketch.json/linker-cfg micro-parsers and the
# embedded C build specs; part B (cc65-gated, skip 77) assembles a fixture
# with `ca65 -g`, links with `ld65 --dbgfile` and feeds the real output
# through pom1::parseDbgFile — the format-compat half of dbgfile_smoke.
add_executable(test_bench_cc65
    bench_cc65_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/Pom1BenchCc65.cpp
    ${CMAKE_SOURCE_DIR}/src/Pom1BenchTargets.cpp
    ${CMAKE_SOURCE_DIR}/src/MachinePresets.cpp
    ${CMAKE_SOURCE_DIR}/src/CardTopology.cpp
    ${CMAKE_SOURCE_DIR}/src/DbgFile.cpp
    ${CMAKE_SOURCE_DIR}/src/Logger.cpp
    ${CMAKE_SOURCE_DIR}/src/bench/ProcessUtil.cpp
    ${CMAKE_SOURCE_DIR}/src/ResourceLocator.cpp
)
target_include_directories(test_bench_cc65 PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/src/bench)

add_test(NAME bench_cc65_smoke COMMAND test_bench_cc65)
set_tests_properties(bench_cc65_smoke PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77)

# -- DevBench debugging protocol, on the real 6502 (cc65-gated) ---------------
# The one part of source-level debugging a test CAN reach: everything under
# Pom1BenchHost (which needs a live MainWindow, so ctest cannot touch it).
# Builds a real program with ca65 -g / ld65 --dbgfile, then performs the exact
# sequence the host performs — line -> address -> arm -> run -> halt -> resume
# — against M6502 + Memory. Pins that an address taken from a source line is
# one the PC genuinely reaches, that a naive resume re-trips without advancing
# (the "▶ looked dead" defect), that step-then-run fixes it, and that
# setBreakpoint() clears the trip latch (why the ▶ condition cannot be written
# in terms of isBreakpointTripped()). Separate target from bench_cc65_smoke on
# purpose: that one must stay UI-free AND core-free to keep proving it links
# without them.
add_executable(test_bench_debug_protocol
    bench_debug_protocol_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/DbgFile.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_bench_debug_protocol PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_bench_debug_protocol PRIVATE libresidfp_static)

add_test(NAME bench_debug_protocol_smoke COMMAND test_bench_debug_protocol)
set_tests_properties(bench_debug_protocol_smoke PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77)

# -- Native BASIC compiler: end-to-end run + speedup (cc65-gated) -------------
# Builds the standalone native binary (ca65/ld65 against dev/lib/basicrt) and the
# interpreter path, runs both, asserts identical output and that native is faster.
# Skips (77) if cc65 or the GEN2 Applesoft ROM is absent.
add_executable(test_basic_native_run
    basic_native_run_test.cpp
    ${CMAKE_SOURCE_DIR}/src/BasicCompilerApplesoft.cpp
    ${CMAKE_SOURCE_DIR}/src/BasicTokeniserApplesoft.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_basic_native_run PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_basic_native_run PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_basic_native_run PRIVATE ws2_32)
endif()
add_test(NAME basic_native_run COMMAND test_basic_native_run
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(basic_native_run PROPERTIES TIMEOUT 180 SKIP_RETURN_CODE 77)

# -- DevBench native-compile launch path (mode 5, GEN2; cc65-gated) ------------
# Pins the recipe Pom1BenchHost::compileBasicNative runs for the Applesoft GEN2
# (native) target: basicnative::compile -> ca65 program + minimal GEN2 runtime
# (-D RT_xxx) -> ld65 (basicc_native.cfg). Loads the standalone .bin at $0300 with
# the GEN2 card UNPLUGGED and asserts the HGR page-1 framebuffer fills. Skips (77)
# without cc65 or the dev/lib/basicrt tree.
add_executable(test_bench_basic_native
    bench_basic_native_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/BasicCompilerApplesoft.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_bench_basic_native PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_bench_basic_native PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_bench_basic_native PRIVATE ws2_32)
endif()
add_test(NAME bench_basic_native_smoke COMMAND test_bench_basic_native
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(bench_basic_native_smoke PROPERTIES TIMEOUT 180 SKIP_RETURN_CODE 77)

# -- DevBench native-compile lo-res launch path (mode 5, GEN2; cc65-gated) -----
# Pins the native LO-RES path (GR / COLOR= / PLOT / HLIN / VLIN) of the Applesoft
# native compiler on GEN2: same compile+ca65+ld65 recipe, loads the standalone
# .bin at $0300 with the GEN2 card UNPLUGGED and asserts the plotted nibbles land
# at the expected $0800-page cells (the native runtime targets lo-res page 2 to
# clear the $0300 program image). Skips (77) without cc65 or dev/lib/basicrt.
add_executable(test_bench_basic_native_lores
    bench_basic_native_lores_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/BasicCompilerApplesoft.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_bench_basic_native_lores PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_bench_basic_native_lores PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_bench_basic_native_lores PRIVATE ws2_32)
endif()
add_test(NAME bench_basic_native_lores_smoke COMMAND test_bench_basic_native_lores
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(bench_basic_native_lores_smoke PROPERTIES TIMEOUT 180 SKIP_RETURN_CODE 77)

# native compiler on TMS9918: same recipe, but Multicolor lo-res lives in the card's
# private VRAM, so this plugs the TMS9918, runs the standalone .bin at $0300, and
# asserts the plotted nibbles land at the expected pattern-table ($0000) blocks via
# TMS9918::copySnapshot(). Skips (77) without cc65 or dev/lib/basicrt.
add_executable(test_bench_basic_native_lores_tms
    bench_basic_native_lores_tms_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/BasicCompilerApplesoft.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_bench_basic_native_lores_tms PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_bench_basic_native_lores_tms PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_bench_basic_native_lores_tms PRIVATE ws2_32)
endif()
add_test(NAME bench_basic_native_lores_tms_smoke COMMAND test_bench_basic_native_lores_tms
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(bench_basic_native_lores_tms_smoke PROPERTIES TIMEOUT 180 SKIP_RETURN_CODE 77)

# -- Standalone binary32 float runtime (FP phase foundation; cc65-gated) ------
# Assembles dev/lib/basicrt/basicrt_float.s and checks fromint/toint/add/sub/mul/
# div/cmp against the host's IEEE float over a value grid. Skips (77) without cc65.
add_executable(test_basic_float_runtime
    basic_float_runtime_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_basic_float_runtime PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_basic_float_runtime PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_basic_float_runtime PRIVATE ws2_32)
endif()
add_test(NAME basic_float_runtime COMMAND test_basic_float_runtime
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(basic_float_runtime PROPERTIES TIMEOUT 120 SKIP_RETURN_CODE 77)

# -- Native compiler benchmarks (size + speed across program types) -----------
# Measurement harness: builds the standalone native image for representative
# Applesoft program types (integer arith, raster, float, transcendental, lines,
# 3-D HAT) and prints a markdown table of binary size, linked runtime routines,
# and native-vs-interpreter cycles. Skips (77) without cc65 or the GEN2 ROM.
add_executable(test_basic_native_bench
    basic_native_bench_test.cpp
    ${CMAKE_SOURCE_DIR}/src/BasicCompilerApplesoft.cpp
    ${CMAKE_SOURCE_DIR}/src/BasicTokeniserApplesoft.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_basic_native_bench PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_basic_native_bench PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_basic_native_bench PRIVATE ws2_32)
endif()
add_test(NAME basic_native_bench COMMAND test_basic_native_bench
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(basic_native_bench PROPERTIES TIMEOUT 300 SKIP_RETURN_CODE 77)

endif()   # NOT WIN32 — end of the POSIX-only native-compiler test block

# -- SID audio production smoke test ------------------------------------------
# Needs the full Memory+peripheral core to exercise the PeripheralBus path.
endif()  # POM1_DEVTOOLS

add_executable(test_sid_audio
    sid_audio_smoke_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_sid_audio PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_sid_audio PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_sid_audio PRIVATE ws2_32)
endif()

add_test(NAME sid_audio_smoke COMMAND test_sid_audio)
set_tests_properties(sid_audio_smoke PROPERTIES TIMEOUT 10)

# -- ACI tape loading smoke test ----------------------------------------------
# Runs the full pulse-extraction → ACI ROM → RAM pipeline on cassettes/APPLE50TH.ogg
# and asserts the demo's first three bytes (A9 FF 48 = LDA #$FF / PHA) end up
# at $0280 (the tape's natural load address — see cassettes/tapeinfo.txt).
# Gate for any change to pulse extraction timing, ACI ROM emulation, or
# keyboard input wiring. Before the pulse path it also drains the cassette's
# AudioSource directly and requires non-zero PCM with no renderer/callback.
# Also validates kTapeFileTimebaseHz = POM1_CPU_CLOCK_HZ.
add_executable(test_aci_tape_loading
    aci_tape_loading_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_aci_tape_loading PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_aci_tape_loading PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_aci_tape_loading PRIVATE ws2_32)
endif()

# The test needs the APPLE50TH.ogg capture + a roms/ directory (for ACI.rom +
# basic.rom — Memory::initMemory() hits them at construction). Run from the
# source root so both are resolvable with the usual probe paths.
add_test(NAME aci_tape_loading
         COMMAND test_aci_tape_loading
                 "${CMAKE_SOURCE_DIR}/cassettes/APPLE50TH.ogg"
                 0280 0FFF A9FF48
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(aci_tape_loading PROPERTIES TIMEOUT 30)

# -- Uncle Bernie's Extended ACI ($C500) smoke test ---------------------------
# Part A pins the card (mapping, write-protect, ACI cascade both ways); part B
# plays his own extended-format codebrk.aiff through the pulse path and types
# `C500R` + `RX RX`, asserting the game loads AND autostarts. Also the only
# gate on POM1's hand-rolled AIFF reader — miniaudio has no AIFF backend, and
# AIFF is what Uncle Bernie's ACIace synthesiser emits.
add_executable(test_extended_aci
    extended_aci_smoke_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_extended_aci PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_extended_aci PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_extended_aci PRIVATE ws2_32)
endif()

# Runs from the source root so roms/XACI.rom + roms/ACI.rom + roms/basic.rom
# resolve through the usual probe paths (Memory::initMemory needs them at
# construction).
add_test(NAME extended_aci_smoke
         COMMAND test_extended_aci
                 "${CMAKE_SOURCE_DIR}/cassettes/codebrk.aiff"
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(extended_aci_smoke PROPERTIES TIMEOUT 60)

# -- ACI tape saving round-trip test ------------------------------------------
# Drives the ACI WRITE routine (Wozmon `<from>.<to>W`), saves the resulting
# pulse capture to both .aci and .wav, reloads each in a fresh Memory, and
# asserts the bytes come back byte-for-byte. Catches regressions in
# CassetteDevice::toggleOutput(), saveAciTape, saveWavTape, and the
# kTapeFileTimebaseHz <-> kWavFileSampleRate round-trip math.
add_executable(test_aci_tape_saving
    aci_tape_saving_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_aci_tape_saving PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_aci_tape_saving PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_aci_tape_saving PRIVATE ws2_32)
endif()

add_test(NAME aci_tape_saving
         COMMAND test_aci_tape_saving
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(aci_tape_saving PROPERTIES TIMEOUT 60)

# -- ACI tape robustness: third-party + damaged recordings through the ROM ----
# c2t-encoded fixtures (tests/fixtures/tape/, an encoder independent of POM1)
# at 44.1 kHz and 8 kHz, plus ten damaged variants derived in memory — level,
# DC, hum, noise, inverted / one-sided stereo, polarity, low-pass, tape speed.
# Each must load byte-for-byte through `C100R` + `0300.0313R`. Five of them
# hung the ROM silently before TapePulseDecoder.cpp and the PcmFile channel
# fold. Same binary as aci_tape_loading (same subject), second mode.
add_test(NAME aci_tape_robustness
         COMMAND test_aci_tape_loading --robustness "${CMAKE_SOURCE_DIR}/tests/fixtures/tape"
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(aci_tape_robustness PROPERTIES TIMEOUT 120)

# -- SWTPC PR-40 printer smoke test -------------------------------------------
# Pins the Steve Jobs 1976 Interface Age hack: $D012 sniff → FIFO → mechanical
# cycle → NAND-inverted Data Accepted routed to PB7 via the DPDT switch. No
# CPU needed; the test drives Memory::memWrite($D012) directly.
add_executable(test_pr40_printer
    pr40_printer_smoke_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_pr40_printer PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_pr40_printer PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_pr40_printer PRIVATE ws2_32)
endif()

add_test(NAME pr40_printer_smoke COMMAND test_pr40_printer)
set_tests_properties(pr40_printer_smoke PROPERTIES TIMEOUT 5)

# -- Terminal Card Ctrl-K injection hand-over smoke test ----------------------
# Drives TerminalCard's private incoming-byte parser (via a friend seam) with no
# live TCP socket: pins Ctrl-K / ESC K suspend+resume of $D010/$D011 injection,
# that data is dropped while suspended but control commands still bite, and that
# Ctrl-K works as an escape hatch in 8-bit raw mode.
add_executable(test_terminal_card_injection
    terminal_card_injection_smoke_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_terminal_card_injection PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_terminal_card_injection PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_terminal_card_injection PRIVATE ws2_32)
endif()

add_test(NAME terminal_card_injection_smoke COMMAND test_terminal_card_injection)
set_tests_properties(terminal_card_injection_smoke PROPERTIES TIMEOUT 5)

# -- SWTPC GT-6144 graphic terminal smoke test --------------------------------
# Self-contained: only GT6144 + PeripheralBus. Exercises the 4-phase FSM,
# the control-opcode don't-care bits (224 aliases to 240, etc.), the
# framebuffer-preserved-on-inversion invariant from the hardware docs, and
# the power-on random SRAM seeding.
add_executable(test_gt6144
    gt6144_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/GT6144.cpp
    ${CMAKE_SOURCE_DIR}/src/PeripheralBus.cpp
    ${CMAKE_SOURCE_DIR}/src/SnapshotIO.cpp
)
target_include_directories(test_gt6144 PRIVATE ${CMAKE_SOURCE_DIR}/src)

add_test(NAME gt6144_smoke COMMAND test_gt6144)
set_tests_properties(gt6144_smoke PROPERTIES TIMEOUT 5)

# -- P-LAB Juke-Box paged-flash smoke test ------------------------------------
# Self-contained: JukeBox + Logger only. Loads the shipped 256 kB
# roms/jukebox.rom, verifies the 8-page layout, picks the default boot page
# via the $A5 signature scan, exercises the $CA00 bank-select latch (Px) and
# bit-4 sub-page (Sx), and confirms flash writes are dropped while EEPROM
# mode rejects oversized files. Also pins CodeTank's fixed $4000-$7FFF
# 16 kB window and lower/upper 28c256 jumper.
add_executable(test_jukebox_paged_rom
    jukebox_paged_rom_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/JukeBox.cpp
    ${CMAKE_SOURCE_DIR}/src/Logger.cpp
    ${CMAKE_SOURCE_DIR}/src/ResourceLocator.cpp
    ${CMAKE_SOURCE_DIR}/src/SnapshotIO.cpp
)
target_include_directories(test_jukebox_paged_rom PRIVATE ${CMAKE_SOURCE_DIR}/src)

add_test(NAME jukebox_paged_rom_smoke
         COMMAND test_jukebox_paged_rom
                 "${CMAKE_SOURCE_DIR}/roms/jukebox.rom")
set_tests_properties(jukebox_paged_rom_smoke PROPERTIES TIMEOUT 5)

# -- P-LAB CodeTank smoke test ------------------------------------------------
# Self-contained: CodeTank + Logger. Pins the fixed 16 kB window at $4000-$7FFF,
# lower/upper jumper offset math, the "writes are dropped" invariant, and the
# oversized-file rejection contract.
add_executable(test_codetank
    codetank_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/CodeTank.cpp
    ${CMAKE_SOURCE_DIR}/src/Logger.cpp
    ${CMAKE_SOURCE_DIR}/src/SnapshotIO.cpp
)
target_include_directories(test_codetank PRIVATE ${CMAKE_SOURCE_DIR}/src)

add_test(NAME codetank_smoke
         COMMAND test_codetank
                 "${CMAKE_SOURCE_DIR}/roms/codetank/Codetank_ARCADE.rom"
                 "${CMAKE_SOURCE_DIR}/roms/jukebox.rom")
set_tests_properties(codetank_smoke PROPERTIES TIMEOUT 5)

# (GAME4 / Light Corridor cartridge smoke test removed June 2026 — the GAME4
#  cart was retired with the LightCorridor source.)

# -- TMS9918 Paint model smoke test -------------------------------------------
# Pins the pure VRAM-plotting logic of the TMS9918 Paint editor (tmspaint::
# helpers) cross-checked against the real TMS9918 per-line renderers: it installs
# the model's canonical Graphics II / Multicolor registers + name table, plots a
# ── Development-environment tests (POM1_DEVTOOLS) ───────────────────────────
# Not declared at all in an emulator-only build: -DPOM1_DEVTOOLS=OFF leaves
# these sources out of POM1 itself, so building them here would defeat the
# point. `ctest -L emulator` is unaffected either way — the lanes and this
# guard partition the same set, from the two ends.
if(POM1_DEVTOOLS)
# colour, renders the 16 KB VRAM through TMS9918::renderToBuffer, and asserts the
# displayed pixel == kPalette[colour]. Also pins the 2-colours-per-cell clash
# rule and colorAt() round-trips. No GL/ImGui/emulator dependency.
add_executable(test_tms_paint_plot
    tms_paint_plot_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/tmspaint/TmsPaintModel.cpp
    ${CMAKE_SOURCE_DIR}/src/TMS9918.cpp
    ${CMAKE_SOURCE_DIR}/src/SnapshotIO.cpp
)
target_include_directories(test_tms_paint_plot PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
    ${CMAKE_SOURCE_DIR}/src/tmspaint)
add_test(NAME tms_paint_plot_smoke COMMAND test_tms_paint_plot)
set_tests_properties(tms_paint_plot_smoke PROPERTIES TIMEOUT 5)

# -- TMS9918 Sprite model smoke test ------------------------------------------
# Pins the pure sprite-VRAM addressing of the TMS9918 Sprite editor (tmssprite::
# helpers) cross-checked against the real TMS9918 sprite renderer: it installs the
# model's canonical Graphics-I backdrop + registers, draws 8×8 / 16×16 sprite
# pixels, places the sprite via the SAT, renders through TMS9918::renderToBuffer,
# and asserts the displayed pixels == kPalette[colour] (set) / backdrop (clear),
# incl. all four 16×16 quadrants + the Early-Clock shift. No GL/ImGui dependency.
add_executable(test_tms_sprite_plot
    tms_sprite_plot_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/tmssprite/TmsSpriteModel.cpp
    ${CMAKE_SOURCE_DIR}/src/TMS9918.cpp
    ${CMAKE_SOURCE_DIR}/src/SnapshotIO.cpp
)
target_include_directories(test_tms_sprite_plot PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
    ${CMAKE_SOURCE_DIR}/src/tmssprite)
add_test(NAME tms_sprite_plot_smoke COMMAND test_tms_sprite_plot)
set_tests_properties(tms_sprite_plot_smoke PROPERTIES TIMEOUT 5)

# -- GEN2 HGR Sprite blit smoke test ------------------------------------------
# Pins the pure byte-placement logic of the HGR Sprite editor (hgrsprite::extract
# / stamp) against hgrpaint's Apple II row interleave: draws a shape through the
# (already-pinned) hgrpaint model, extracts the W×H byte rectangle, stamps it into
# a fresh page at a shifted spot, and asserts every lit pixel reappears shifted +
# off-page cells are clipped. No GL/ImGui/emulator dependency.
add_executable(test_hgr_sprite_blit
    hgr_sprite_blit_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/hgrsprite/HgrSpriteBlit.cpp
    ${CMAKE_SOURCE_DIR}/src/hgrpaint/HgrPaintModel.cpp
)
target_include_directories(test_hgr_sprite_blit PRIVATE
    ${CMAKE_SOURCE_DIR}/src/hgrpaint
    ${CMAKE_SOURCE_DIR}/src/hgrsprite)
add_test(NAME hgr_sprite_blit_smoke COMMAND test_hgr_sprite_blit)
set_tests_properties(hgr_sprite_blit_smoke PROPERTIES TIMEOUT 5)

# -- GEN2-C ×2 colour inflate mirror -------------------------------------------
# Pins the GEN2-C runtime's mono-×1 → ×2-colour inflate (dev/lib/gen2c/gen2_hgr_x2_ref.c,
# host-compiled as plain C) byte-identical to the editor's magnifyColor2x, so an
# editor ×2 export and a runtime inflate of the same mono master agree. Same
# two-implementations discipline as hgr_convert_smoke; no cc65/emulator needed.
add_executable(test_hgr_inflate_x2
    hgr_inflate_x2_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/hgrsprite/HgrSpriteBlit.cpp
    ${CMAKE_SOURCE_DIR}/src/hgrpaint/HgrPaintModel.cpp
    ${CMAKE_SOURCE_DIR}/dev/lib/gen2c/gen2_hgr_x2_ref.c
)
target_compile_definitions(test_hgr_inflate_x2 PRIVATE GEN2_NO_APPLE1)
target_include_directories(test_hgr_inflate_x2 PRIVATE
    ${CMAKE_SOURCE_DIR}/src/hgrpaint
    ${CMAKE_SOURCE_DIR}/src/hgrsprite
    ${CMAKE_SOURCE_DIR}/dev/lib/gen2c)
add_test(NAME hgr_inflate_x2_smoke COMMAND test_hgr_inflate_x2)
set_tests_properties(hgr_inflate_x2_smoke PROPERTIES TIMEOUT 5)

# -- Sprite ASM export round-trip smoke test -----------------------------------
# Pins the "Export ASM" feature of both sprite editors: hgrsprite/tmssprite::
# formatSpriteAsm must emit exactly the ca65 dev-catalogue format that
# parseSpritesAsm — the parser behind Pom1HgrPaintHost::devSprites /
# Pom1TmsPaintHost::devSprites — reads back (name + byte-for-byte payload),
# plus the [a-z0-9_] name sanitizer. No GL/ImGui/emulator dependency.
add_executable(test_sprite_asm_export
    sprite_asm_export_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/hgrsprite/HgrSpriteAsmExport.cpp
    ${CMAKE_SOURCE_DIR}/src/tmssprite/TmsSpriteAsmExport.cpp
)
target_include_directories(test_sprite_asm_export PRIVATE
    ${CMAKE_SOURCE_DIR}/src/hgrsprite
    ${CMAKE_SOURCE_DIR}/src/tmssprite)
add_test(NAME sprite_asm_export_smoke COMMAND test_sprite_asm_export)
set_tests_properties(sprite_asm_export_smoke PROPERTIES TIMEOUT 5)

# sprite_catalogues_smoke -- the 32 SHIPPED catalogues, read with the real
# parser. sprite_asm_export_smoke pins the GRAMMAR against a hand-written
# fixture; nothing read the FILES. They are a data format with three parties --
# ca65 .include's them, both sprite editors parse them, and
# tools/build_hgr_sprites.py generates the HGR half from the TMS half -- and the
# two readers fail differently: ca65 stops and says so, the C++ parser silently
# DROPS what it cannot read. Section 4 pins the generator's contract without
# running it: each HGR catalogue must still name the same sprites, in the same
# order, as its TMS master.
#
# devtools: its subject is the sprite editors' Dev library (src/{hgr,tms}sprite).
add_executable(test_sprite_catalogues
    sprite_catalogues_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/hgrsprite/HgrSpriteAsmExport.cpp
    ${CMAKE_SOURCE_DIR}/src/tmssprite/TmsSpriteAsmExport.cpp
)
target_include_directories(test_sprite_catalogues PRIVATE
    ${CMAKE_SOURCE_DIR}/src/hgrsprite
    ${CMAKE_SOURCE_DIR}/src/tmssprite
    ${CMAKE_SOURCE_DIR}/src)             # Utf8Path.h, Utf8Args.h
add_test(NAME sprite_catalogues_smoke
         COMMAND test_sprite_catalogues "${CMAKE_SOURCE_DIR}")
set_tests_properties(sprite_catalogues_smoke PROPERTIES TIMEOUT 20)

# -- Beeper SFX data-layer smoke test -----------------------------------------
# Pins the 1-bit beeper SFX model + SfxModel<->ca65 round-trip (formatSfxAsm /
# parseSfxAsm) in exactly the dev/lib/beep table format beep_sfx.asm plays.
# No GL/ImGui/emulator dependency; the data layer the beeper editor sits on.
add_executable(test_sfx_asm_export
    sfx_asm_export_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/sfxbeep/SfxAsmExport.cpp
    ${CMAKE_SOURCE_DIR}/src/sfxbeep/SfxModel.cpp
    ${CMAKE_SOURCE_DIR}/src/sfxbeep/SfxPulse.cpp
)
target_include_directories(test_sfx_asm_export PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME sfx_asm_export_smoke COMMAND test_sfx_asm_export)
set_tests_properties(sfx_asm_export_smoke PROPERTIES TIMEOUT 5)

# -- SID tracker data-layer smoke test ----------------------------------------
# Pins the SID song model + SongModel<->ca65 round-trip (formatSongAsm /
# parseSongAsm) in exactly the dev/lib/sid table format sid_player.asm plays,
# plus noteName. No GL/ImGui/emulator dependency; the SID tracker's data layer.
add_executable(test_sid_song_asm_export
    sid_song_asm_export_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/sidtrack/SidSongAsmExport.cpp
    ${CMAKE_SOURCE_DIR}/src/sidtrack/SongModel.cpp
    ${CMAKE_SOURCE_DIR}/src/sidtrack/SidVoice.cpp
)
target_include_directories(test_sid_song_asm_export PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME sid_song_asm_export_smoke COMMAND test_sid_song_asm_export)
set_tests_properties(sid_song_asm_export_smoke PROPERTIES TIMEOUT 5)

# -- TMS9918 image-import smoke test ------------------------------------------
# Pins the Cam16 metric + the TmsConvert image→VRAM pipeline (tmspaint::
# imageToTmsVram) cross-checked against the real TMS9918 renderer: solid-palette-
# colour round-trips, the 2-colours-per-8×1-cell Graphics II constraint, the
# Multicolor nearest-colour path, and letterbox bars. No GL/ImGui/stb dependency
# (calls the converter directly with synthetic RGBA, like hgr_convert_smoke).
add_executable(test_tms_convert
    tms_convert_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/tmspaint/TmsConvert.cpp
    ${CMAKE_SOURCE_DIR}/src/tmspaint/TmsPaintModel.cpp
    ${CMAKE_SOURCE_DIR}/src/hgrpaint/Cam16.cpp
    ${CMAKE_SOURCE_DIR}/src/TMS9918.cpp
    ${CMAKE_SOURCE_DIR}/src/SnapshotIO.cpp
)
target_include_directories(test_tms_convert PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
    ${CMAKE_SOURCE_DIR}/src/tmspaint
    ${CMAKE_SOURCE_DIR}/src/hgrpaint)
add_test(NAME tms_convert_smoke COMMAND test_tms_convert)
set_tests_properties(tms_convert_smoke PROPERTIES TIMEOUT 15)

# -- TMS9918A sprite-engine status-flag test ----------------------------------
# Self-contained: TMS9918 only. Pins per-VBLANK sticky bits 5 (collision)
# and 6 (5S overflow + index in low 5 bits) — none were set before this
# test landed. Includes the "color=0 sprite still collides" rule and the
# sticky-until-readControl behaviour.
endif()  # POM1_DEVTOOLS

add_executable(test_tms9918_sprite_status
    tms9918_sprite_status_test.cpp
    ${CMAKE_SOURCE_DIR}/src/TMS9918.cpp
    ${CMAKE_SOURCE_DIR}/src/SnapshotIO.cpp
)
target_include_directories(test_tms9918_sprite_status PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)

add_test(NAME tms9918_sprite_status COMMAND test_tms9918_sprite_status)
set_tests_properties(tms9918_sprite_status PROPERTIES TIMEOUT 5)

# -- TMS9918A Silicon Strict runtime-toggle test ------------------------------
# Pins the Hardware menu / CLI toggle behaviour: setSiliconStrictMode(true|false)
# must transition cleanly without a chip reset, so an A/B comparison against
# real silicon (the typical Galaga-via-CodeTank workflow) works live. Static
# strict-mode drop is already covered by tms9918_sprite_status T8; this test
# exists for the toggle delta only.
add_executable(test_tms9918_silicon_strict_runtime
    tms9918_silicon_strict_runtime_test.cpp
    ${CMAKE_SOURCE_DIR}/src/TMS9918.cpp
    ${CMAKE_SOURCE_DIR}/src/SnapshotIO.cpp
)
target_include_directories(test_tms9918_silicon_strict_runtime PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)

add_test(NAME tms9918_silicon_strict_runtime
         COMMAND test_tms9918_silicon_strict_runtime)
set_tests_properties(tms9918_silicon_strict_runtime PROPERTIES TIMEOUT 5)

# -- TMS9918A Per-scanline sprite scan + overscan + 59.94 Hz test -------------
# Pins silicon-correct timing of statusReg bits 5/6/0..4 implemented via
# scanSpritesForLine (line-major port of openMSX SpriteChecker::checkSprites1):
#   - Bug N°5: collision/5S armed when raster crosses the offending line.
#   - Bug N°6: bits 0..4 reflect last-sprite-walked when no overflow.
#   - Bug N°10: 5S raster split works (mid-frame effects).
#   - Bug N°4: collision detected in overscan zone [-32, 288).
#   - Bug N°11: kCyclesPerFrame matches 59.94 Hz NTSC (17073).
add_executable(test_tms9918_per_scanline
    tms9918_per_scanline_test.cpp
    ${CMAKE_SOURCE_DIR}/src/TMS9918.cpp
    ${CMAKE_SOURCE_DIR}/src/SnapshotIO.cpp
)
target_include_directories(test_tms9918_per_scanline PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)

add_test(NAME tms9918_per_scanline COMMAND test_tms9918_per_scanline)
set_tests_properties(tms9918_per_scanline PROPERTIES TIMEOUT 5)

# -- TMS9918A advanced silicon-fidelity edge cases ---------------------------
# Direct API-level coverage for behaviours documented in sketchs/doc/Programming_TMS9918.md
# but not previously locked-in by ctest:
#   - Bug N°8 isIllegalModeRegs detector (M1+M2/M1+M3/M2+M3/all triple)
#   - Bug N°5 $D0 mid-SAT terminator stops scan
#   - color-0 sprite counts in 5S overflow (Nouspikel)
#   - Sprite Y wraparound (yRaw > $D0 ⇒ negative line)
#   - Bug N°4 overscan collision range [-32, kScreenWidth+32)
#   - Bug N°6 last-sprite-walked encoded in status bits 0..4
#   - Nouspikel "5S latches first occurrence top→bottom"
#   - Status sticky-on-read (bits 5/6/7 cleared by readControl)
add_executable(test_tms9918_advanced_silicium
    tms9918_advanced_silicium_test.cpp
    ${CMAKE_SOURCE_DIR}/src/TMS9918.cpp
    ${CMAKE_SOURCE_DIR}/src/SnapshotIO.cpp
)
target_include_directories(test_tms9918_advanced_silicium PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)

add_test(NAME tms9918_advanced_silicium COMMAND test_tms9918_advanced_silicium)
set_tests_properties(tms9918_advanced_silicium PROPERTIES TIMEOUT 5)

# -- CodeTank ↔ TMS9918 daughterboard dependency test -------------------------
# Memory-level integration test: enabling CodeTank auto-plugs TMS9918,
# disabling TMS9918 cascade-unplugs CodeTank, and disabling CodeTank does
# NOT touch TMS9918. Pins the real-hardware "CodeTank is a daughterboard"
# invariant inside Memory::set{TMS9918,CodeTank}Enabled.
add_executable(test_codetank_tms9918_dependency
    codetank_tms9918_dependency_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_codetank_tms9918_dependency PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_codetank_tms9918_dependency PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_codetank_tms9918_dependency PRIVATE ws2_32)
endif()

add_test(NAME codetank_tms9918_dependency
         COMMAND test_codetank_tms9918_dependency
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(codetank_tms9918_dependency PROPERTIES TIMEOUT 10)

# -- Snapshot save/load round-trip test ---------------------------------------
# Validates Memory::saveSnapshot / loadSnapshot end-to-end: file magic +
# version, user-area RAM round-trip, card-enabled flags round-trip on PR-40
# and GT-6144. Pin for any change to SnapshotIO format or Memory snapshot
# orchestration.
add_executable(test_snapshot_smoke
    snapshot_smoke_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_snapshot_smoke PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_snapshot_smoke PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_snapshot_smoke PRIVATE ws2_32)
endif()

add_test(NAME snapshot_smoke
         COMMAND test_snapshot_smoke
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(snapshot_smoke PROPERTIES TIMEOUT 10)

# -- Wozmon-hex multi-zone load test ------------------------------------------
# Pin Memory::loadHexDump for dumps that span disjoint memory zones (a
# dual-bank `.txt` with a $0280 lo block and an $E000 hi block). The merge
# logic that joins "...00" + "E000:" across the line boundary into a
# "merged data+address" token (see Memory.cpp loadHexDump) is the
# load-bearing piece — if it regresses, only the lo block loads and the
# upper bank silently drops on the floor. The user reported exactly this
# symptom on 2026-04-30; this test ensures it can't regress unnoticed.
add_executable(test_hex_dump_multi_zone
    hex_dump_multi_zone_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_hex_dump_multi_zone PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_hex_dump_multi_zone PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_hex_dump_multi_zone PRIVATE ws2_32)
endif()

add_test(NAME hex_dump_multi_zone
         COMMAND test_hex_dump_multi_zone
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(hex_dump_multi_zone PROPERTIES TIMEOUT 5)

# hex_dump_extension_smoke -- which file extensions route to the Wozmon-hex
# parser (.txt/.hex/.apl/.mon, src/HexDumpFile.h). Pins Uncle Bernie's canonical
# .APL name against the regression where it fell through to the raw binary
# loader, and pins .tur as REJECTED (different container, compressed payload).
add_executable(test_hex_dump_extension
    hex_dump_extension_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_hex_dump_extension PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_hex_dump_extension PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_hex_dump_extension PRIVATE ws2_32)
endif()

add_test(NAME hex_dump_extension_smoke
         COMMAND test_hex_dump_extension
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(hex_dump_extension_smoke PROPERTIES TIMEOUT 5)

# hex_dump_turbotype_smoke -- load a real .TUR (Uncle Bernie's TurboType) and let
# the file's OWN CRC-CCITT checker validate the injected image on the emulated
# 6502. Pins the 'X' end-marker branch, which used to eat the run address.
add_executable(test_hex_dump_turbotype
    hex_dump_turbotype_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_hex_dump_turbotype PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_hex_dump_turbotype PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_hex_dump_turbotype PRIVATE ws2_32)
endif()

add_test(NAME hex_dump_turbotype_smoke
         COMMAND test_hex_dump_turbotype
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(hex_dump_turbotype_smoke PROPERTIES TIMEOUT 30)

# intel_hex_smoke -- ".hex" is published in two mutually unintelligible dialects.
# Pins that Intel HEX is detected by the file's SHAPE (src/IntelHexFile.h) rather
# than by its extension, that a WOZMON dump named ".hex" keeps the legacy parser
# byte for byte, and that a malformed Intel HEX is refused instead of being
# silently reinterpreted as WOZMON data (which wrote record headers into RAM).
add_executable(test_intel_hex
    intel_hex_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_intel_hex PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_intel_hex PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_intel_hex PRIVATE ws2_32)
endif()

add_test(NAME intel_hex_smoke
         COMMAND test_intel_hex
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(intel_hex_smoke PROPERTIES TIMEOUT 5)

# woz_backspace_smoke -- github #38: the Apple-1 has no destructive backspace.
# Its display is a shift register that cannot un-shift a cell, so the Woz
# Monitor ECHOes '_' ($DF) and merely DEYs the input index -- the character
# leaves the line buffer while the screen keeps the underscore. Pins both
# halves against the real ROM; the host Backspace key maps to '_' for this.
add_executable(test_woz_backspace
    woz_backspace_smoke_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_woz_backspace PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_woz_backspace PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_woz_backspace PRIVATE ws2_32)
endif()

add_test(NAME woz_backspace_smoke
         COMMAND test_woz_backspace
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(woz_backspace_smoke PROPERTIES TIMEOUT 10)

# pia_ddr_smoke -- the PIA 6821's register banking ($D010-$D013): with a port's
# control-register bit 2 clear, the data address IS the data direction register.
# Uncle Bernie's Codebreaker probes DDRB to detect emulators and POM1 failed it.
# Also pins the seeded post-reset state that keeps direct-jump entry paths
# (--run, DevBench, jumpTo) able to print at all.
add_executable(test_pia_ddr
    pia_ddr_smoke_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_pia_ddr PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_pia_ddr PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_pia_ddr PRIVATE ws2_32)
endif()

add_test(NAME pia_ddr_smoke
         COMMAND test_pia_ddr
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(pia_ddr_smoke PROPERTIES TIMEOUT 10)

# measured_cpu_rate_smoke -- the status bar's MEASURED clock rate
# (EmulationController::getMeasuredCpuHz) as opposed to the pacer's target.
# Wall-clock based, so the bands are loose; they only separate "measured" from
# "target" and from the burst-rate bug (charging elapsed time only to the slices
# that ran the CPU, which reads x1 as tens of MHz). The only test linking
# EmulationController.cpp, hence the extra sources. It also alternates SID and
# Juke-Box configurations 32 times while the real emulation thread runs,
# asserting every published snapshot is a complete topology.
add_executable(test_measured_cpu_rate
    measured_cpu_rate_test.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_State.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_Machine.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_Cards.cpp
    ${CMAKE_SOURCE_DIR}/src/RewindBuffer.cpp
    ${CMAKE_SOURCE_DIR}/src/SnapshotPublisher.cpp
    ${CMAKE_SOURCE_DIR}/src/KeyboardController.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_measured_cpu_rate PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_measured_cpu_rate PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_measured_cpu_rate PRIVATE ws2_32)
endif()

add_test(NAME measured_cpu_rate_smoke
         COMMAND test_measured_cpu_rate
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(measured_cpu_rate_smoke PROPERTIES TIMEOUT 30)

# deterministic_run_smoke -- a Deterministic controller ends in the same state
# after the same calls however long the host sleeps between them; a Live one,
# the control, does not. The headless driver builds cycle-bounded runs this
# way, so --dump-after-cycles N means N cycles on any host, at any load.
add_executable(test_deterministic_run
    deterministic_run_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_State.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_Machine.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_Cards.cpp
    ${CMAKE_SOURCE_DIR}/src/RewindBuffer.cpp
    ${CMAKE_SOURCE_DIR}/src/SnapshotPublisher.cpp
    ${CMAKE_SOURCE_DIR}/src/KeyboardController.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_deterministic_run PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_deterministic_run PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_deterministic_run PRIVATE ws2_32)
endif()
add_test(NAME deterministic_run_smoke
         COMMAND test_deterministic_run
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(deterministic_run_smoke PROPERTIES TIMEOUT 30)

# debug_seams_smoke -- the debugger's three pure seams: DebugSession.h
# (breakpoints with owners, conditions and pass counts; the resume amnesty and
# its interrupt-at-the-boundary case; watch values; profile; history),
# WatchList.h and DisasmListing.h. No CPU, no UI.
add_executable(test_debug_seams debug_seams_smoke_test.cpp)
target_include_directories(test_debug_seams PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME debug_seams_smoke COMMAND test_debug_seams WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(debug_seams_smoke PROPERTIES TIMEOUT 10)

# debugger_steps_smoke -- the same debugger against the real 6502, through the
# controller's one structured command: Step Over and Step Out on a routine that
# returns past inline data (the old "run until PC+3" never came back), owned
# breakpoints, a watchpoint with a value, the profile, and one step run by the
# emulation thread itself.
add_executable(test_debugger_steps
    debugger_steps_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_State.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_Machine.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_Cards.cpp
    ${CMAKE_SOURCE_DIR}/src/RewindBuffer.cpp
    ${CMAKE_SOURCE_DIR}/src/SnapshotPublisher.cpp
    ${CMAKE_SOURCE_DIR}/src/KeyboardController.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_debugger_steps PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_debugger_steps PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_debugger_steps PRIVATE ws2_32)
endif()
add_test(NAME debugger_steps_smoke COMMAND test_debugger_steps WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(debugger_steps_smoke PROPERTIES TIMEOUT 30)

# input_movie_smoke -- an input movie recorded on a live machine (DRAM refresh
# on, keys typed in real time) replays to the same state on a live and on a
# deterministic machine, cycle for cycle, and a tampered one reports Diverged.
# Issue #40's foundation.
add_executable(test_input_movie
    input_movie_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_State.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_Machine.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_Cards.cpp
    ${CMAKE_SOURCE_DIR}/src/RewindBuffer.cpp
    ${CMAKE_SOURCE_DIR}/src/SnapshotPublisher.cpp
    ${CMAKE_SOURCE_DIR}/src/KeyboardController.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_input_movie PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_input_movie PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_input_movie PRIVATE ws2_32)
endif()
# It also leaves three movies in movie_fixtures/ for movie_play_cli below.
set(POM1_MOVIE_FIXTURES "${CMAKE_CURRENT_BINARY_DIR}/movie_fixtures")
file(MAKE_DIRECTORY "${POM1_MOVIE_FIXTURES}")
add_test(NAME input_movie_smoke
         COMMAND test_input_movie "${POM1_MOVIE_FIXTURES}"
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(input_movie_smoke PROPERTIES TIMEOUT 60
                     FIXTURES_SETUP input_movies)

# rom_swap_reset_smoke -- a card transaction that rewrites $E000-$FFFF must
# re-vector through RESET before the CPU resumes. Without it the program counter
# is an offset into the ROM that was just replaced, and the new image decodes
# from the wrong instruction boundary: preset 6 (Krusader) fell into its own BRK
# handler and printed a register dump instead of its prompt, ~2 nightly TSan runs
# in 3, because how far the provisional monitor had run is WALL-CLOCK dependent.
# The control half matters as much: a transaction that rewrites no ROM must leave
# the program counter exactly where it was.
add_executable(test_rom_swap_reset
    rom_swap_reset_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_State.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_Machine.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_Cards.cpp
    ${CMAKE_SOURCE_DIR}/src/RewindBuffer.cpp
    ${CMAKE_SOURCE_DIR}/src/SnapshotPublisher.cpp
    ${CMAKE_SOURCE_DIR}/src/KeyboardController.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_rom_swap_reset PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_rom_swap_reset PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_rom_swap_reset PRIVATE ws2_32)
endif()

add_test(NAME rom_swap_reset_smoke
         COMMAND test_rom_swap_reset
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(rom_swap_reset_smoke PROPERTIES TIMEOUT 60)

# Production concurrency triangle: the controller's real emulation producer,
# a snapshot/render consumer and the lock-free audio mixer callback. Hardware
# audio stays disabled, so the synthetic callback is the sole ring consumer.
add_executable(test_concurrent_frontends
    concurrent_frontends_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_State.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_Machine.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_Cards.cpp
    ${CMAKE_SOURCE_DIR}/src/RewindBuffer.cpp
    ${CMAKE_SOURCE_DIR}/src/SnapshotPublisher.cpp
    ${CMAKE_SOURCE_DIR}/src/KeyboardController.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_concurrent_frontends PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_concurrent_frontends PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_concurrent_frontends PRIVATE ws2_32)
endif()
add_test(NAME concurrent_frontends_smoke COMMAND test_concurrent_frontends)
# REPEAT UNTIL_PASS:3 — this test measures WALL-CLOCK lock hold and wait times,
# so a shared CI runner can blow its bounds without anything being wrong. Seen
# on GitHub's Linux runner in septembre 2026: state-hold 279 ms against a 100 ms
# gate and state-wait 9.3 s against a 5 s one, on a commit that touched nothing
# in the lock path, with the same commit passing on the next run and `main`
# green twenty minutes earlier.
#
# The retry is the honest fix rather than raising the bounds. The bounds are
# what the test is FOR — 100 ms is the point at which a held stateMutex parks
# the audio callback and the render thread, and CLAUDE.md records that it caught
# exactly that when the SID chip was first built inside the lock. Relaxing them
# to survive a noisy runner would keep the test green and stop it meaning
# anything; three independent failures still fail the job, and a real regression
# does not pass one run in three.
#
# It matters beyond CI hygiene: a newcomer whose first pull request goes red on
# an unrelated flake concludes they broke something. That is a contribution
# barrier, so it is documented in CONTRIBUTING.md too.
#
# RUN_SERIAL — the retry cannot beat ctest's OWN load. Under `ctest -j8` on an
# 8-core Mac (novembre 2026) all three attempts landed inside the same saturated
# window and failed at state-hold 109-129 ms. Instrumenting unlock() named the
# holders: applyCardConfiguration at 40-113 ms, and writeMemory() — a ONE-BYTE
# poke — at 109 ms. No work explains that; the holding thread was preempted by
# the seven other test processes sharing the cores. A wall-clock gate measures
# the host unless it has the host, so this test runs alone (~0.5 s of serial
# time). The bounds stay where they are.
set_tests_properties(concurrent_frontends_smoke PROPERTIES
    TIMEOUT 30
    REPEAT UNTIL_PASS:3
    RUN_SERIAL TRUE
    LABELS "concurrency;audio")

# msbasic_smoke -- Microsoft BASIC 6502 on the Apple-1 ($E000, shares the window
# with Integer BASIC). Boots the shipped ROM on the emulated 6502 and asks it to
# divide, which no checksum can do: it proves the image is a working interpreter
# with floating point, not just bytes that hash correctly.
add_executable(test_msbasic
    msbasic_smoke_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_msbasic PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_msbasic PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_msbasic PRIVATE ws2_32)
endif()

add_test(NAME msbasic_smoke
         COMMAND test_msbasic
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(msbasic_smoke PROPERTIES TIMEOUT 60)

# ehbasic_smoke -- Lee Davison's Enhanced 6502 BASIC at $5000, flashed into RAM.
# The Apple-1 port is POM1's own (dev/ehbasic/), so there is no published image
# to diff against: running the interpreter IS the verification. Also asserts the
# licence string EhBASIC requires of any distributed binary.
add_executable(test_ehbasic
    ehbasic_smoke_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_ehbasic PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_ehbasic PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_ehbasic PRIVATE ws2_32)
endif()

add_test(NAME ehbasic_smoke
         COMMAND test_ehbasic
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(ehbasic_smoke PROPERTIES TIMEOUT 60)

# -- M6502 PC-matched breakpoint smoke test -----------------------------------
# Pins the M6502 single-PC breakpoint added with --break <addr> (CLI verb).
# Halt-before-instruction semantics, clearBreakpoint resume, manual step-over,
# hardReset disarm, and the no-breakpoint sanity path. Self-contained — same
# core source set Klaus uses (Memory's unique_ptr peripherals link
# transitively through their headers).
add_executable(test_cpu_breakpoint
    cpu_breakpoint_smoke_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_cpu_breakpoint PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_cpu_breakpoint PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_cpu_breakpoint PRIVATE ws2_32)
endif()

add_test(NAME cpu_breakpoint_smoke COMMAND test_cpu_breakpoint)
set_tests_properties(cpu_breakpoint_smoke PROPERTIES TIMEOUT 5)

# -- Memory watchpoint smoke test ---------------------------------------------
# Pins read/write watch detection on the memRead/memWrite hot path and the
# M6502 run-loop halt-after-access semantics. Same core source set as Klaus.
add_executable(test_watchpoint
    watchpoint_smoke_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_watchpoint PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_watchpoint PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_watchpoint PRIVATE ws2_32)
endif()

add_test(NAME watchpoint_smoke COMMAND test_watchpoint)
set_tests_properties(watchpoint_smoke PROPERTIES TIMEOUT 5)

# -- IEC snapshot v2 round-trip ------------------------------------------------
# Pins the IEC daughterboard payload through saveSnapshot/loadSnapshot:
# kFlagIECCard (bit 15) + cascade kFlagMicroSD + Drive1541 error channel
# survives across save/load.
add_executable(test_iec_snapshot
    iec_snapshot_smoke_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_iec_snapshot PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_iec_snapshot PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_iec_snapshot PRIVATE ws2_32)
endif()
add_test(NAME iec_snapshot_smoke COMMAND test_iec_snapshot)
set_tests_properties(iec_snapshot_smoke PROPERTIES TIMEOUT 5)

# -- IECBus wired-AND smoke ----------------------------------------------------
# Pins the open-collector model used by the P-LAB IEC daughterboard. Two
# pullers (host + drive) per line; bus is HIGH only when both released.
add_executable(test_iec_bus_wired_and
    iec_bus_wired_and_smoke_test.cpp
)
target_include_directories(test_iec_bus_wired_and PRIVATE ${CMAKE_SOURCE_DIR}/src)

add_test(NAME iec_bus_wired_and_smoke COMMAND test_iec_bus_wired_and)
set_tests_properties(iec_bus_wired_and_smoke PROPERTIES TIMEOUT 5)

# -- Drive1541 @ERR status-channel smoke --------------------------------------
# Pins the error/status channel read: each @ERR (LISTEN/TALK/TKSA $6F, per the
# SD OS kernal_err.lm ACPTR/ECHO loop) restarts the status from byte 0, so a
# read interrupted before EOI does not replay a truncated status; a complete
# read reverts the channel to "00, OK,00,00".
add_executable(test_iec_error_channel
    iec_error_channel_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/Drive1541.cpp
    ${CMAKE_SOURCE_DIR}/src/D64Image.cpp
    ${CMAKE_SOURCE_DIR}/src/SnapshotIO.cpp
)
target_include_directories(test_iec_error_channel PRIVATE ${CMAKE_SOURCE_DIR}/src)

add_test(NAME iec_error_channel_smoke COMMAND test_iec_error_channel)
set_tests_properties(iec_error_channel_smoke PROPERTIES TIMEOUT 5)

# -- State-rewind ring buffer smoke -------------------------------------------
# Pins pom1::RewindBuffer: synthetic-blob delta round-trip (COPY/FULL/CHUNKED
# section deltas, keyframe-boundary replay, budget eviction, truncateAfter)
# plus an end-to-end Memory::saveSnapshotToBuffer → reconstruct →
# loadSnapshotFromBuffer round-trip. Needs the full Memory+peripheral core
# because the end-to-end case instantiates Memory.
add_executable(test_rewind_buffer
    rewind_buffer_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/RewindBuffer.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_rewind_buffer PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_rewind_buffer PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_rewind_buffer PRIVATE ws2_32)
endif()

add_test(NAME rewind_buffer_smoke
         COMMAND test_rewind_buffer
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(rewind_buffer_smoke PROPERTIES TIMEOUT 10)

# -- D64 fixture maker (executable, not a test) -------------------------------
# Generates disks/iec/fixture.d64 for the telnet harness. Run as a
# build-time tool: `make make_iec_fixture && ./tools/make_iec_fixture out.d64`.
add_executable(make_iec_fixture
    ${CMAKE_SOURCE_DIR}/tools/make_iec_fixture.cpp
    ${CMAKE_SOURCE_DIR}/src/D64Image.cpp
)
target_include_directories(make_iec_fixture PRIVATE ${CMAKE_SOURCE_DIR}/src)
set_target_properties(make_iec_fixture PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tools")

# -- D64Image smoke ------------------------------------------------------------
# Pins the Commodore 1541 disk-image parser used by the P-LAB IEC daughterboard.
# Geometry (35 tracks, 21/19/18/17 sectors), wildcard match, format() →
# writeFile → readFile → deleteFile round-trip, and a save/mount round-trip
# verifying disk persistence on the host filesystem.
add_executable(test_d64_parse
    d64_parse_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/D64Image.cpp
)
target_include_directories(test_d64_parse PRIVATE ${CMAKE_SOURCE_DIR}/src)

add_test(NAME d64_parse_smoke COMMAND test_d64_parse)
set_tests_properties(d64_parse_smoke PROPERTIES TIMEOUT 5)

# ── LockOrder — the documented mutex order, now enforced ─────────────────────
# Header-only (src/LockOrder.h). Forks a child per inversion and reaps SIGABRT,
# so the test proves the checker FIRES rather than merely that it compiles — and
# carries a control case, because a checker that aborts on everything would
# otherwise pass every assertion.
add_executable(test_lock_order lock_order_smoke_test.cpp)
target_include_directories(test_lock_order PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME lock_order_smoke COMMAND test_lock_order)
set_tests_properties(lock_order_smoke PROPERTIES TIMEOUT 15)

# ── BeamClock — shared cycle→(line,x) raster-beam mapping (Étape 3) ───────────
# Header-only (src/BeamClock.h); pins the TMS9918 beam/CPU sync geometry.
add_executable(test_beam_clock beam_clock_smoke.cpp)
target_include_directories(test_beam_clock PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME beam_clock_smoke COMMAND test_beam_clock)
set_tests_properties(beam_clock_smoke PROPERTIES TIMEOUT 5)

# ── Graphics golden-image regression (headless --dump-*-frame) ───────────────
# Renders the GEN2 HGR test card with no display and compares the captured PNG
# (sha256) to a committed golden. Deterministic via --dump-after-cycles (a host-
# independent point in emulated time). Skips (77) when Python3 or the POM1 binary
# is unavailable. Frozen fixtures + regen instructions: tests/gfx/. See doc/CLI.md.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_FOUND)
    add_test(NAME gfx_regress_gen2_testcard
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/tools/test_gfx_regress.py"
                     --pom1 "$<TARGET_FILE:pom1_imgui>"
                     --card gen2 --preset 11
                     --load "0xE000:${CMAKE_SOURCE_DIR}/tests/gfx/hgr_testcard.bin"
                     --run 0xE000 --after-cycles 2000000
                     --golden "${CMAKE_SOURCE_DIR}/tests/gfx/hgr_testcard_gen2.png"
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    # THIS IS THE FIRST TEST IN THE SUITE THAT EXECUTES THE POM1 BINARY — the
    # seven `--pom1` sites all come after it — so it absorbs the whole cold
    # start of a freshly linked executable, which on Windows means the
    # on-first-execute virus scan plus paging the exe and its DLLs off disk.
    # That cost is charged to whichever test runs first, and it happens to be
    # the one measuring a 1 s capture.
    #
    # Measured over 24 Windows CI jobs: 20 between 1.1 s and 2.2 s, then 5.7 s,
    # 8.5 s, 9.3 s and one past 61 s — one job in six. The 5.7 s is the first
    # reading taken after the harness started printing its duration on a PASS,
    # which is how quickly an invisible distribution becomes an obvious one.
    # The tail belongs to this test alone — `headless_preset_matrix` launches POM1 thirteen more times right
    # behind it and never shows it. At 60 s this had the TIGHTEST budget of any
    # POM1-launching test (the others carry 120 to 600) while being the one
    # paying for all of them; 120 s puts it in line with its neighbours.
    #
    # It sits ABOVE the harness's own --timeout (90 s) so the harness fires
    # first: it is the only one of the two that can print what POM1 said and
    # reap the child. ctest's remains the backstop for a python that wedges.
    set_tests_properties(gfx_regress_gen2_testcard PROPERTIES
                         TIMEOUT 120 SKIP_RETURN_CODE 77)

    # ── text_frame_dump — the Apple-1 text screen, with no window ────────────
    # --dump-text-frame rasterises the headless machine's terminal (the same
    # pom1::Apple1Terminal the desktop screen draws) to 280x192 after a counted
    # number of cycles: the bare Apple-1 parked at the Monitor prompt. The hash
    # is the picture; it moves when the charmap, the rasteriser or the boot does.
    add_test(NAME text_frame_dump
             COMMAND "$<TARGET_FILE:pom1_imgui>" --preset 3
                     --dump-text-frame "${CMAKE_BINARY_DIR}/text_frame_dump.png"
                     --dump-after-cycles 3000000
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(text_frame_dump PROPERTIES TIMEOUT 60
                         PASS_REGULAR_EXPRESSION "TEXT frame 280x192 hash=0x22e6dc24c3ced536")

    # ── headless_trace — every instruction of a counted run, to a file ───────
    # --trace queues in the debug session and the headless driver drains
    # between its runs. 2000 cycles of the Monitor's boot: the count of lines
    # written is reported, and must not be zero.
    add_test(NAME headless_trace
             COMMAND "$<TARGET_FILE:pom1_imgui>" --headless --preset 3
                     --trace "${CMAKE_BINARY_DIR}/headless_trace.txt"
                     --exit-after-cycles 2000
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(headless_trace PROPERTIES TIMEOUT 60
                         PASS_REGULAR_EXPRESSION "--trace: [1-9][0-9]+ instructions written")

    # ── headless_preset_matrix — boot every preset with no display ────────────
    # The widest test in the suite for its cost: every preset first runs a
    # loaded three-byte loop for exactly one cycle with zero UI frames, then
    # boots for 2M cycles and must park in the Woz Monitor ($FF00-$FFFF).
    # A second discovered axis tries every card absent from every preset:
    # accepted combinations execute the first-cycle probe; strict conflicts
    # must be rejected before mutation. Fantasy presets remain permissive.
    # Covers applyHeadlessConfig's full card fan-out (RAM profile, jumpers, plug
    # cascades, Parmigiani evictions, every card's reset + bus registration) —
    # the path that breaks when a card is added, and which no unit test reached
    # before (46 of 109 TUs entered no test binary, August 2026).
    add_test(NAME headless_preset_matrix
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/tools/test_headless_presets.py"
                     --pom1 "$<TARGET_FILE:pom1_imgui>" --verbose
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(headless_preset_matrix PROPERTIES
                         TIMEOUT 300 SKIP_RETURN_CODE 77)

    # ── movie_play_cli — headless replay of an input movie (issue #40) ───────
    # --movie-play exits 0 on a verified replay, 1 on a divergence, 2 on an
    # unreadable movie; --movie-frames writes one PNG per video frame. The
    # movies are input_movie_smoke's (a re-recorded one, a tampered copy, one
    # on a GEN2 machine), so this runs after it.
    add_test(NAME movie_play_cli
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/tools/test_movie_play.py"
                     --pom1 "$<TARGET_FILE:pom1_imgui>"
                     --movies "${POM1_MOVIE_FIXTURES}"
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(movie_play_cli PROPERTIES
                         TIMEOUT 120 SKIP_RETURN_CODE 77
                         FIXTURES_REQUIRED input_movies)

    # ── ui_heatmap — the GUI driven like a user, checked like a test ────────
    # Starts the real POM1 window with the Memory Heatmap open and performs
    # every gesture it offers through --ui-script (tools/pom1_ui.py), asserting
    # on the state the window publishes (src/UiProbe.h) and on the files it
    # writes: 80 assertions, no pixel compared. Needs a display: with none the
    # window never comes up and the test SKIPS (77) — it fails only on a wrong
    # answer. Its work directory is two levels under the build tree, so POM1's
    # resource search still reaches the repository and no ini of the
    # developer's own is touched.
    add_test(NAME ui_heatmap
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/tools/test_ui_heatmap.py"
                     "$<TARGET_FILE:pom1_imgui>"
                     "${CMAKE_BINARY_DIR}/ui_test_work/heatmap"
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(ui_heatmap PROPERTIES
                         TIMEOUT 240 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE)

    # ── ui_debugger — the CPU Debug Console's command row, in the real window ─
    # Stop, Step, Step Over, a refused Run Back, Run; and --source-map feeding
    # the listing. Same harness and same skip rule as ui_heatmap.
    add_test(NAME ui_debugger
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/tools/test_ui_debugger.py"
                     "$<TARGET_FILE:pom1_imgui>"
                     "${CMAKE_BINARY_DIR}/ui_test_work/debugger"
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(ui_debugger PROPERTIES
                         TIMEOUT 240 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE)

    # ── ui_layouts — Settings > Layouts in the real window ──────────────────
    # Save the arrangement, close a window, apply it back, flip with Previous
    # layout, forget. Same harness and same skip rule as ui_heatmap.
    add_test(NAME ui_layouts
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/tools/test_ui_layouts.py"
                     "$<TARGET_FILE:pom1_imgui>"
                     "${CMAKE_BINARY_DIR}/ui_test_work/layouts"
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(ui_layouts PROPERTIES
                         TIMEOUT 240 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE)

    # ── bbs_autodial — software/NET auto-dial against a local fake BBS ───────
    # Offline end to end: the shipped WOZMON dumps still load at $0280 and still
    # carry a NUL-terminated ATDT string, then the same program — with only its
    # dial target rewritten to a listener the harness owns on 127.0.0.1 — is run
    # on a headless POM1 and must reach the ACIA at $B000, connect exactly once
    # and display CONNECT. Guards the chain the user sees; the commit-with-
    # nothing-staged decision that broke it lives in the UI and is pinned by
    # staged_card_configuration_smoke instead.
    add_test(NAME bbs_autodial
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/tools/test_bbs_autodial.py"
                     --pom1 "$<TARGET_FILE:pom1_imgui>"
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(bbs_autodial PROPERTIES
                         TIMEOUT 120 SKIP_RETURN_CODE 77)

    # ── preset_file_boot — a machine POM1 does not ship, booted ──────────────
    # The end-to-end half of the external preset format: preset_file_smoke
    # proves the parser turns text into the right MachineConfig, this proves the
    # emulator then BOOTS it and that a bad description boots nothing at all.
    # Also the first test where both halves of TODO.md's "d'application à
    # plateforme" meet — the machine is DEFINED from outside (--preset-file) and
    # DRIVEN from outside (--cmd-port).
    add_test(NAME preset_file_boot
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/tools/test_preset_file_boot.py"
                     --pom1 "$<TARGET_FILE:pom1_imgui>"
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(preset_file_boot PROPERTIES
                         TIMEOUT 240 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE)

    # ── The seven card harnesses, over the scripting control channel ─────────
    # These were `tools/test_*_telnet.py`: good tests — the SD CARD OS command
    # set, the IEC bus, the Juke-Box Program Manager, CFFA1, LOGO, the ACI tape
    # round-trip — that never ran. Each hardcoded the Terminal Card's port 6502
    # (so they fought any POM1 the developer had open, and each other), none
    # passed --headless, three expected the operator to have launched POM1 by
    # hand, and between them they carried forty time.sleep() calls standing in
    # for "has the machine got there yet?". `--cmd-port` (src/CommandPort.h)
    # closes all four: a free port per run, a connection that IS the readiness
    # handshake, and `expect` blocking on the emulated display.
    #
    # emulator lane, deliberately: their subject is card firmware on the
    # emulated machine. None compiles a devtools source and none drives cc65.
    #
    # Each skips with 77 when its fixture is absent (the .d64, the CodeTank
    # ROM, the ProDOS image, the Juke-Box ROM, the cassette).
    foreach(harness_spec
            "iec_daughterboard;test_iec_telnet.py;120"
            "logo_interpreter;test_logo_telnet.py;120"
            "sdcard_subdir_navigation;test_sdcard_subdir_navigation_telnet.py;120"
            "cffa1_compactflash;test_cffa1_telnet.py;180"
            "aci_cassette_roundtrip;test_aci_telnet.py;300"
            "jukebox_program_manager;test_jukebox_telnet.py;240"
            "sdcard_os_commands;test_sdcard_os_telnet.py;300")
        list(GET harness_spec 0 harness_name)
        list(GET harness_spec 1 harness_script)
        list(GET harness_spec 2 harness_timeout)
        add_test(NAME ${harness_name}
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_SOURCE_DIR}/tools/${harness_script}"
                         --pom1 "$<TARGET_FILE:pom1_imgui>"
                 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
        set_tests_properties(${harness_name} PROPERTIES
                             TIMEOUT ${harness_timeout} SKIP_RETURN_CODE 77
                             RUN_SERIAL TRUE)
    endforeach()

    # ── size_report_smoke — tools/size_report.py + the DevBench archive link ──
    # Devtools: its subject is the DevBench link model, so an emulator-only
    # build does not declare it (see the POM1_DEVTOOLS blocks above).
    if(POM1_DEVTOOLS)
    # Rebuilds the gen2c runtime archive from dev/bench/gen2c.json (pins the
    # spec: every listed source must exist and compile), links a text-only
    # program against it with a verbose map, then asserts dead-strip (unused
    # families absent), positive RAM headroom (raw + minus the C-stack window),
    # a --why chain rooted at the user object, and the --min-headroom CI gate.
    # Skips (77) without cl65 + ar65 (PATH or POM1_CC65_DIR).
    add_test(NAME size_report_smoke
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/tools/test_size_report.py"
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(size_report_smoke PROPERTIES
                         TIMEOUT 120 SKIP_RETURN_CODE 77)
    endif()  # POM1_DEVTOOLS
endif()


# ── CodeTank burn-readiness — the "Claudio gate" ─────────────────────────────
# Every CodeTank ROM bank is exercised under the harshest real-silicon
# conditions POM1 can model (--silicon-strict + --vram-noise + --dram-refresh),
# driven through boot/menu/gameplay with deterministic key injection, and must
# show ZERO VDP drops and a live (non-uniform) framebuffer at each checkpoint.
# Rationale: these .rom files get burned into a 28c256 and tested on Claudio
# Parmigiani's Replica-1 1:1 with a real NMOS TMS9918A — a regression that
# slips through here becomes a real-hardware disappointment. --quick runs the
# first checkpoint of each GAME1-4 scenario; the full sweep is
# `python3 tools/verify_codetank_roms.py` before an actual EPROM burn.
# (GAME5/6 banks were retired in the July-2026 cleanup — see SCENARIOS.)
if(Python3_FOUND)
    add_test(NAME codetank_claudio_gate
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/tools/verify_codetank_roms.py"
                     --pom1 "$<TARGET_FILE:pom1_imgui>" --quick
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(codetank_claudio_gate PROPERTIES
                         TIMEOUT 600 SKIP_RETURN_CODE 77)
endif()

# ── TMS9918 static silicon lint ──────────────────────────────────────────────
# tools/lint_tms_lib.py statically enforces the real-silicon VDP contracts on
# every ca65 source in the TMS9918 scope (dev/lib/tms9918, basicrt_tms.s,
# sketchs/tms9918, dev/projects/codetank): P1 minimum $CC00 store-to-store
# pacing (ERROR below the ~16c Replica-1-validated drop floor; WARN below the
# 22c pad18 contract) along linear paths AND loop back-edges, with audited
# auto-exemptions (display blanked via R1, VBlank-gated bounded bursts,
# documented free zones, `; lint: free-zone <why>` pragmas — list them with
# --list); P2 SAT immediate hygiene; P3 cross-lib ZP/export collisions not in
# dev/lib/README.md's registry. Complements codetank_claudio_gate: the gate
# runs the ROMs, the lint proves the sources — no build artefacts needed.
if(Python3_FOUND)
    add_test(NAME lint_tms_silicon
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/tools/lint_tms_lib.py"
                     --root "${CMAKE_SOURCE_DIR}"
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(lint_tms_silicon PROPERTIES TIMEOUT 60)
endif()

# ── dev/lib unit-level 6502 micro-tests ──────────────────────────────────────
# tools/test_lib_micro.py builds each dev/lib/test/micro/ driver with the real
# cc65 toolchain (ca65/ld65; cl65 for the C test), runs it headless in POM1
# (--load/--run/--step/--snapshot-save) and asserts real mailbox values read
# back from the snapshot's MEM section, plus zero [TMS9918 DROP lines.
# Skips (77) without cc65 on PATH or build/POM1.
if(Python3_FOUND)
    # --pom1 is not optional: without it the harness fell back to a hardcoded
    # <repo>/build/POM1, so a build directory named anything else validated a
    # stale binary (or skipped, when build/ held none) while still reporting
    # green. gfx_regress already passed the target file; this now matches it.
    add_test(NAME lib_micro_tests
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/tools/test_lib_micro.py"
                     --pom1 "$<TARGET_FILE:pom1_imgui>"
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(lib_micro_tests PROPERTIES
                         SKIP_RETURN_CODE 77 TIMEOUT 120)
endif()

# ── ZP-map drift guard ───────────────────────────────────────────────────────
# dev/lib/README.md's generated ZP tables must match the sources (regenerate
# with tools/gen_zp_map.py; human notes live in tools/zp_annotations.json).
if(Python3_FOUND)
    add_test(NAME zp_map_check
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/tools/gen_zp_map.py" --check
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(zp_map_check PROPERTIES TIMEOUT 60)
endif()

# ── Version single-source guard ──────────────────────────────────────────────
# The repo-root VERSION file is the sole source of truth; C++/CMake/packaging
# read it directly. This asserts the static docs (README, shell.html, packaging
# READMEs) that carry a literal "POM1 v<version>" stay in lockstep. UNIX only
# (bash); Linux+macOS CI covers it. Fix drift with tools/set_version.sh.
if(UNIX)
    add_test(NAME version_sync
             COMMAND bash "${CMAKE_SOURCE_DIR}/tools/check_version_sync.sh"
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(version_sync PROPERTIES TIMEOUT 30)
endif()

# ── Documentation ↔ tree guard ───────────────────────────────────────────────
# Third guard of the version_sync / imgui_pin_sync family: every source path the
# markdown cites in backticks must exist. 26 000 lines of doc against 81 000 of
# code is a lot of surface to keep true by hand — the git history already has a
# manual "20 dérives corrigées" pass, which is the work this replaces. Python,
# so it runs on all three platforms.
if(Python3_FOUND)
    add_test(NAME doc_paths_sync
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/tools/check_doc_paths.py"
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(doc_paths_sync PROPERTIES TIMEOUT 60)
endif()

# ── One search order for POM1's data ─────────────────────────────────────────
# Fourth guard of the version_sync / imgui_pin_sync / doc_paths_sync family:
# no source file may hand-roll its own "x, ../x, ../../x" walk. That drift is
# what pom1::ResourceLocator exists to end, and it never comes back all at once
# — it comes back one locally-reasonable call site at a time, which is exactly
# what a lint catches and a review does not.
if(Python3_FOUND)
    add_test(NAME resource_probes_sync
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/tools/check_resource_probes.py"
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(resource_probes_sync PROPERTIES TIMEOUT 30)
endif()

# ── Supply chain: actions are pinned to commits ──────────────────────────────
# Fifth guard of the family. `uses: actions/checkout@v5` is not a version — it
# is a mutable pointer in someone else's repository, and these workflows carry
# this repo's secrets (release.yml builds and publishes the binaries users
# download). Offline on purpose: it holds the SHAPE (40-hex SHA + the version
# it came from in a comment), never asks GitHub whether the SHA exists.
# .github/dependabot.yml keeps the pins current.
if(Python3_FOUND)
    add_test(NAME action_pins_sync
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/tools/check_action_pins.py"
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(action_pins_sync PROPERTIES TIMEOUT 30)
endif()

# ── The suite checks itself: skipped tests and unregistered tests ────────────
# Two CI steps, tools/check_ctest_skips.py and tools/check_ctest_inventory.py,
# read ctest's own output — so they cannot be ctest tests themselves. What IS
# registered here is their parsers' self-tests: a guard whose regex stopped
# matching ctest's line format passes forever, silently.
if(Python3_FOUND)
    add_test(NAME ctest_guards_selftest
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/tools/check_ctest_skips.py" --self-test
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    add_test(NAME ctest_inventory_selftest
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/tools/check_ctest_inventory.py" --self-test
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(ctest_guards_selftest ctest_inventory_selftest PROPERTIES TIMEOUT 30)
endif()

# Architecture direction + trend baseline. It rejects a new core/device -> UI
# include immediately while reporting growth of the known large components and
# header fan-out. Existing debt is explicit in architecture_baseline.json.
if(Python3_FOUND)
    add_test(NAME architecture_check
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/tools/check_architecture.py"
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(architecture_check PROPERTIES TIMEOUT 60)
endif()

# cli_flags_sync -- the fourth guard of the version_sync / imgui_pin_sync /
# doc_paths_sync family. Three places name POM1's CLI flags: the parse loop in
# CliDispatcher.cpp (the authority), the kCliFlagHelp[] table that --help
# prints, and doc/CLI.md. Before --help existed the unknown-flag error already
# pointed at it -- "Run with --help for the supported list" -- so the person who
# most needed the list got a dead end, and nothing in the tree could notice.
# Adding the flag without this check would only move the rot: a new flag lands
# in the parser, the table stays quiet, the help is wrong again.
if(Python3_FOUND)
    add_test(NAME cli_flags_sync
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/tools/check_cli_flags.py"
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(cli_flags_sync PROPERTIES TIMEOUT 60)
endif()

# crt_params_sync -- fifth guard of the version_sync / imgui_pin_sync /
# doc_paths_sync / cli_flags_sync family, and the first test of ANY kind to
# touch the CRT effect stack. Twelve floats and one enum live in three
# hand-maintained copies: CrtParams.h (the struct the UI edits), the GLSL in
# CrtEffectStack.cpp (uBrightness...) and the MSL in CrtEffectStackMetal.mm
# (brightness...). The names do not correspond one-to-one -- shadowMaskStrength
# -> uShadowStrength -> shadowStrength -- so the mapping table in the script is
# the documentation that was missing as much as it is the check.
#
# CLAUDE.md already stated the rule ("a knob added to one must be added to the
# other or macOS silently diverges"); nothing enforced it, and the failure mode
# is invisible on the Linux and Windows CI machines by construction -- only a
# Mac renders the MSL path. Checked both directions plus "declared but never
# uploaded", and mutation-tested (4 seeded drifts, all caught) so the guard is
# known to fire rather than merely known to pass.
if(Python3_FOUND)
    add_test(NAME crt_params_sync
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/tools/check_crt_params.py"
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(crt_params_sync PROPERTIES TIMEOUT 60)
endif()

# shortcuts_sync -- guards an invariant CLAUDE.md states and nothing enforced:
# shortcuts[] must never hold a CTRL+letter chord. handleGlfwKey dispatches the
# table BEFORE the Apple-1 sees the key, so such an entry shadows that letter's
# ASCII control code and makes it untypeable on the emulated machine (Ctrl-C =
# Integer BASIC break, Ctrl-H = Applesoft Lite's line editor). The failure is
# SILENT -- green build, green tests, a control code that quietly stops working
# -- and it has already shipped once: Ctrl+O/S/V/Q were removed after they were
# found eating $0F/$13/$16/$11. The table lives in a UI translation unit no
# test binary links, so a source-reading script is the only place this fits.
if(Python3_FOUND)
    add_test(NAME shortcuts_sync
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/tools/check_shortcuts.py"
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(shortcuts_sync PROPERTIES TIMEOUT 30)
endif()

# window_registry_sync -- sixth guard of the version_sync family, and the only
# check of any kind that reaches MainWindow. POM1's largest layer (17 000 lines
# across 16 TUs, 68 windows) is deliberately excluded from every test binary, so
# a script that reads the sources is not a second-best here — it is the only
# tool available. It pins that windowRegistry() stays the SINGLE window list:
# every show* flag has a row, every row can actually draw, and the 51-line
# `if (showX) renderX();` dispatch does not come back. Mutation-tested (3 seeded
# drifts, all caught).
if(Python3_FOUND)
    add_test(NAME window_registry_sync
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/tools/check_window_registry.py"
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(window_registry_sync PROPERTIES TIMEOUT 60)
endif()

# mainwindow_logic_smoke -- the pure logic extracted from MainWindow_ImGui.
# The UI is excluded from every other test binary (see the note at the top of
# this file), which left POM1's largest layer uncovered — and it is where the
# august 2026 bugs lived. Apple1KeyMap / FullscreenExpand / WindowGeometry have
# no ImGui and no GLFW, so they link on their own and need none of
# POM1_TEST_CORE_SOURCES.
add_executable(test_mainwindow_logic
    mainwindow_logic_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/Apple1KeyMap.cpp
    ${CMAKE_SOURCE_DIR}/src/FullscreenExpand.cpp
    ${CMAKE_SOURCE_DIR}/src/WindowGeometry.cpp
)
target_include_directories(test_mainwindow_logic PRIVATE ${CMAKE_SOURCE_DIR}/src)

add_test(NAME mainwindow_logic_smoke
         COMMAND test_mainwindow_logic
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(mainwindow_logic_smoke PROPERTIES TIMEOUT 10)

# layout_decisions_smoke -- the layout/fullscreen ARBITRATION, pure. The timing
# (FullscreenExpand) and the sidecar FORMAT (WindowGeometry) were already out;
# what stayed interleaved with GLFW and ImGui was every DECISION around them —
# which rect gets persisted, which geometry applies on restore, and what a click
# on the Fullscreen checkbox means when AppKit already owns the window. That is
# where the six august 2026 fullscreen defects lived. Header-only, so the target
# links only WindowGeometry.cpp, for the save/restore round trip (section 4).
add_executable(test_layout_decisions
    layout_decisions_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/WindowGeometry.cpp
)
target_include_directories(test_layout_decisions PRIVATE ${CMAKE_SOURCE_DIR}/src)

add_test(NAME layout_decisions_smoke
         COMMAND test_layout_decisions
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(layout_decisions_smoke PROPERTIES TIMEOUT 10)

# preset_decisions_smoke -- what applying a preset MEANS, pure. MachinePresets.h
# owned the DATA and CardTopology.h the card POLICY; the composition stayed in
# applyMachineConfig, where three of its rules were each stated twice under a
# "keep them in sync" comment. It links the REAL preset table, so the assertions
# are about the thirteen machines POM1 ships, not about fixtures.
add_executable(test_preset_decisions
    preset_decisions_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/MachinePresets.cpp
    ${CMAKE_SOURCE_DIR}/src/CardTopology.cpp
)
target_include_directories(test_preset_decisions PRIVATE ${CMAKE_SOURCE_DIR}/src)

add_test(NAME preset_decisions_smoke
         COMMAND test_preset_decisions
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(preset_decisions_smoke PROPERTIES TIMEOUT 10)

# shortcut_table_smoke -- POM1's key bindings as data. The table used to call
# itself the single source of truth for the menu labels and the dispatcher, and
# was, for three of its eight rows; the other five were dispatched by an
# if/else ladder keyed on the same values, and the Help window held a third copy
# as prose. The "no CTRL+letter" invariant is asserted here on the real table
# WITH a control case proving the check fires -- shortcuts_sync still reads the
# source text, which catches forms this predicate would accept.
add_executable(test_shortcut_table shortcut_table_smoke_test.cpp)
target_include_directories(test_shortcut_table PRIVATE ${CMAKE_SOURCE_DIR}/src)

add_test(NAME shortcut_table_smoke
         COMMAND test_shortcut_table
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(shortcut_table_smoke PROPERTIES TIMEOUT 10)

# software_dir_rules_smoke -- which card a shipped software/ directory implies.
# The mapping was a seven-branch else-if chain of path.find("/X/") in
# performMemoryLoad, and the file picker held the same relation AGAIN, backwards.
# Both directions now read one table; the component match (both separators, and
# mixed) is the part that is invisible when wrong -- a bare substring fires on
# NETWORKING/, and a missing backslash form makes every rule dead on Windows.
add_executable(test_software_dir_rules software_dir_rules_smoke_test.cpp)
target_include_directories(test_software_dir_rules PRIVATE ${CMAKE_SOURCE_DIR}/src)

add_test(NAME software_dir_rules_smoke
         COMMAND test_software_dir_rules
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(software_dir_rules_smoke PROPERTIES TIMEOUT 10)

# file_browser_decisions_smoke -- POM1's OWN file browser, as decisions.
# Links nothing: FileBrowserDecisions.h is pure string logic, and the dialog it
# serves is in MainWindow_FileDialogs.cpp, which no test binary links. Every
# section is a defect Uncle Bernie hit on a Mint 17 box whose native picker POM1
# could not use: the browser could not leave the packaged data directory (inside
# an AppImage, a read-only /tmp self-mount -- his "weird .tmp path"), and a TYPED
# path did not set the loader the way a CLICKED one did, so a raw .bin went to
# the WOZMON text parser and was refused.
add_executable(test_file_browser_decisions file_browser_decisions_test.cpp)
target_include_directories(test_file_browser_decisions PRIVATE ${CMAKE_SOURCE_DIR}/src)

add_test(NAME file_browser_decisions_smoke
         COMMAND test_file_browser_decisions
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(file_browser_decisions_smoke PROPERTIES TIMEOUT 10)

# user_layouts -- UserLayouts.h, "Previous layout" and the personal layouts of
# Settings > Layouts: names, the file format, the store, the flip. No ImGui.
add_executable(test_user_layouts user_layouts_test.cpp)
target_include_directories(test_user_layouts PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME user_layouts COMMAND test_user_layouts WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(user_layouts PROPERTIES TIMEOUT 20)

# bug_report -- BugReport.h, the block Help > Report a Bug copies: the facts a
# maintainer asks for first, and no path, user or host name. Links nothing.
add_executable(test_bug_report bug_report_test.cpp)
target_include_directories(test_bug_report PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME bug_report COMMAND test_bug_report WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(bug_report PROPERTIES TIMEOUT 10)

# source_map -- SourceMap.h, the debugger listing's own reader of a cc65 debug
# file and of an ACME report: which source line an address came from. Links
# nothing (not the DevBench's DbgFile.cpp: the emulator stands without it).
add_executable(test_source_map source_map_test.cpp)
target_include_directories(test_source_map PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME source_map COMMAND test_source_map WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(source_map PROPERTIES TIMEOUT 10)

# snapshot_pack -- SnapshotPack.h, the codec that packs a machine snapshot in a
# snapshot file and in an input movie: round trips, that it packs, and that
# unpack() refuses every damaged or lying blob. Links nothing.
add_executable(test_snapshot_pack snapshot_pack_test.cpp)
target_include_directories(test_snapshot_pack PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME snapshot_pack COMMAND test_snapshot_pack WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(snapshot_pack PROPERTIES TIMEOUT 20)

# screen_export -- File > Copy Screen Text and File > Save Screenshot: the text
# a person pastes (ScreenText.h) and where a picture goes and what is in it
# (ScreenshotExport.h, its pure half). Links nothing.
add_executable(test_screen_export screen_export_test.cpp)
target_include_directories(test_screen_export PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME screen_export COMMAND test_screen_export WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(screen_export PROPERTIES TIMEOUT 10)

# heatmap_view -- the Memory Heatmap's two pure halves: AccessHeat.h (what is
# recorded about each byte) and HeatmapView.h (the colour of a byte, the fade,
# max-pooling, the hottest bytes, the zoom / pan transform). Links nothing: the
# window that draws with them (DebuggerPanels_ImGui.cpp) is in no test binary.
# The CPU feeding the recording is pinned by debugger_steps_smoke 5b.
add_executable(test_heatmap_view heatmap_view_test.cpp)
target_include_directories(test_heatmap_view PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME heatmap_view COMMAND test_heatmap_view WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(heatmap_view PROPERTIES TIMEOUT 10)

# logo_sketches_smoke -- the ten shipped APPLE-1 LOGO listings. Two things rot
# independently and neither breaks the build: a sketch the loader cannot compile
# (the user clicks the example and nothing draws), and the Bench's OFFER drifting
# from the catalogue -- a new .logo nobody exposed, which is exactly how these ten
# sat unreachable for months. Reads kP1Examples[] as TEXT (it lives in a UI TU no
# test binary links), so it stays out of the devtools lane.
add_executable(test_logo_sketches
    logo_sketches_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/LogoProgramLoader.cpp
)
target_include_directories(test_logo_sketches PRIVATE ${CMAKE_SOURCE_DIR}/src)

add_test(NAME logo_sketches_smoke
         COMMAND test_logo_sketches
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(logo_sketches_smoke PROPERTIES TIMEOUT 10)

# command_palette_smoke -- the palette's matching and ranking. The palette itself
# is derived (its entries come from windowRegistry(), the shortcut table and the
# preset table, so it cannot drift from the app); what it OWNS is the decision of
# what a query matches and in what order. Links nothing.
add_executable(test_command_palette command_palette_smoke_test.cpp)
target_include_directories(test_command_palette PRIVATE ${CMAKE_SOURCE_DIR}/src)

add_test(NAME command_palette_smoke
         COMMAND test_command_palette
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(command_palette_smoke PROPERTIES TIMEOUT 10)

# terminal_timing_smoke -- how long PB7 ($D012) stays busy after a display
# write. Every printing program spins on the Woz Monitor's BIT/BMI poll, so this
# is the most-executed timing in the machine. Two models: the historical fixed
# countdown (default, what every golden image is validated on) and the
# phase-locked FieldSync, which models a terminal that can only latch when the
# scan reaches the cursor. The load-bearing assertion is section 3 -- consecutive
# writes stay one field apart under BOTH, so 60 characters per second survives.
add_executable(test_terminal_timing terminal_timing_smoke_test.cpp)
target_include_directories(test_terminal_timing PRIVATE ${CMAKE_SOURCE_DIR}/src)

add_test(NAME terminal_timing_smoke
         COMMAND test_terminal_timing
         WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(terminal_timing_smoke PROPERTIES TIMEOUT 10)

# imgui_pin_sync -- same idea for the OTHER pin the repo carries. Dear ImGui is
# not vendored, and its tag was copy-pasted into eleven files; CMake and the
# scripts now read IMGUI_VERSION, but two workflow `env:` blocks still can't
# (they are parsed before any step runs). This scans every tracked file for a
# `vX.Y.Z-docking` literal that disagrees with the pin, so a new site is caught
# when it lands and not at the next bump. UNIX only (bash + git grep).
if(UNIX)
    add_test(NAME imgui_pin_sync
             COMMAND bash "${CMAKE_SOURCE_DIR}/tools/check_imgui_pin.sh"
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(imgui_pin_sync PROPERTIES TIMEOUT 30)
endif()

# -- Coverage gaps closed (TODO.md › Infra, juillet 2026) ---------------------
# Five modules carried no dedicated test at all. Each of these is headless and
# deterministic despite three of the subjects being "desktop-only": the parts
# that hold logic (register files, parsers, the display sniffer) need neither a
# socket nor a display, so nothing here opens either.

# Disassembler6502 — instruction length cross-checked against the CPU's real PC
# advance for every non-control-flow opcode. Pins the undocumented-opcode length
# invariant (CLAUDE.md › M6502) that nothing else covered.
add_executable(test_disassembler
    disassembler_smoke_test.cpp
    ${POM1_TEST_CORE_SOURCES}
    ${CMAKE_SOURCE_DIR}/src/Disassembler6502.cpp
    ${CMAKE_SOURCE_DIR}/src/Symbols.cpp
)
target_include_directories(test_disassembler PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/imgui)
target_link_libraries(test_disassembler PRIVATE libresidfp_static)
add_test(NAME disassembler_smoke COMMAND test_disassembler)
set_tests_properties(disassembler_smoke PROPERTIES TIMEOUT 30)

# P-LAB A1-IO Board & RTC — injected fixed clock + VIA register file.
add_executable(test_a1io_rtc
    a1io_rtc_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/A1IO_RTC.cpp
    ${CMAKE_SOURCE_DIR}/src/SnapshotIO.cpp
    ${CMAKE_SOURCE_DIR}/src/Logger.cpp
)
target_include_directories(test_a1io_rtc PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME a1io_rtc_smoke COMMAND test_a1io_rtc)
set_tests_properties(a1io_rtc_smoke PROPERTIES TIMEOUT 10)

# P-LAB Terminal Card — $D012 display sniffer + key-injector seam. Opens no
# socket (startServer() is never called), so it is safe in CI sandboxes.
add_executable(test_terminal_card
    terminal_card_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/TerminalCard.cpp
    ${CMAKE_SOURCE_DIR}/src/SnapshotIO.cpp
    ${CMAKE_SOURCE_DIR}/src/Logger.cpp
)
target_include_directories(test_terminal_card PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME terminal_card_smoke COMMAND test_terminal_card)
set_tests_properties(terminal_card_smoke PROPERTIES TIMEOUT 10)

# The exit criterion of the host-services work, as an assertion: a core built
# for a test touches nothing it was not given. Measured before the work, a bare
# Memory took 205 ms, opened an audio device, bound localhost:6502 and opened a
# 32 MB CF image — for every test binary in the suite.
add_executable(test_hermetic_core
    hermetic_core_smoke_test.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_hermetic_core PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(test_hermetic_core PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_hermetic_core PRIVATE ws2_32)
endif()
add_test(NAME hermetic_core_smoke COMMAND test_hermetic_core)
set_tests_properties(hermetic_core_smoke PROPERTIES TIMEOUT 30)

# One search order for POM1's data. The class exists because every consumer
# used to walk ../ on its own and they disagreed on how far to climb — so
# running from build/tests/ found the disk images but not the ROMs, and the
# built-in Woz Monitor took over with a WARN nobody reads.
add_executable(test_resource_locator
    resource_locator_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/ResourceLocator.cpp
)
target_include_directories(test_resource_locator PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME resource_locator_smoke COMMAND test_resource_locator)
set_tests_properties(resource_locator_smoke PROPERTIES TIMEOUT 10)

option(POM1_FUZZERS "Build the libFuzzer entry points (needs a clang with libFuzzer)" OFF)

# Hostile input against the D64 disk-image reader. A .d64 arrives from
# --iec-disk and from the IEC card's UI, and the format is LINKED: every
# directory block and every file sector names the next one, with nothing
# anywhere recording how long a chain is. That is the shape corruption exploits.
# Found the two defects d64_parse_smoke now pins: cyclic chains walked by
# counter rather than by cycle detection, and a BAM free count believed
# verbatim.
add_executable(test_d64_fuzz
    d64_fuzz_test.cpp
    ${CMAKE_SOURCE_DIR}/src/D64Image.cpp
)
target_include_directories(test_d64_fuzz PRIVATE ${CMAKE_SOURCE_DIR}/src)
if(POM1_FUZZERS)
    target_compile_definitions(test_d64_fuzz PRIVATE POM1_LIBFUZZER)
    target_compile_options(test_d64_fuzz PRIVATE -fsanitize=fuzzer,address)
    target_link_options(test_d64_fuzz PRIVATE -fsanitize=fuzzer,address)
else()
    add_test(NAME d64_fuzz_smoke COMMAND test_d64_fuzz)
    set_tests_properties(d64_fuzz_smoke PROPERTIES TIMEOUT 120)
endif()

# The snapshot pre-flight — the gate a machine state passes BEFORE any of it is
# applied. Pure: bytes in, a verdict out, no Memory and no CPU in the binary.
add_executable(test_snapshot_validate
    snapshot_validate_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/SnapshotIO.cpp
)
target_include_directories(test_snapshot_validate PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME snapshot_validate_smoke COMMAND test_snapshot_validate)
set_tests_properties(snapshot_validate_smoke PROPERTIES TIMEOUT 10)

# Hostile input against that gate. Enumerates EVERY truncation of a realistic
# snapshot byte by byte — the exact family that used to leave a half-restored
# machine — on top of the usual mutation rounds.
add_executable(test_snapshot_fuzz
    snapshot_fuzz_test.cpp
    ${CMAKE_SOURCE_DIR}/src/SnapshotIO.cpp
)
target_include_directories(test_snapshot_fuzz PRIVATE ${CMAKE_SOURCE_DIR}/src)
if(POM1_FUZZERS)
    target_compile_definitions(test_snapshot_fuzz PRIVATE POM1_LIBFUZZER)
    target_compile_options(test_snapshot_fuzz PRIVATE -fsanitize=fuzzer,address)
    target_link_options(test_snapshot_fuzz PRIVATE -fsanitize=fuzzer,address)
else()
    add_test(NAME snapshot_fuzz_smoke COMMAND test_snapshot_fuzz)
    set_tests_properties(snapshot_fuzz_smoke PROPERTIES TIMEOUT 120)
endif()

# The two cassette containers POM1 decodes itself (miniaudio covers only
# MP3/FLAC/Vorbis). Pure: no audio device, no file, no log sink. The AIFF half
# is POM1's own parser — AIFF is what Uncle Bernie's ACIace synthesiser emits —
# and until now it was gated by exactly one end-to-end test.
add_executable(test_pcm_file
    pcm_file_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/PcmFile.cpp
)
target_include_directories(test_pcm_file PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME pcm_file_smoke COMMAND test_pcm_file)
set_tests_properties(pcm_file_smoke PROPERTIES TIMEOUT 10)

# The EXPORT side of the same two containers: the Computer / Smartphone tape
# profiles (src/TapeExport.h). Pure, and read back through PcmFile's own
# parsers. Pins that the Computer WAV stays byte-identical to the pre-profile
# saveWavTape(), and that the Smartphone file's two channels never differ.
add_executable(test_tape_export
    tape_export_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/TapeExport.cpp
    ${CMAKE_SOURCE_DIR}/src/PcmFile.cpp
)
target_include_directories(test_tape_export PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME tape_export_smoke COMMAND test_tape_export)
set_tests_properties(tape_export_smoke PROPERTIES TIMEOUT 10)

# The import side's edge detector (src/TapePulseDecoder.h): a synthetic tape
# rendered and damaged one way at a time — -36 dBFS, DC, 50 Hz hum, noise,
# 20 us spikes, inversion, an 11 025 Hz rip — must decode every half-period
# within a few cycles. Each of these hung the ACI ROM with the old fixed
# threshold. aci_tape_robustness is the same claim through the real ROM.
add_executable(test_tape_pulse_decoder
    tape_pulse_decoder_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/TapePulseDecoder.cpp
)
target_include_directories(test_tape_pulse_decoder PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME tape_pulse_decoder_smoke COMMAND test_tape_pulse_decoder)
set_tests_properties(tape_pulse_decoder_smoke PROPERTIES TIMEOUT 30)

# Picture -> Apple-1 screen (src/AsciiArt.h), pure: the shape matcher recovers
# all 64 glyphs of the real 2513 (roms/charmap.rom) from pictures of themselves,
# framing (zoom / pan / pull-back), and the 6502 / Woz / BASIC outputs.
add_executable(test_ascii_art
    ascii_art_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/AsciiArt.cpp
)
target_include_directories(test_ascii_art PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME ascii_art_smoke COMMAND test_ascii_art "${CMAKE_SOURCE_DIR}/roms/charmap.rom")
set_tests_properties(ascii_art_smoke PROPERTIES TIMEOUT 30)

# Hostile input against those two parsers — the surface where POM1 reads a
# BINARY file a user picked. Same dual shape as the memory-image fuzzer below:
# deterministic driver by default, LLVMFuzzerTestOneInput under POM1_FUZZERS.
# It found both of the defects the smoke test above now pins (§11 and §12).
add_executable(test_pcm_file_fuzz
    pcm_file_fuzz_test.cpp
    ${CMAKE_SOURCE_DIR}/src/PcmFile.cpp
)
target_include_directories(test_pcm_file_fuzz PRIVATE ${CMAKE_SOURCE_DIR}/src)
if(POM1_FUZZERS)
    target_compile_definitions(test_pcm_file_fuzz PRIVATE POM1_LIBFUZZER)
    target_compile_options(test_pcm_file_fuzz PRIVATE -fsanitize=fuzzer,address)
    target_link_options(test_pcm_file_fuzz PRIVATE -fsanitize=fuzzer,address)
else()
    add_test(NAME pcm_file_fuzz_smoke COMMAND test_pcm_file_fuzz)
    set_tests_properties(pcm_file_fuzz_smoke PROPERTIES TIMEOUT 120)
endif()

# Hostile input against the memory-image loader. Two shapes from one source:
#
#   * the DEFAULT, always built: a deterministic driver (fixed seed) that
#     replays a corpus of real dump shapes, mutates it, and holds every result
#     to the loader's contract — 64 KB containment, byteCount agreeing with the
#     spans, no writes on a rejected image, zones() matching, output bounded by
#     input, and identical results on a re-parse. Cheap enough for every PR.
#
#   * with -DPOM1_FUZZERS=ON, the same checks behind LLVMFuzzerTestOneInput for
#     the long ASan campaign. Needs a clang that ships libFuzzer — Apple clang
#     does NOT, which is exactly why the deterministic driver above is the
#     default rather than the fallback.
add_executable(test_memory_image_fuzz
    memory_image_fuzz_test.cpp
    ${CMAKE_SOURCE_DIR}/src/MemoryImageLoader.cpp
)
target_include_directories(test_memory_image_fuzz PRIVATE ${CMAKE_SOURCE_DIR}/src)
if(POM1_FUZZERS)
    target_compile_definitions(test_memory_image_fuzz PRIVATE POM1_LIBFUZZER)
    target_compile_options(test_memory_image_fuzz PRIVATE -fsanitize=fuzzer,address)
    target_link_options(test_memory_image_fuzz PRIVATE -fsanitize=fuzzer,address)
else()
    # No add_test in the libFuzzer configuration: the binary then expects a
    # corpus directory and runs until stopped, which is not a PR gate.
    add_test(NAME memory_image_fuzz_smoke COMMAND test_memory_image_fuzz)
    set_tests_properties(memory_image_fuzz_smoke PROPERTIES TIMEOUT 120)
endif()

# The three memory-image dialects, as pure functions: bytes in, writes/zones/
# run address/diagnostics out. No Memory, no file, no log sink — which is the
# point. The dialects used to be reachable only through a whole emulated
# machine, and the in-place loader could not validate before mutating.
add_executable(test_memory_image_loader
    memory_image_loader_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/MemoryImageLoader.cpp
)
target_include_directories(test_memory_image_loader PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME memory_image_loader_smoke COMMAND test_memory_image_loader)
set_tests_properties(memory_image_loader_smoke PROPERTIES TIMEOUT 10)

# The UI's card-configuration transaction. Pure value logic — no ImGui, no
# GLFW, no Memory — which is the whole point: it is the decision half of the
# GUI hardware rail, and the BBS auto-dial regression lived there.
add_executable(test_staged_card_configuration
    staged_card_configuration_smoke_test.cpp
)
target_include_directories(test_staged_card_configuration PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME staged_card_configuration_smoke COMMAND test_staged_card_configuration)
set_tests_properties(staged_card_configuration_smoke PROPERTIES TIMEOUT 10)

# rewind_seek_cost_smoke -- what a rewind seek must NOT do. Scrubbing the
# timeline restores one snapshot per mouse-move, and every restore used to walk
# all eighteen card rows calling each setter unconditionally -- which re-reads
# ROM files from disk. Worse, FLAGS is written after MEM, so those reloads
# landed on top of the memory the snapshot had just restored.
add_executable(test_rewind_seek_cost
    rewind_seek_cost_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_State.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_Machine.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_Cards.cpp
    ${CMAKE_SOURCE_DIR}/src/RewindBuffer.cpp
    ${CMAKE_SOURCE_DIR}/src/SnapshotPublisher.cpp
    ${CMAKE_SOURCE_DIR}/src/KeyboardController.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_rewind_seek_cost PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(test_rewind_seek_cost PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_rewind_seek_cost PRIVATE ws2_32)
endif()
add_test(NAME rewind_seek_cost_smoke COMMAND test_rewind_seek_cost)
set_tests_properties(rewind_seek_cost_smoke PROPERTIES
                     TIMEOUT 120 SKIP_RETURN_CODE 77)

# asm_backends_sync -- seventh guard of the family, and the second to police
# dev/. LOGO runs on TWO cards from ONE source: sketchs/tms9918/tool_logo is
# 5426 lines, sketchs/gen2/tool_logo_gen2 is THIRTY-ONE that define LOGO_GEN2
# and .include it. What makes that work is a link-time backend --
# dev/lib/tms9918/tms9918m2.asm and dev/lib/gen2/gen2_logom2.asm exporting the
# same symbols -- the same arrangement dev/lib/gfx/ uses for the C runtimes.
# Nothing but the link held that contract: add a routine to one side and forget
# the other, and the failure is an `ld65: Unresolved external` in a build most
# people never run.
if(Python3_Interpreter_FOUND)
    add_test(NAME asm_backends_sync
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/tools/check_asm_backends.py"
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(asm_backends_sync PROPERTIES TIMEOUT 60)
endif()

# sketch_manifests_sync -- sixth guard of the version_sync / imgui_pin_sync /
# doc_paths_sync / cli_flags_sync / resource_probes_sync family, and the first
# to police dev/ + sketchs/ rather than src/.
#
# A sketch could be described in .sketch.json, in a Makefile, in both, or in
# neither, and which regime it was in could not be told without opening it:
# measured before this guard, 36 / 5 / 10 / 6. That is not tidiness.
# Pom1BenchCc65::probeAsmProject reads BOTH and reads the Makefile LITERALLY
# (no $(VAR) expansion), so a sketch naming its config as `CFG :=` -- which the
# probe does not read -- built one way under `make` and another in the DevBench,
# from the same source. tool_diapo and tool_tmsload were doing exactly that.
if(Python3_Interpreter_FOUND)
    add_test(NAME sketch_manifests_sync
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/tools/check_sketch_manifests.py"
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(sketch_manifests_sync PROPERTIES TIMEOUT 60)
endif()

# preset_registry_smoke -- the dynamic preset table. kMachinePresets[] used to
# BE the table; external preset files made that too narrow, so it became a
# registry (built-ins first, user machines appended). Pins that built-ins keep
# their indices — ini/preset_NN.size is keyed by index — and that the two
# assumptions the old table allowed are dead: "default = last", and asking
# isFantasyPreset(presetIdFromIndex(i)) whether a machine multiplexes.
add_executable(test_preset_registry
    preset_registry_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/MachinePresets.cpp
    ${CMAKE_SOURCE_DIR}/src/PresetFile.cpp
    ${CMAKE_SOURCE_DIR}/src/CardTopology.cpp
)
target_include_directories(test_preset_registry PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME preset_registry_smoke COMMAND test_preset_registry)
set_tests_properties(preset_registry_smoke PROPERTIES TIMEOUT 20)

# preset_file_smoke -- the external machine-preset format. Asserts on the
# RESULTING MACHINE, never on the parser's internals, which is what TODO.md
# asked for. Links two files: the format and the topology policy it validates
# against. That the format's card vocabulary IS `--enable`'s is asserted in
# cli_dispatcher_smoke, where that parser is already linked.
add_executable(test_preset_file
    preset_file_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/PresetFile.cpp
    ${CMAKE_SOURCE_DIR}/src/CardTopology.cpp
)
target_include_directories(test_preset_file PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME preset_file_smoke COMMAND test_preset_file)
set_tests_properties(preset_file_smoke PROPERTIES TIMEOUT 20)

# card_shadowing_smoke -- which card windows a load must be warned about.
# Pure: links nothing. Its section 3 is the control that keeps the warning worth
# reading -- a video card's window is a framebuffer, and loading a picture into
# it is the point, not a collision.
add_executable(test_card_shadowing card_shadowing_smoke_test.cpp)
target_include_directories(test_card_shadowing PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME card_shadowing_smoke COMMAND test_card_shadowing)
set_tests_properties(card_shadowing_smoke PROPERTIES TIMEOUT 10)

# command_port_smoke -- the scripting control channel's verb layer, driven
# directly with no socket in the binary. See tests/command_port_smoke_test.cpp
# for why (a test that listened on a port would fight a running POM1, the exact
# defect TerminalCard::setEnabled exists to fix). The seven telnet harnesses
# registered further down exercise the same verbs end to end.
add_executable(test_command_port
    command_port_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/CommandPort.cpp
    ${CMAKE_SOURCE_DIR}/src/CliDispatcher.cpp
    ${CMAKE_SOURCE_DIR}/src/MachinePresets.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_State.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_Machine.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_Cards.cpp
    ${CMAKE_SOURCE_DIR}/src/RewindBuffer.cpp
    ${CMAKE_SOURCE_DIR}/src/SnapshotPublisher.cpp
    ${CMAKE_SOURCE_DIR}/src/KeyboardController.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_command_port PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(test_command_port PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_command_port PRIVATE ws2_32)
endif()
add_test(NAME command_port_smoke COMMAND test_command_port)
set_tests_properties(command_port_smoke PROPERTIES TIMEOUT 60)

# The Linux native file picker's WAIT. POM1 forks zenity/kdialog from the
# render thread, so a blocking wait froze the window for the whole life of the
# dialog and GNOME reported "POM1 is not responding". Pins that the wait pumps
# the host throughout, still round-trips the child's answer, still reports a
# cancel as false, and still works with no pump installed. Linux-only: the
# Win32/Cocoa backends run their own modal loop and never fork.
if(UNIX AND NOT APPLE AND NOT EMSCRIPTEN)
    add_executable(test_native_file_dialog
        native_file_dialog_smoke_test.cpp
        ${CMAKE_SOURCE_DIR}/src/NativeFileDialog.cpp
    )
    target_include_directories(test_native_file_dialog PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(test_native_file_dialog PRIVATE ${CMAKE_DL_LIBS})
    add_test(NAME native_file_dialog_smoke COMMAND test_native_file_dialog)
    set_tests_properties(native_file_dialog_smoke PROPERTIES TIMEOUT 30)

    # The desktop-portal backend (xdg-desktop-portal FileChooser over D-Bus),
    # against a fake portal on a private dbus-daemon with no service directories
    # -- so no real portal can be activated. Pins the request-path prediction
    # (get it wrong and the wait never ends), Cancel vs failure, the options
    # sent, the fall-through to zenity, and the hint POM1's own browser shows.
    # Skips (77) without dbus-daemon or libdbus-1.
    add_executable(test_portal_file_dialog
        portal_file_dialog_smoke_test.cpp
        ${CMAKE_SOURCE_DIR}/src/NativeFileDialog.cpp
    )
    target_include_directories(test_portal_file_dialog PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(test_portal_file_dialog PRIVATE ${CMAKE_DL_LIBS})
    add_test(NAME portal_file_dialog_smoke COMMAND test_portal_file_dialog)
    set_tests_properties(portal_file_dialog_smoke PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77)
endif()

# P-LAB MODEM BBS — 65C51 ACIA register file + Hayes AT parser. No ATD is
# issued, so no connection is attempted.
add_executable(test_wifi_modem
    wifi_modem_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/WiFiModem.cpp
    ${CMAKE_SOURCE_DIR}/src/SnapshotIO.cpp
    ${CMAKE_SOURCE_DIR}/src/Logger.cpp
)
target_include_directories(test_wifi_modem PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME wifi_modem_smoke COMMAND test_wifi_modem)
set_tests_properties(wifi_modem_smoke PROPERTIES TIMEOUT 15)

# CLI parser (parseCli) + the machine-preset table it reads. The point of this
# target is as much WHAT IT DOES NOT LINK as what it does: CliDispatcher.cpp
# used to #include MainWindow_ImGui.h for two preset accessors, so no unit test
# could exist without pulling in ImGui + GLFW. The table now lives in the
# UI-free MachinePresets.cpp; if a future edit re-couples the dispatcher to the
# UI, this target stops linking — which is the alarm, not an inconvenience.
# EmulationController.cpp comes along because runDeferredActions() lives in the
# same TU as parseCli(); it is itself UI-free (July-2026 include fix).
add_executable(test_cli_dispatcher
    cli_dispatcher_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/CliDispatcher.cpp
    # The external preset format, so testPresetFileCardVocabulary() can hold its
    # card names against this very parser rather than against a copy of them.
    ${CMAKE_SOURCE_DIR}/src/PresetFile.cpp
    ${CMAKE_SOURCE_DIR}/src/MachinePresets.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_State.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_Machine.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_Cards.cpp
    ${CMAKE_SOURCE_DIR}/src/GraphicsCard.cpp
    ${CMAKE_SOURCE_DIR}/src/RewindBuffer.cpp
    ${CMAKE_SOURCE_DIR}/src/SnapshotPublisher.cpp
    ${CMAKE_SOURCE_DIR}/src/KeyboardController.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_cli_dispatcher PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    # Headers only (Screen_ImGui.h is reachable transitively through Memory's
    # peripheral unique_ptrs). No ImGui symbols are called, so nothing links.
    ${CMAKE_SOURCE_DIR}/imgui
)
target_link_libraries(test_cli_dispatcher PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_cli_dispatcher PRIVATE ws2_32)
endif()
add_test(NAME cli_dispatcher_smoke COMMAND test_cli_dispatcher)
set_tests_properties(cli_dispatcher_smoke PROPERTIES TIMEOUT 15)

# ── Bind shared-object consumers to their logical layer ─────────────────────
# POM1_TEST_CORE_SOURCES is a generator expression in add_executable(), which
# contributes object files but does NOT propagate pom1_test_devices' usage
# requirements. Discover every consumer after all targets have been declared
# and bind it to pom1_devices. This closes the historical gap where adding a
# smoke test meant remembering src/, ImGui headers, libresidfp and ws2_32 by
# hand. A future consumer is classified automatically at configure time.
get_property(pom1_test_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
set(pom1_device_consumer_count 0)
foreach(pom1_target IN LISTS pom1_test_targets)
    get_target_property(pom1_target_type ${pom1_target} TYPE)
    if(NOT pom1_target_type STREQUAL "EXECUTABLE")
        continue()
    endif()
    get_target_property(pom1_target_sources ${pom1_target} SOURCES)
    if("$<TARGET_OBJECTS:pom1_test_devices>" IN_LIST pom1_target_sources)
        get_target_property(pom1_target_links ${pom1_target} LINK_LIBRARIES)
        if(pom1_target_links AND NOT pom1_target_links STREQUAL "pom1_target_links-NOTFOUND")
            # These requirements now arrive through pom1_devices. Remove the
            # legacy copies so Apple ld does not warn about duplicate archives
            # and Windows does not carry two independent ws2_32 declarations.
            list(REMOVE_ITEM pom1_target_links libresidfp_static ws2_32)
            set_property(TARGET ${pom1_target} PROPERTY LINK_LIBRARIES
                         "${pom1_target_links}")
        endif()
        if(NOT "pom1_devices" IN_LIST pom1_target_links)
            target_link_libraries(${pom1_target} PRIVATE pom1_devices)
        endif()
        math(EXPR pom1_device_consumer_count "${pom1_device_consumer_count} + 1")

        # Configuration-time assertion: the source/object relationship and
        # declared architecture layer may never drift apart again.
        get_target_property(pom1_verified_links ${pom1_target} LINK_LIBRARIES)
        if(NOT "pom1_devices" IN_LIST pom1_verified_links)
            message(FATAL_ERROR
                "${pom1_target} consumes pom1_test_devices but is not linked to pom1_devices")
        endif()
    endif()
endforeach()
if(pom1_device_consumer_count EQUAL 0)
    message(FATAL_ERROR "No pom1_test_devices consumer was classified")
endif()
message(STATUS
    "POM1: ${pom1_device_consumer_count} test targets bound to pom1_devices")


# -- audio device: buffer ladder, lost output, silent drain --------------------
# The policies are pure (audio_device_policy_smoke). audio_device_reopen_smoke
# runs AudioDevice::maintain on miniaudio's NULL backend -- a callback thread on
# a timer, no sound -- so re-open, the learned rung and the silent drain are
# exercised without an audio device; it skips (77) where that backend is absent.
add_executable(test_audio_device_policy audio_device_policy_smoke_test.cpp)
target_include_directories(test_audio_device_policy PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME audio_device_policy_smoke COMMAND test_audio_device_policy)
set_tests_properties(audio_device_policy_smoke PROPERTIES TIMEOUT 5)
pom1_add_smoke_test(test_audio_device_reopen audio_device_reopen_smoke_test.cpp
    audio_device_reopen_smoke TIMEOUT 60)
set_tests_properties(audio_device_reopen_smoke PROPERTIES SKIP_RETURN_CODE 77)

# -- sid_ring_lead: the A1-SID ring over a long listen ------------------------
# src/SidRingLead.h, simulated with the real chip, no device and no wall clock:
# clock drift between the audio device and the host, and an emulation thread
# that is late. Seven listens of 10-30 s of emulated sound: ~12 s of CPU.
pom1_add_smoke_test(test_sid_ring_lead sid_ring_lead_test.cpp sid_ring_lead TIMEOUT 180)

# -- host_pacing_law: the speed setting speeds up the sound too ----------------
# src/HostPacing.h on the two sources that obey it, with no device and no clock:
# one emulated second is 1/k host seconds of samples, for the cassette's live
# queue and for the A1-SID. measured_cpu_rate_smoke holds the end-to-end half --
# x2 stays x2 while the ACI makes sound, counted in ACI edges.
pom1_add_smoke_test(test_host_pacing_law host_pacing_law_test.cpp host_pacing_law)

# -- debug_edit_decisions_smoke: what a Memory Viewer edit is reported as -------
# Pure header. A viewer edit is a deposit on the bus, like `D012: C1` at the
# Monitor prompt; when the byte does not read back the user is told who answered.
add_executable(test_debug_edit_decisions debug_edit_decisions_smoke_test.cpp)
target_include_directories(test_debug_edit_decisions PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME debug_edit_decisions_smoke COMMAND test_debug_edit_decisions)
set_tests_properties(debug_edit_decisions_smoke PROPERTIES TIMEOUT 5)

# ── A file the user owns is replaced whole or not at all ─────────────────────
# Lot A of the POM2 comparison: pom1::writeFileAtomic (unique temporary, closed
# before it is checked, one rename), D64Image::save through it, the 1541
# answering `25, WRITE ERROR` to a SAVE that did not reach the host disk (it
# answered `00, OK`), the Juke-Box EEPROM flushed once and atomically instead of
# rewritten on every changed byte, and pom1::runGuarded turning an exception out
# of a thread body into a log line. Device sources only: no controller.
add_executable(test_file_safety
    file_safety_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/Drive1541.cpp
    ${CMAKE_SOURCE_DIR}/src/D64Image.cpp
    ${CMAKE_SOURCE_DIR}/src/JukeBox.cpp
    ${CMAKE_SOURCE_DIR}/src/Logger.cpp
    ${CMAKE_SOURCE_DIR}/src/ResourceLocator.cpp
    ${CMAKE_SOURCE_DIR}/src/SnapshotIO.cpp
)
target_include_directories(test_file_safety PRIVATE ${CMAKE_SOURCE_DIR}/src)
find_package(Threads REQUIRED)
target_link_libraries(test_file_safety PRIVATE Threads::Threads)
add_test(NAME file_safety_smoke COMMAND test_file_safety)
set_tests_properties(file_safety_smoke PROPERTIES TIMEOUT 30)

# ── Paths are UTF-8 at the OS boundary (src/Utf8Path.h) ─────────────────────
# Three pieces. The text guard refuses the narrow forms a scan can see
# (path::string(), fopen, fs::path(text), getenv of a path). The smoke test
# drives POM1's own loaders through a folder named in Latin, Cyrillic and kanji
# at once -- no single ANSI code page holds it -- and is the proof on Windows,
# where NO test binary carries a manifest: the tests' own sources follow the
# same rule as src/ (the guard scans tests/ too), so a checkout under
# C:\Users\<accented> works without one.
add_executable(test_utf8_paths
    utf8_paths_smoke_test.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_State.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_Machine.cpp
    ${CMAKE_SOURCE_DIR}/src/EmulationController_Cards.cpp
    ${CMAKE_SOURCE_DIR}/src/RewindBuffer.cpp
    ${CMAKE_SOURCE_DIR}/src/SnapshotPublisher.cpp
    ${CMAKE_SOURCE_DIR}/src/KeyboardController.cpp
    ${POM1_TEST_CORE_SOURCES}
)
target_include_directories(test_utf8_paths PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(test_utf8_paths PRIVATE libresidfp_static)
if(WIN32)
    target_link_libraries(test_utf8_paths PRIVATE ws2_32)
endif()
add_test(NAME utf8_paths_smoke COMMAND test_utf8_paths)
set_tests_properties(utf8_paths_smoke PROPERTIES TIMEOUT 60)

if(Python3_FOUND)
    add_test(NAME utf8_paths_sync
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/tools/check_utf8_paths.py"
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    add_test(NAME utf8_paths_selftest
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/tools/check_utf8_paths.py" --self-test)
    set_tests_properties(utf8_paths_sync utf8_paths_selftest PROPERTIES TIMEOUT 30)
endif()


# audio_mix_law -- the master stage (AudioMix.h): a mute or a volume change is a
# 5 ms ramp, never a step; gain comes before the clamp; a session that starts
# muted starts silent. Pure, then through the real AudioDevice::mixSources.
pom1_add_smoke_test(test_audio_mix_law audio_mix_law_test.cpp audio_mix_law TIMEOUT 10)

# wav_recorder_smoke -- WavRecorder.h: the 16-bit file (header, clamp, published
# only on close, nothing left on discard), the capture ring the audio thread
# pushes into, the cycle-to-sample clock, and a take recorded through the real
# AudioDevice::mixSources -- post-master, so a muted machine records silence.
pom1_add_smoke_test(test_wav_recorder wav_recorder_smoke_test.cpp wav_recorder_smoke TIMEOUT 10)

# apple1_terminal_smoke -- the Apple-1 terminal section as a model (the 40x24
# grid, its scroll, the cursor, the power-on sequence, the snapshot layout, the
# 280x192 rasteriser), out of Screen_ImGui, which no test binary links. The
# first step of the libretro core: a frontend with no ImGui can show the screen.
pom1_add_smoke_test(test_apple1_terminal apple1_terminal_smoke_test.cpp apple1_terminal_smoke
    TIMEOUT 10 ARGS "${CMAKE_SOURCE_DIR}")

# quick_slots_smoke -- QuickSlots.h: Ctrl+Alt+digit loads, with Shift saves, 0
# undoes the last load. Asserts against the real Apple1KeyMap that none of those
# chords types anything on the Apple-1, then save / load / undo / redo.
add_executable(test_quick_slots quick_slots_smoke_test.cpp ${CMAKE_SOURCE_DIR}/src/Apple1KeyMap.cpp)
target_include_directories(test_quick_slots PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME quick_slots_smoke COMMAND test_quick_slots)
set_tests_properties(quick_slots_smoke PROPERTIES TIMEOUT 10)

# ═════════════════════════════════════════════════════════════════════════════
# THE TWO BLOCKS BELOW MUST STAY LAST. Both walk DIRECTORY PROPERTY TESTS, which
# only holds what has been declared so far: a test added underneath them gets no
# lane label (so `ctest -L emulator`, the release gate, silently skips it) and
# no sanitizer timeout scaling (so the nightly reads red on a test that is only
# slow). Eight tests had ended up there. ADD NEW TESTS ABOVE THIS LINE.
# ═════════════════════════════════════════════════════════════════════════════

# ── Applying the lanes ───────────────────────────────────────────────────────
# Run last: DIRECTORY property TESTS only holds what has been declared so far.
# A name listed above but not declared in this configuration is NOT an error —
# the cc65 tests live inside if(NOT WIN32) and size_report_smoke inside
# if(Python3_FOUND) — so it is reported rather than fatal. A typo shows up in
# that same report, and shows up again as an emulator lane that needs cc65.
get_property(pom1_declared_lane_tests DIRECTORY PROPERTY TESTS)
set(pom1_lane_missing "")
foreach(pom1_lane_t IN LISTS POM1_DEVTOOLS_TESTS)
    if(NOT pom1_lane_t IN_LIST pom1_declared_lane_tests)
        list(APPEND pom1_lane_missing ${pom1_lane_t})
    endif()
endforeach()
set(pom1_lane_emulator 0)
set(pom1_lane_devtools 0)
foreach(pom1_lane_t IN LISTS pom1_declared_lane_tests)
    if(pom1_lane_t IN_LIST POM1_DEVTOOLS_TESTS)
        set_property(TEST ${pom1_lane_t} APPEND PROPERTY LABELS devtools)
        math(EXPR pom1_lane_devtools "${pom1_lane_devtools} + 1")
    else()
        set_property(TEST ${pom1_lane_t} APPEND PROPERTY LABELS emulator)
        math(EXPR pom1_lane_emulator "${pom1_lane_emulator} + 1")
    endif()
endforeach()
message(STATUS
    "POM1: test lanes — ${pom1_lane_emulator} emulator, ${pom1_lane_devtools} devtools")
if(pom1_lane_missing)
    message(STATUS
        "POM1: devtools tests not declared in this configuration: ${pom1_lane_missing}")
endif()

# ── Timeout scaling under sanitizers ─────────────────────────────────────────
# Every TIMEOUT above is sized for an optimised build. ASan/UBSan/TSan slow the
# emulated 6502 down by several times, and POM1's slowest tests boot a whole
# BASIC interpreter on it — applesoft_gen2_smoke and applesoft_tms9918_smoke
# both blew their 120 s budget on the first instrumented run here, which reads
# in CI as "the sanitizer job is red" when in fact it found nothing at all.
#
# A false red is worse than no job: it trains you to ignore the one report that
# was supposed to be believed. So scale every declared timeout instead of
# picking new numbers by hand in ninety places — the ratios between tests are
# already right, only the clock changed.
#
# The factor is MEASURED, not guessed, and it is far bigger than the usual
# 2-4x rule of thumb: ASan instruments every access to Memory's 64 KB array,
# which IS the 6502 interpreter's innermost loop. The emulated-CPU-bound tests
# slow down by at least 20x (applesoft_gen2_smoke: 31.6 s clean, still running
# past 600 s instrumented). 30x leaves real headroom on a slower CI runner, and
# costs nothing on the ~80 tests that finish under a second either way.
if(POM1_SANITIZE)
    get_property(pom1_declared_tests DIRECTORY PROPERTY TESTS)
    foreach(pom1_t IN LISTS pom1_declared_tests)
        get_test_property(${pom1_t} TIMEOUT pom1_tmo)
        if(pom1_tmo AND NOT pom1_tmo STREQUAL "NOTFOUND")
            math(EXPR pom1_scaled "${pom1_tmo} * 30")
            set_tests_properties(${pom1_t} PROPERTIES TIMEOUT ${pom1_scaled})
        endif()
    endforeach()
    message(STATUS "POM1: test timeouts scaled x30 for the sanitizer build")
endif()
