cmake_minimum_required(VERSION 3.16)

# Resolve version from git tag (preferred) or VERSION file (fallback).
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(PineForgeVersion)
pineforge_resolve_version()

project(PineForge
    VERSION ${PINEFORGE_VERSION_MMP}
    DESCRIPTION "Deterministic PineScript v6 backtest runtime, validated trade-for-trade against TradingView"
    LANGUAGES C CXX
)

# Generate <pineforge/version.h> from version.h.in. Lives in the build
# tree; installed alongside the curated headers below.
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/include/pineforge/version.h.in"
    "${CMAKE_CURRENT_BINARY_DIR}/include/pineforge/version.h"
    @ONLY
)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

# Build artefact layout
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

option(PINEFORGE_BUILD_TESTS "Build the C++ test suite" ON)
option(PINEFORGE_BUILD_EXAMPLES
    "Build the top-level Pine-free native examples under examples/native/" OFF)
# OFF builds the kernel alone: libpineforge.a then holds exactly the objects
# of PineForge::kernel, the source-only headers are not installed, and every
# Pine-bound target (corpus, tutorial, bench, the strategy.cpp example and
# the source-including tests) is skipped with a STATUS line.
option(PINEFORGE_BUILD_SOURCE_LAYER
    "Build the TradingView/Pine source-adapter layer (src/source)" ON)
option(PINEFORGE_BUILD_CORPUS_STRATEGIES
    "Build a strategy.so per .pine in corpus/ from its generated.cpp" OFF)
option(PINEFORGE_BUILD_TUTORIAL
    "Build the tutorial MACD strategy.so under tutorial/" ON)
option(PINEFORGE_BUILD_BATCH_RUNNER "Build the native batch runner" ${UNIX})
option(PINEFORGE_BUILD_LIVE_RUNNER
    "Build the native live runner (requires SQLite3, libcurl and OpenSSL)" OFF)
option(PINEFORGE_ENABLE_COVERAGE
    "Instrument the runtime + tests for source-level coverage (Clang or GCC)" OFF)
# Opt-in AddressSanitizer + UndefinedBehaviorSanitizer. Off by default
# (slows the runtime and is incompatible with bit-exact perf builds).
# Build with:
#   cmake -B build -DCMAKE_BUILD_TYPE=Debug -DPINEFORGE_ENABLE_SANITIZERS=ON
option(PINEFORGE_ENABLE_SANITIZERS
    "Build with AddressSanitizer + UndefinedBehaviorSanitizer" OFF)
# Opt-in strict conversion warnings. Off by default — would flood output.
# Build with:
#   cmake -B build -DPINEFORGE_STRICT_WARNINGS=ON
# to quantify implicit-conversion debt. Not -Werror; never fails the build.
option(PINEFORGE_STRICT_WARNINGS
    "Enable -Wconversion / -Wsign-conversion (does not imply -Werror)" OFF)
option(PINEFORGE_REQUIRE_ABI_RECEIPTS
    "Make receipt-backed ABI CTest rows fail instead of skip when evidence is missing" OFF)

# === Eigen3 ============================================================
# Used for matrix-typed PineScript (matrix.* API). Tries system install
# first; falls back to FetchContent.
find_package(Eigen3 3.3 QUIET)
if(NOT Eigen3_FOUND)
    message(STATUS "System Eigen not found, fetching via FetchContent...")
    include(FetchContent)
    FetchContent_Declare(
        eigen
        URL https://gitlab.com/libeigen/eigen/-/archive/3.4.0/eigen-3.4.0.tar.gz
        URL_HASH SHA256=8586084f71f9bde545ee7fa6d00288b264a2b7ac3607b974e54d13e7162c1c72
    )
    set(EIGEN_BUILD_DOC OFF CACHE BOOL "" FORCE)
    set(EIGEN_BUILD_TESTING OFF CACHE BOOL "" FORCE)
    set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(eigen)
else()
    message(STATUS "Found system Eigen: ${Eigen3_DIR}")
endif()

# === pineforge library =================================================
# The TradingView/Pine source-adapter layer. Nothing in the kernel list below
# includes a src/source header, so these TUs are appended
# only when PINEFORGE_BUILD_SOURCE_LAYER is ON.
set(PINEFORGE_SOURCE_LAYER_SOURCES src/source/pine_memory_plan.cpp
    src/source/magnifier_intrabars.cpp
    src/source/order_link.cpp
    src/source/order_link_calls.cpp
    src/source/order_link_book.cpp
    src/source/order_link_requests.cpp
    src/source/order_link_view.cpp
    src/source/pine_adapter.cpp
    src/source/pine_scheduler_native.cpp
    src/source/pine_scheduler.cpp
    src/source/pine_strategy_host.cpp
    src/source/session_words.cpp
    src/source/pine_strategy_commands.cpp
    src/source/pine_value_admission.cpp
    src/source/pine_aux_security.cpp
    src/source/pine_aux_finer_security.cpp
    src/source/pine_security_eval.cpp
    src/source/pine_state_hash.cpp
    src/source/save_pine_run.cpp
    src/source/save_pine_ta.cpp
    src/source/save_pine_map.cpp
    src/source/pine_ta_length.cpp
    src/source/pine_drawing.cpp src/source/pine_log.cpp)

# The kernel: the independent backtest + forward-execution state machine.
# These TUs never reach the source layer, so they also stand alone as
# PineForge::kernel.
set(PINEFORGE_KERNEL_SOURCES src/array.cpp
    src/checked_settings.cpp
    src/script_string.cpp
    src/c_abi.cpp
    src/run_failure.cpp
    src/native_c_host.cpp
    src/engine_aux_security.cpp
    src/aux_finer_feed.cpp
    src/engine_metrics.cpp
    src/engine_orders.cpp
    src/engine_execution.cpp
    src/engine_path_resolve.cpp
    src/engine_report.cpp
    src/report_replay.cpp
    src/engine_run.cpp
    src/engine_security.cpp
    src/runtime_context.cpp
    src/engine_state_hash.cpp
    src/engine_stream.cpp
    src/engine_trade_accessors.cpp
    src/pending_order_mirror.cpp
    src/native_order.cpp
    src/native_order_link.cpp
    src/order_machine.cpp
    src/order_run.cpp
    src/order_money.cpp
    src/memory_plan.cpp
    src/native_journal_codec.cpp
    src/engine_consumer.cpp
    src/save_run.cpp
    src/save_value.cpp
    src/save_ta.cpp
    src/market_driver.cpp
    src/native_execution_consumer.cpp
    src/command_scratch_production.cpp
    src/command_scratch_cache.cpp
    src/magnifier.cpp
    src/math.cpp
    src/matrix.cpp
    src/series.cpp
    src/session_time.cpp
    src/str_utils.cpp
    src/str_match.cpp
    src/ta_extremes_volume.cpp
    src/ta_misc.cpp
    src/ta_moving_averages.cpp
    src/ta_oscillators.cpp
    src/ta_volatility_trend.cpp
    src/timeframe.cpp
    src/timezone.cpp
    src/native_calendar.cpp
    src/period_by_prices.cpp
    src/trading_day.cpp
    src/trading_on_date.cpp
    src/trading_day_of_row.cpp
    src/bar_of_date.cpp

    src/shown_by_rows.cpp
    src/report_sink_writer.cpp
    src/report_sink_blocks.cpp
    src/report_sink_output.cpp
    src/sha256.cpp
    src/bar_csv.cpp
    src/native_run_spec.cpp
    src/native_fx_curve.cpp
    src/native_bar_views.cpp
    src/selected_report_view.cpp
    src/selected_window_plan.cpp
    src/selected_capacity_core.cpp
    src/selected_capacity_csv_reader.cpp
    src/selected_capacity_driver.cpp
    src/selected_capacity_source_rows.cpp
    src/selected_capacity_primary_rows.cpp
    src/selected_capacity_auxiliary_rows.cpp
    src/selected_capacity_script_bars.cpp
    src/selected_capacity_bytes.cpp
    src/selected_capacity_product.cpp
    src/selected_capacity_source_stage.cpp
    src/metrics_spill_curve.cpp
    src/report_scratch.cpp
    src/detail/o1_store.cpp
    src/detail/udt_graph.cpp
    src/scratch_arena.cpp
    src/live_memory.cpp
    src/heap_files.cpp
    src/heap_files_new.cpp
    src/run_quota.cpp
    src/script_store.cpp)
add_library(pineforge_kernel STATIC ${PINEFORGE_KERNEL_SOURCES}) # kernel-only archive: libpineforge.a's kernel objects and flags, for consumers that never speak Pine
add_library(PineForge::kernel ALIAS pineforge_kernel)
# So a find_package(PineForge) consumer spells it the same way an in-tree one
# does: PineForge::kernel, not PineForge::pineforge_kernel.
set_target_properties(pineforge_kernel PROPERTIES EXPORT_NAME kernel)

# libpineforge.a always carries the whole kernel, so linking `pineforge`
# alone never needs `pineforge_kernel`. The kernel TUs are compiled a second
# time for it rather than shared through an OBJECT library: identical flags,
# and no change to the archive's object set.
if(PINEFORGE_BUILD_SOURCE_LAYER)
    add_library(pineforge STATIC
        ${PINEFORGE_KERNEL_SOURCES}
        ${PINEFORGE_SOURCE_LAYER_SOURCES}
    )
else()
    add_library(pineforge STATIC ${PINEFORGE_KERNEL_SOURCES})
endif()

# Canonical alias for downstream find_package(PineForge) consumers.
add_library(PineForge::pineforge ALIAS pineforge)

# Every setting below is applied to both archives: the kernel objects must
# be compiled identically whichever library they end up in.
set(PINEFORGE_LIBRARY_TARGETS pineforge pineforge_kernel)

option(PINEFORGE_READ_COUNTERS "Enable box-only scratch and history observers" OFF)
if(PINEFORGE_READ_COUNTERS)
    foreach(_pf_library ${PINEFORGE_LIBRARY_TARGETS})
        target_compile_definitions(${_pf_library} PUBLIC PINEFORGE_READ_COUNTERS=1)
    endforeach()
endif()

foreach(_pf_library ${PINEFORGE_LIBRARY_TARGETS})
    # Hidden visibility by default — only symbols explicitly tagged with
    # PF_API in <pineforge/pineforge.h> are exported in any .so that
    # statically links libpineforge.a. Internal C++ classes (BacktestEngine,
    # ta::*, internal::*) remain hidden post-link.
    target_compile_options(${_pf_library} PRIVATE
        # Optimization level only for non-Debug configs — baking -O2 here
        # unconditionally would defeat -DCMAKE_BUILD_TYPE=Debug (no breakpoints
        # / inlined-away locals). The FP flags below stay unconditional because
        # parity depends on them in every build type.
        $<$<NOT:$<CONFIG:Debug>>:-O2>
        -fPIC
        -fvisibility=hidden
        -fvisibility-inlines-hidden
        -Wall
        -Wextra
        -Wpedantic
        -Wno-unused-parameter
        # Disable floating-point contraction (FMA generation). TradingView's
        # Pine runtime executes in JavaScript, which has no FMA primitive —
        # every multiply-add is two separately-rounded operations. With the
        # default -O2 + clang behaviour (`-ffp-contract=on` for in-statement
        # contraction) the engine emits FMA on ARM64 / AVX2, producing
        # results 1-2 ULP closer to the true value than Pine. That sounds
        # like a win but it's the wrong target — we want bit-exact parity
        # with TradingView, not "more accurate". The 1-2 ULP drift compounds
        # across hundreds of RMA iterations and can flip RSI threshold
        # crossings on close-call bars (see tests/test_ta_rma_warmup.cpp).
        # `-ffp-contract=off` forces the compiler to round each * and + to
        # IEEE-754 double independently, matching the Pine reference.
        -ffp-contract=off
        # Start every function on a 64-byte (cache-line) boundary. The per-bar
        # Pine path is front-end bound (Cortex-A725: 24-28 L1i refills
        # per 1,000 instructions, 31-32 % of cycles stalled on fetch), so its
        # speed hangs on where hot functions fall against cache lines and
        # fetch blocks, which any edit before them moves: never-executed
        # padding moved the 14 shared probes' cycles by a median 7.6-8.9 % (up
        # to 12 %) at identical instruction counts. Aligned, a function's
        # offset within its lines no longer depends on the code before it.
        # Lane LAYOUT1, over 13 padded layouts: 1.4-1.8 % fewer cycles and a
        # spread of 5.9-6.6 % instead of 7.5-9.0 %; the 100 public slots run
        # 0.9 % / 3.1 % faster (magnifier off / on); x86-64 GCC simulates 8 %
        # fewer L1i misses; Apple silicon is neutral. That narrows the layout
        # lottery without ending it: one layout still lands a few percent
        # either way. Defaults were 16 bytes (GCC) and 4 (Apple clang); code
        # +3 %, no added instruction executes, no value moves. Library
        # objects only; a consumer's own code keeps its compiler's default.
        $<$<NOT:$<CONFIG:Debug>>:-falign-functions=64>
    )

    # The same rule travels to every consumer. A strategy translation unit
    # (a corpus / bench / tutorial generated.cpp, or anything a downstream
    # find_package(PineForge) project links) inlines the header-side
    # arithmetic -- ta::* classes, series math -- next to the generated Pine
    # expressions, so compiled with contraction on it fuses the multiply-adds
    # the library's own objects never fuse. INTERFACE, not PUBLIC: the
    # library's own flags above stay exactly as they are. install(EXPORT)
    # carries it into PineForgeTargets.cmake.
    target_compile_options(${_pf_library} INTERFACE -ffp-contract=off)
    # src/strategy_history_policy.hpp (compiled into engine_report.cpp, a kernel
    # source) resolves the strategy module's export with dladdr/dlopen/dlsym, so
    # every consumer of either archive links the dynamic loader library; it is
    # empty on platforms that fold it into libc.
    target_link_libraries(${_pf_library} PUBLIC ${CMAKE_DL_LIBS})
    # Clang stops parsing at 256 nested brackets, parentheses and braces
    # (-fbracket-depth), and codegen transpiles Pine whose C++ nests deeper:
    # nested calls, long `+` / `and` chains and nested blocks fail past about
    # 250 levels, `not` chains past about 125. Every clang-compiled consumer
    # TU gets 1024. Measured on the 312 corpus strategy TUs: byte-identical
    # objects with and without it (clang 18, Apple clang 17) and the
    # same compile time (summed CPU-time ratio 1.0002 and 0.9998 in the two
    # orders on idle cores with clang 18). GCC has no such limit and no such flag.
    target_compile_options(${_pf_library} INTERFACE
        $<$<COMPILE_LANG_AND_ID:CXX,Clang,AppleClang>:-fbracket-depth=1024>)

    target_include_directories(${_pf_library}
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/include>
            $<INSTALL_INTERFACE:include>
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )

    target_link_libraries(${_pf_library} PUBLIC Eigen3::Eigen)
endforeach()

# === Selected primary planner C bridge =================================
# A standalone shared helper for callers that cannot link C++ (Python ctypes):
# the C bridge over pineforge::plan_selected_primary and nothing else. Its one
# source is deliberately NOT in PINEFORGE_KERNEL_SOURCES, so neither
# libpineforge.a nor PineForge::kernel gains a source or a symbol. It links the
# kernel archive PRIVATE (the planner and the native calendar it stands on) and
# includes one header of the source layer, so no source-layer object, strategy or
# compiled-strategy export is part of it. PF_API symbols are exported through the
# same hidden-visibility rule the runtime uses. C++ callers keep linking
# PineForge::kernel. Test registration is not here (tests/CMakeLists.txt).
add_library(pineforge_window_plan SHARED src/selected_window_plan_c.cpp)
add_library(PineForge::window_plan ALIAS pineforge_window_plan)
set_target_properties(pineforge_window_plan PROPERTIES
    EXPORT_NAME window_plan
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)
# PF_API is dllexport on Windows only under this definition.
target_compile_definitions(pineforge_window_plan PRIVATE PINEFORGE_BUILD_SHARED)
target_compile_options(pineforge_window_plan PRIVATE
    $<$<NOT:$<CONFIG:Debug>>:-O2>
    -fPIC
    -fvisibility=hidden
    -fvisibility-inlines-hidden
    -Wall
    -Wextra
    -Wpedantic
    -Wno-unused-parameter
    # The kernel's rule, see the library loop above: no FMA contraction.
    -ffp-contract=off
)
target_include_directories(pineforge_window_plan
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_link_libraries(pineforge_window_plan PRIVATE pineforge_kernel)

# The helper and its manifest install to these literal locations in every CMake configuration, whatever the install directory variables are set to; consumers look only here.
set(_pf_sa_helper_path "bin/pineforge-selected-admit")
set(_pf_sa_manifest_path "share/pineforge/pineforge-selected-admit.manifest.json")
file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/docker/run_failure_codes.json" _pf_sa_catalog_sha)
file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/tools/selected_admit/DESCRIPTOR-V1.md" _pf_sa_spec_sha)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/docker/run_failure_codes.json"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/selected_admit/DESCRIPTOR-V1.md")
set(_pf_sa_have_source 0)
set(_pf_sa_stage_sources "")
set(_pf_sa_stages_json "[\"selected\"]")
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/selected_admit/stage_source.cpp")
    set(_pf_sa_have_source 1)
    set(_pf_sa_stage_sources tools/selected_admit/stage_source.cpp)
    set(_pf_sa_stages_json "[\"source\",\"selected\"]")
endif()
if(PINEFORGE_VERSION_DIRTY)
    set(_pf_sa_dirty 1)
else()
    set(_pf_sa_dirty 0)
endif()
function(pineforge_add_selected_admit target identity_unit identity_definition)
    add_executable(${target} tools/selected_admit/main.cpp
        tools/selected_admit/stage_selected.cpp ${_pf_sa_stage_sources} ${identity_unit})
    string(REPLACE "_" "-" _pf_sa_output "${target}")
    set_target_properties(${target} PROPERTIES OUTPUT_NAME "${_pf_sa_output}")
    target_link_libraries(${target} PRIVATE pineforge_kernel)
    target_compile_options(${target} PRIVATE -ffp-contract=off -Wall -Wextra -Wpedantic)
    target_compile_definitions(${target} PRIVATE
        "PF_SELECTED_ADMIT_DIRTY=${_pf_sa_dirty}"
        "PF_SELECTED_ADMIT_HAVE_STAGE_SOURCE=${_pf_sa_have_source}"
        "PF_SELECTED_ADMIT_HELPER_PATH=\"${_pf_sa_helper_path}\""
        "PF_SELECTED_ADMIT_SPEC_SHA256=\"${_pf_sa_spec_sha}\""
        "PF_SELECTED_ADMIT_CATALOG_SHA256=\"${_pf_sa_catalog_sha}\""
        ${identity_definition})
    if(PINEFORGE_ENABLE_COVERAGE)
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
            target_compile_options(${target} PRIVATE -fprofile-instr-generate -fcoverage-mapping)
        elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU")
            target_compile_options(${target} PRIVATE --coverage -fprofile-arcs -ftest-coverage)
        endif()
    endif()
endfunction()
pineforge_add_selected_admit(pineforge_selected_admit tools/selected_admit/identity_shipped.cpp "")
if(PINEFORGE_BUILD_TESTS)
    set(PINEFORGE_SELECTED_ADMIT_TEST_GIT_SHA "0123456789abcdef0123456789abcdef01234567")
    pineforge_add_selected_admit(pineforge_selected_admit_test_identity
        tools/selected_admit/identity_test.cpp
        "PF_SELECTED_ADMIT_TEST_GIT_SHA=\"${PINEFORGE_SELECTED_ADMIT_TEST_GIT_SHA}\"")
endif()

# === Coverage instrumentation (opt-in) =================================
# Build with:
#   cmake -B build -DCMAKE_BUILD_TYPE=Debug -DPINEFORGE_ENABLE_COVERAGE=ON
# then drive the report via `bash scripts/coverage.sh`. Clang emits
# llvm-profile (.profraw) which `llvm-cov` consumes; GCC emits .gcda /
# .gcno which `gcov` / `gcovr` / `lcov` consume.
if(PINEFORGE_ENABLE_COVERAGE)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set(_pf_cov_flags -fprofile-instr-generate -fcoverage-mapping)
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU")
        set(_pf_cov_flags --coverage -fprofile-arcs -ftest-coverage)
    else()
        message(FATAL_ERROR
            "PINEFORGE_ENABLE_COVERAGE requires Clang or GCC (got ${CMAKE_CXX_COMPILER_ID})")
    endif()
    foreach(_pf_library ${PINEFORGE_LIBRARY_TARGETS})
        target_compile_options(${_pf_library} PRIVATE ${_pf_cov_flags})
        target_link_options(${_pf_library} PUBLIC ${_pf_cov_flags})
    endforeach()
    message(STATUS "Coverage instrumentation: ${_pf_cov_flags}")
endif()

# === Sanitizers (opt-in) ==============================================
# ASan + UBSan. Link options are PUBLIC so anything linking libpineforge.a
# (tests, corpus strategy.so) picks up the runtime.
if(PINEFORGE_ENABLE_SANITIZERS)
    foreach(_pf_library ${PINEFORGE_LIBRARY_TARGETS})
        # Compile options must be PUBLIC, not PRIVATE: a consumer TU (test, strategy
        # .so) that links the instrumented library but compiles WITHOUT -fsanitize
        # gets a different Eigen alignment view than matrix.cpp, so an Eigen matrix
        # allocated in the library and freed (header-inlined) in the consumer hits a
        # cross-TU aligned-free mismatch -> ASan "bad-free" (seen on Linux; masked by
        # macOS's allocator). PUBLIC keeps instrumentation consistent everywhere.
        # -fno-sanitize-recover: a UBSan error stops the process on its own. With
        # recoverable checks the stop depends on the runtime applying
        # UBSAN_OPTIONS halt_on_error=1; when the first report falls where every
        # descriptor is taken, those options do not apply and the process runs on
        # (tests/test_sanitizer_halt_probe.cpp).
        target_compile_options(${_pf_library} PUBLIC
            -fsanitize=address,undefined -fno-sanitize-recover=undefined
            -fno-omit-frame-pointer)
        target_link_options(${_pf_library} PUBLIC -fsanitize=address,undefined)
        # Belt-and-suspenders: disable Eigen's manual over-alignment under the
        # sanitizer build so Eigen uses plain malloc/free (no offset pointers to
        # mis-free). Sanitizer-lane only; normal builds keep full alignment.
        target_compile_definitions(${_pf_library} PUBLIC EIGEN_MAX_ALIGN_BYTES=0)
    endforeach()
    message(STATUS "Sanitizers: -fsanitize=address,undefined (Eigen alignment disabled)")
endif()

# === Strict warnings (opt-in) =========================================
if(PINEFORGE_STRICT_WARNINGS)
    foreach(_pf_library ${PINEFORGE_LIBRARY_TARGETS})
        target_compile_options(${_pf_library} PRIVATE -Wconversion -Wsign-conversion)
    endforeach()
    message(STATUS "Strict warnings: -Wconversion -Wsign-conversion")
endif()

# === Tests =============================================================
if(PINEFORGE_BUILD_TESTS)
    enable_testing()
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    execute_process(COMMAND "${Python3_EXECUTABLE}" -B -c "import numpy"
        RESULT_VARIABLE _pf_numpy_import OUTPUT_QUIET ERROR_QUIET)
    if(NOT _pf_numpy_import STREQUAL "0")
        message(STATUS "NOT COMPARED: configured Python cannot import NumPy; NumPy CSV timestamp test not registered")
    endif()
    add_subdirectory(tests)

    # L0 bar-identity lane, row 1 (spec §10.1): aggregates a 1m OHLCV CSV to
    # a target timeframe with the engine's own TimeframeAggregator, for
    # scripts/bar_identity_lane.py to diff against the graded derived 15m
    # chart feed. Same FP flags as the test targets above (-ffp-contract=off)
    # so this tool's own rounding matches the engine's bit-for-bit.
    add_executable(aggregate_feed tools/aggregate_feed.cpp)
    target_link_libraries(aggregate_feed PRIVATE pineforge)
    target_compile_options(aggregate_feed PRIVATE -ffp-contract=off)
endif()

# === Tutorial strategy (opt-out) =======================================
if(PINEFORGE_BUILD_TUTORIAL AND NOT PINEFORGE_BUILD_SOURCE_LAYER)
    message(STATUS
        "Tutorial strategy skipped: it is Pine-bound and "
        "PINEFORGE_BUILD_SOURCE_LAYER is OFF")
elseif(PINEFORGE_BUILD_TUTORIAL)
    add_subdirectory(tutorial)
endif()

# === Native examples (opt-in) =========================================
# Standalone, Pine-free C++ hosts under examples/native/. Two of them are
# also built as loadable MODULEs by the live runner; this option adds the
# executable form plus a "hello, kernel" host, and their CTest rows.
if(PINEFORGE_BUILD_EXAMPLES)
    add_subdirectory(examples/native)
endif()

# === Corpus strategies (opt-in) ========================================
if(PINEFORGE_BUILD_CORPUS_STRATEGIES AND NOT PINEFORGE_BUILD_SOURCE_LAYER)
    message(STATUS
        "Corpus strategies skipped: every generated.cpp is Pine-bound and "
        "PINEFORGE_BUILD_SOURCE_LAYER is OFF")
elseif(PINEFORGE_BUILD_CORPUS_STRATEGIES)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/corpus/CMakeLists.txt")
        add_subdirectory(corpus)
    else()
        message(FATAL_ERROR
            "PINEFORGE_BUILD_CORPUS_STRATEGIES=ON but corpus/CMakeLists.txt is missing. "
            "Init the private validation submodule (maintainers): "
            "  git submodule update --init --checkout corpus\n"
            "See CONTRIBUTING.md.")
    endif()
endif()

# === Bench strategies (opt-in) ========================================
# Builds one strategy.dylib/.so per bench strategy from committed generated.cpp.
# Requires the private benchmarks/assets submodule:
#   git submodule update --init --checkout benchmarks/assets
# Build with:
#   cmake -B build -DPINEFORGE_BUILD_BENCH_STRATEGIES=ON
#   cmake --build build --target bench_strategies -j 4
option(PINEFORGE_BUILD_BENCH_STRATEGIES
    "Build benchmarks bench strategies (.dylib/.so per strategy)" OFF)
if(PINEFORGE_BUILD_BENCH_STRATEGIES AND NOT PINEFORGE_BUILD_SOURCE_LAYER)
    message(STATUS
        "Bench strategies skipped: every generated.cpp is Pine-bound and "
        "PINEFORGE_BUILD_SOURCE_LAYER is OFF")
elseif(PINEFORGE_BUILD_BENCH_STRATEGIES)
    set(_bench_strat_cmake
        "${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/assets/strategies/CMakeLists.txt")
    if(EXISTS "${_bench_strat_cmake}")
        add_subdirectory(benchmarks/assets/strategies)
        # Maintainer-local closed slots (third-party TradingView, never public):
        # built into the same bench_strategies target when the root exists.
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/assets-closed/strategies/CMakeLists.txt")
            add_subdirectory(benchmarks/assets-closed/strategies)
        endif()
    else()
        message(FATAL_ERROR
            "PINEFORGE_BUILD_BENCH_STRATEGIES=ON but "
            "benchmarks/assets/strategies/CMakeLists.txt is missing.\n"
            "Init the private assets submodule (maintainers):\n"
            "  git submodule update --init --checkout benchmarks/assets\n"
            "See CONTRIBUTING.md.")
    endif()
endif()

option(PINEFORGE_BENCH "Build the memory gate workload (Linux LP64)" OFF)
if(PINEFORGE_BENCH)
    if(NOT PINEFORGE_BUILD_SOURCE_LAYER OR NOT CMAKE_SYSTEM_NAME STREQUAL "Linux"
       OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
        message(FATAL_ERROR "The memory workload requires Linux LP64 and the source layer")
    endif()
    add_executable(history_mix_mfi_rci_median bench/history_mix_mfi_rci_median.cpp)
    target_link_libraries(history_mix_mfi_rci_median PRIVATE PineForge::pineforge)
    target_compile_options(history_mix_mfi_rci_median PRIVATE -ffp-contract=off)
    # Count creations before scratch unlinks the inode, including on the parent.
    target_link_options(history_mix_mfi_rci_median PRIVATE
        -Wl,--wrap=mkstemp -Wl,--wrap=mkstemp64)
    if(PINEFORGE_READ_COUNTERS)
        target_link_options(history_mix_mfi_rci_median PRIVATE
            -Wl,--wrap=pread -Wl,--wrap=pread64 -Wl,--wrap=pwrite -Wl,--wrap=pwrite64
            -Wl,--wrap=fsync -Wl,--wrap=fdatasync -Wl,--wrap=sync_file_range)
    endif()
endif()

# === Speed bench (opt-in) =============================================
# Google Benchmark target for per-strategy PineForge timing.
# Build with: cmake -B build -DPINEFORGE_BUILD_SPEED_BENCH=ON
# Requires bench-built strategy dylibs alongside generated.cpp in assets/strategies/.
# Build bench strategies first: cmake --build build --target bench_strategies
option(PINEFORGE_BUILD_SPEED_BENCH "Build benchmarks/speed GBench target" OFF)
if(PINEFORGE_BUILD_SPEED_BENCH)
    add_subdirectory(benchmarks/speed)
endif()

# === Install / package config =========================================
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

install(TARGETS pineforge pineforge_kernel pineforge_window_plan
    EXPORT PineForgeTargets
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
get_filename_component(_pf_sa_helper_install_dir "${_pf_sa_helper_path}" DIRECTORY)
install(TARGETS pineforge_selected_admit RUNTIME DESTINATION "${_pf_sa_helper_install_dir}")
install(CODE "
set(PF_SA_HELPER_PATH [==[${_pf_sa_helper_path}]==])
set(PF_SA_MANIFEST_PATH [==[${_pf_sa_manifest_path}]==])
set(PF_SA_VERSION_FULL [==[${PINEFORGE_VERSION_FULL}]==])
set(PF_SA_VERSION [==[${PINEFORGE_VERSION_MMP}]==])
set(PF_SA_GIT_SHA [==[${PINEFORGE_VERSION_GIT_SHA}]==])
set(PF_SA_DIRTY [==[${PINEFORGE_VERSION_DIRTY}]==])
set(PF_SA_SPEC_SHA256 [==[${_pf_sa_spec_sha}]==])
set(PF_SA_CATALOG_SHA256 [==[${_pf_sa_catalog_sha}]==])
set(PF_SA_STAGES_JSON [==[${_pf_sa_stages_json}]==])
")
install(SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/cmake/PineForgeSelectedAdmitManifest.cmake")

if(PINEFORGE_BUILD_SOURCE_LAYER)
    install(DIRECTORY include/pineforge
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
        FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp"
    )
else()
    # Kernel-only: the source-adapter headers declare a layer this archive
    # does not contain, so installing them would hand a consumer link errors
    # instead of a compile error.
    install(DIRECTORY include/pineforge
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
        FILES_MATCHING
            PATTERN "*.h" PATTERN "*.hpp"
            PATTERN "source" EXCLUDE
            PATTERN "compat" EXCLUDE
    )
endif()

# Generated version header — installed alongside the curated ones.
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/include/pineforge/version.h"
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/pineforge
)

install(EXPORT PineForgeTargets
    FILE PineForgeTargets.cmake
    NAMESPACE PineForge::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/PineForge
)

configure_package_config_file(
    cmake/PineForgeConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/PineForgeConfig.cmake"
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/PineForge
)

write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/PineForgeConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)

install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/PineForgeConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/PineForgeConfigVersion.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/PineForge
)

if(PINEFORGE_BUILD_BATCH_RUNNER OR PINEFORGE_BUILD_LIVE_RUNNER)
    add_subdirectory(runner)
endif()

# === The C++ compiler in a small container =============================
# docker/entrypoint.sh puts this library in front of g++'s programs (LD_PRELOAD), so
# nothing links it and no CMake package names it. It carries its part of the C++ library
# itself, for the assembler and the linker have none, and shows only the few functions
# that it stands in front of, without the parts that these don't reach. A sanitizer keeps the heap itself.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT PINEFORGE_ENABLE_SANITIZERS)
    add_library(pineforge_compile_heap SHARED docker/compile_heap.cpp)
    target_compile_options(pineforge_compile_heap PRIVATE
        $<$<NOT:$<CONFIG:Debug>>:-O2>
        -fno-builtin
        -fvisibility=hidden
        -Wall
        -Wextra
        -Wpedantic
    )
    target_link_libraries(pineforge_compile_heap PRIVATE pineforge_kernel)
    target_link_options(pineforge_compile_heap PRIVATE
        -static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL -Wl,--no-undefined -Wl,--gc-sections)
    install(TARGETS pineforge_compile_heap LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR})
endif()

# === Summary ===========================================================
message(STATUS "")
message(STATUS "PineForge ${PINEFORGE_VERSION_FULL}")
message(STATUS "  build type:        ${CMAKE_BUILD_TYPE}")
message(STATUS "  C++ standard:      ${CMAKE_CXX_STANDARD}")
message(STATUS "  install prefix:    ${CMAKE_INSTALL_PREFIX}")
message(STATUS "  build tests:       ${PINEFORGE_BUILD_TESTS}")
message(STATUS "  build tutorial:    ${PINEFORGE_BUILD_TUTORIAL}")
message(STATUS "  build examples:    ${PINEFORGE_BUILD_EXAMPLES}")
message(STATUS "  build corpus:      ${PINEFORGE_BUILD_CORPUS_STRATEGIES}")
message(STATUS "  build live runner: ${PINEFORGE_BUILD_LIVE_RUNNER}")
message(STATUS "  build src layer:   ${PINEFORGE_BUILD_SOURCE_LAYER}")
message(STATUS "  build bench strat: ${PINEFORGE_BUILD_BENCH_STRATEGIES}")
message(STATUS "")

# The pull-request parity subset as ONE target. scripts/check_corpus_parity.sh
# --subset passes the subset's strategy targets here and builds this target.
# Named one by one on a build command line, a Makefile generator builds targets
# serially; as the dependencies of one target they build in parallel. A name
# the corpus does not define stops the generation.
set(PINEFORGE_CORPUS_PARITY_SUBSET_TARGETS "" CACHE STRING
    "Strategy targets of the parity subset (set by scripts/check_corpus_parity.sh)")
if(PINEFORGE_BUILD_CORPUS_STRATEGIES AND PINEFORGE_CORPUS_PARITY_SUBSET_TARGETS)
    add_custom_target(pineforge_corpus_parity_subset)
    add_dependencies(pineforge_corpus_parity_subset
        ${PINEFORGE_CORPUS_PARITY_SUBSET_TARGETS})
endif()

# === Flags that only some compilers know ===============================
# GCC for x86-64 clears a struct of more than about 80 bytes with `rep stos` and
# copies one of more than 256 with `rep movs`. Either takes some 30 cycles before
# its first byte, and every bar and every fill does several. Plain 16-byte moves
# do the same sooner; no value changes. A compiler that doesn't know a flag builds
# as before.
include(CheckCXXCompilerFlag)
foreach(_pf_flag
        -mmemset-strategy=vector_loop:512:noalign,libcall:-1:noalign
        -mmemcpy-strategy=vector_loop:512:noalign,libcall:-1:noalign)
    string(MAKE_C_IDENTIFIER "PINEFORGE_CXX_KNOWS${_pf_flag}" _pf_known)
    check_cxx_compiler_flag("${_pf_flag}" ${_pf_known})
    if(${_pf_known})
        foreach(_pf_library ${PINEFORGE_LIBRARY_TARGETS})
            target_compile_options(${_pf_library} PRIVATE $<$<NOT:$<CONFIG:Debug>>:${_pf_flag}>)
        endforeach()
    endif()
endforeach()

# === Libraries compiled from counts ====================================
# Only with PINEFORGE_PROFILE (cmake/PineForgeProfile.cmake). Behind each library stand
# the sources of the program that it is counted with. They lie in this repository and
# make their own bars.
include(PineForgeProfile)
if(PINEFORGE_BUILD_SOURCE_LAYER)
    pineforge_profile(pineforge tools/usual_orders.cpp tutorial/macd/generated.cpp)
else()
    pineforge_profile(pineforge tools/usual_orders.cpp)
endif()
pineforge_profile(pineforge_kernel tools/usual_orders.cpp)

# === The code of a script's drawings ===================================
# Only the layer for scripts has it. A program that links a library without that
# layer compiles the code itself (include/pineforge/drawing.hpp).
if(PINEFORGE_BUILD_SOURCE_LAYER)
    target_compile_definitions(pineforge INTERFACE PINEFORGE_DRAWINGS_IN_LIBRARY=1)
endif()

# === The functions of a bar side by side ===============================
# A bar runs through several hundred of the library's functions, 0.7 of its 14 MB of
# code. Where they stand depends on all other code in the link, and that alone moves
# a bar's time by 4 to 20 %. src/function_order.txt puts them side by side in a fixed
# order; scripts/make_function_order.py writes it.
include(PineForgeFunctionOrder)
pineforge_function_order("${CMAKE_CURRENT_SOURCE_DIR}/src/function_order.txt" ${PINEFORGE_LIBRARY_TARGETS})

# === Code behind many early returns ====================================
# GCC guesses how often each part of a function runs. Behind some ten early returns it
# takes the rest of the function for rare and builds it for size, with slow copies and
# more calls; a fill passes about thirty of them. This moves the border so far down
# that only what is marked as rare is built that way. No value changes. Measured on
# x86-64, so other processors keep what they have. GCC may drop such a parameter with
# any version, and a name it doesn't know stops the build, so it is asked first.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    set(_pf_flag --param=hot-bb-frequency-fraction=1000000000)
    check_cxx_compiler_flag(${_pf_flag} PINEFORGE_CXX_KNOWS_RARE_BORDER)
    if(PINEFORGE_CXX_KNOWS_RARE_BORDER)
        foreach(_pf_library ${PINEFORGE_LIBRARY_TARGETS})
            target_compile_options(${_pf_library} PRIVATE $<$<NOT:$<CONFIG:Debug>>:${_pf_flag}>)
        endforeach()
    endif()
endif()

# === Checks that only some systems' compilers add ======================
# Ubuntu's GCC adds four checks without being asked: a guard word on the stack, probes
# into large frames, a mark at each function's entry and a length check in copies.
# Debian's, which builds the released x86-64 library, adds none of them. With this
# every build has the code that is released. No value changes. If CMAKE_CXX_FLAGS asks
# for one of the checks, all of them stay as they are.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$"
   AND NOT CMAKE_CXX_FLAGS MATCHES "stack-protector|stack-clash|cf-protection|FORTIFY")
    foreach(_pf_library ${PINEFORGE_LIBRARY_TARGETS})
        target_compile_options(${_pf_library} PRIVATE
            "$<$<NOT:$<CONFIG:Debug>>:-fno-stack-protector;-fno-stack-clash-protection;-fcf-protection=none;-U_FORTIFY_SOURCE>")
    endforeach()
endif()
