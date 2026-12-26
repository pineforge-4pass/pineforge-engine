# Directory options reach only the targets below them, so this stands above every runner target.
option(PINEFORGE_LIVE_TSAN "Instrument all native runner targets with ThreadSanitizer" OFF)
if(PINEFORGE_LIVE_TSAN)
    if(PINEFORGE_ENABLE_SANITIZERS)
        message(FATAL_ERROR "Runner ThreadSanitizer must use a separate build from ASan/UBSan")
    endif()
    add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
    add_link_options(-fsanitize=thread)
endif()
# Both programs look for the market profiles from their own place, <prefix>/bin, so the build tree
# has them where an installation has them.
set(_pf_market_profiles share/pineforge/market-profiles)
file(GLOB _pf_market_profile_files CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/${_pf_market_profiles}/*.json")
foreach(_pf_market_profile IN LISTS _pf_market_profile_files)
    get_filename_component(_pf_market_profile_name "${_pf_market_profile}" NAME)
    configure_file("${_pf_market_profile}"
        "${CMAKE_BINARY_DIR}/${_pf_market_profiles}/${_pf_market_profile_name}" COPYONLY)
endforeach()
# An installation has the profiles, and the licences of the open lists that some of their days come from.
set(_pf_market_profile_installed FILES_MATCHING PATTERN "*.json" PATTERN "*-LICENSE" PATTERN "*-NOTICE")
if(PINEFORGE_BUILD_BATCH_RUNNER)
    add_executable(pineforge-run
        batch_main.cpp batch_json.cpp batch_run.cpp batch_bars.cpp batch_feeds.cpp
        batch_sink.cpp batch_scan.cpp batch_report.cpp batch_replay.cpp batch_provenance.cpp batch_window.cpp
        batch_memory.cpp symbol_file.cpp)
    target_compile_features(pineforge-run PRIVATE cxx_std_17)
    target_compile_options(pineforge-run PRIVATE -Wall -Wextra -Wpedantic -ffp-contract=off)
    target_include_directories(pineforge-run PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_link_libraries(pineforge-run PRIVATE PineForge::pineforge ${CMAKE_DL_LIBS})
    # The planner links its own kernel. It must not participate in resolving
    # calls made *inside* a subsequently loaded strategy module.
    add_dependencies(pineforge-run pineforge_window_plan)
    target_compile_definitions(pineforge-run PRIVATE
        PF_BATCH_PLANNER_PATH="${CMAKE_INSTALL_LIBDIR}/$<TARGET_FILE_NAME:pineforge_window_plan>")
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_link_options(pineforge-run PRIVATE "-Wl,--exclude-libs,ALL")
    endif()
    if(PINEFORGE_BUILD_TESTS)
        add_executable(test_batch_scan batch_scan_test.cpp batch_scan.cpp batch_json.cpp)
        target_include_directories(test_batch_scan PRIVATE ${PROJECT_SOURCE_DIR}/src)
        target_link_libraries(test_batch_scan PRIVATE PineForge::pineforge)
        # The same program with what only a test sets: its clock, its container, how its supervisor
        # starts and a trace of the rows.
        get_target_property(_pf_batch_sources pineforge-run SOURCES)
        add_executable(pineforge-run-test ${_pf_batch_sources})
        target_compile_features(pineforge-run-test PRIVATE cxx_std_17)
        target_compile_options(pineforge-run-test PRIVATE -Wall -Wextra -Wpedantic -ffp-contract=off)
        target_include_directories(pineforge-run-test PRIVATE ${PROJECT_SOURCE_DIR}/src)
        target_link_libraries(pineforge-run-test PRIVATE PineForge::pineforge ${CMAKE_DL_LIBS})
        add_dependencies(pineforge-run-test pineforge_window_plan)
        target_compile_definitions(pineforge-run-test PRIVATE PINEFORGE_TEST_PROGRAM
            PF_BATCH_PLANNER_PATH="${CMAKE_INSTALL_LIBDIR}/$<TARGET_FILE_NAME:pineforge_window_plan>")
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            target_link_options(pineforge-run-test PRIVATE "-Wl,--exclude-libs,ALL" "-Wl,--wrap=fdatasync,--wrap=sync_file_range")
        endif()
        add_test(NAME test_batch_shipped_switches
            COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_shipped_switches.py
                $<TARGET_FILE:pineforge-run> $<TARGET_FILE:pineforge-run-test> PF_BATCH_CLOCK
                PF_BATCH_DIAGNOSTIC_FD PF_BATCH_TEST_ARRAY PF_BATCH_TEST_GROUP PF_BATCH_TEST_LOAD
                PF_BATCH_TEST_NO_DISK PF_BATCH_TEST_SUPERVISOR)
        # Reuse the existing module without the auxiliary setter.
        if(TARGET run_json_stdout_strategy AND NOT PINEFORGE_LIVE_TSAN)  # Python loads the two modules below; it cannot load one built for ThreadSanitizer
            add_library(batch_aux_security_strategy MODULE
                ${PROJECT_SOURCE_DIR}/tests/batch_aux_security_strategy.cpp)
            target_link_libraries(batch_aux_security_strategy PRIVATE PineForge::pineforge)
            target_compile_options(batch_aux_security_strategy PRIVATE -ffp-contract=off)
            foreach(case read pair dangling empty tf_word tf_negative tf_range missing rejected cut ctypes)
                add_test(NAME test_batch_aux_security_${case}
                    COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_aux_security.py
                        ${case} $<TARGET_FILE:pineforge-run> $<TARGET_FILE:batch_aux_security_strategy>
                        $<TARGET_FILE:run_json_stdout_strategy>)
            endforeach()
            if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
                # The same strategy in a library without the function that lends the finer bars.
                add_library(batch_aux_security_copied_strategy MODULE
                    ${PROJECT_SOURCE_DIR}/tests/batch_aux_security_strategy.cpp)
                target_link_libraries(batch_aux_security_copied_strategy PRIVATE PineForge::pineforge)
                target_compile_options(batch_aux_security_copied_strategy PRIVATE -ffp-contract=off)
                target_link_options(batch_aux_security_copied_strategy PRIVATE
                    "-Wl,--version-script=${PROJECT_SOURCE_DIR}/tests/batch_aux_security_copied.exports")
                add_test(NAME test_batch_aux_security_long
                    COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_aux_security.py
                        long $<TARGET_FILE:pineforge-run>
                        $<TARGET_FILE:batch_aux_security_copied_strategy>
                        $<TARGET_FILE:batch_aux_security_strategy>)
            endif()
            # That module has no memory limit setter either.
            foreach(case minimum usage flag report paths missing unset entrypoint array_elements matrix_elements map_pairs)
                add_test(NAME test_batch_memory_limit_${case}
                    COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_memory_limit.py
                        ${case} $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:batch_aux_security_strategy>
                        $<TARGET_FILE:run_json_stdout_strategy>)
            endforeach()
            # The number is that of the plain program, so not under a checker that adds its own.
            if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT PINEFORGE_ENABLE_SANITIZERS
               AND NOT PINEFORGE_ENABLE_COVERAGE AND NOT PINEFORGE_LIVE_TSAN)
                # It holds the whole engine, as a released module does.
                add_library(batch_process_memory_strategy MODULE
                    ${PROJECT_SOURCE_DIR}/tests/batch_process_memory_strategy.cpp)
                target_link_libraries(batch_process_memory_strategy PRIVATE PineForge::pineforge)
                target_link_options(batch_process_memory_strategy PRIVATE
                    "-Wl,--whole-archive" "$<TARGET_FILE:pineforge>" "-Wl,--no-whole-archive")
                target_compile_options(batch_process_memory_strategy PRIVATE -ffp-contract=off)
                # A row symbols_N_B has N other symbols with B bars each, a row files_B_N a chart with B bars and N other symbols.
                # A row names_N_L_C has N waiting orders and L lots with names of C characters.
                # By hand: trades_100000, orders_10000, jailed_trades_100000, files_100000_10, times, names_100000_10000_40,
                # names_told_100000_10000_40, container_margin, and files_series_100000 with the library of limit_outputs.
                foreach(case plan_bars plan_only plan_unknown plan_sums plan_refused counts_grid counts_symbols counts_refused
                             number_starts number_settings number_targets limit_refused limit_usage limit_missing limit_parts
                             limit_minimum limit_at_once limit_throws limit_noexcept limit_moves limit_files limit_own_files
                             record entrypoint trades_25000 orders_1000 files_20000_2 symbols_0_100000 symbols_1_100000 symbols_2_100000
                             symbols_5_100000 symbols_10_100000 symbols_10_200000 container_auto container_options container_channel
                             jailed_grid jailed_area jailed_small_area jailed_report jailed_trades_20000 container_no_disk
                             jailed_symbols_1_100000 jailed_symbols_2_100000 jailed_symbols_5_100000 container_closed
                             jailed_symbols_10_100000 container_shares container_files container_smallest container_full
                             container_disk container_found container_binary container_moves container_written
                             container_bars uncounted_orders names_10000_1000_500 pipes pipe_file long_lines
                             harness_pipes harness_pipe_file harness_long_lines limit_few_calls harness_limit_few_calls)
                    add_test(NAME test_batch_process_memory_${case}
                        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_process_memory.py
                            ${case} $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:batch_process_memory_strategy>
                            $<TARGET_FILE:run_json_stdout_strategy>)
                endforeach()
                # The same strategy, because it can stop itself and read another symbol.
                foreach(case close hours counted failed lists daily_bars bar_ends short_list closes money without_bar)
                    add_test(NAME test_batch_day_warnings_${case}
                        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_day_warnings.py
                            ${case} $<TARGET_FILE:pineforge-run> $<TARGET_FILE:batch_process_memory_strategy>)
                endforeach()
                set_tests_properties(test_batch_process_memory_orders_1000 test_batch_process_memory_uncounted_orders
                    test_batch_process_memory_names_10000_1000_500 PROPERTIES LABELS "slow;mem")
                if(TARGET outputs_series_fixture_strategy)
                    add_test(NAME test_batch_process_memory_limit_outputs
                        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_process_memory.py
                            limit_outputs $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:outputs_series_fixture_strategy>
                            $<TARGET_FILE:run_json_stdout_strategy>)
                endif()
            endif()
            if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
                # One strategy that records outputs, in a library with and in one without a report sink.
                foreach(module batch_outputs_strategy batch_outputs_without_sink_strategy)
                    add_library(${module} MODULE ${PROJECT_SOURCE_DIR}/tests/batch_outputs_strategy.cpp)
                    target_link_libraries(${module} PRIVATE PineForge::pineforge)
                    target_link_options(${module} PRIVATE
                        "-Wl,--whole-archive" "$<TARGET_FILE:pineforge>" "-Wl,--no-whole-archive")
                    target_compile_options(${module} PRIVATE -ffp-contract=off)
                endforeach()
                target_link_options(batch_outputs_without_sink_strategy PRIVATE
                    "-Wl,--version-script=${PROJECT_SOURCE_DIR}/tests/batch_outputs_without_sink.exports")
                set(_pf_outputs_cases bytes refusals open_files)
                if(TARGET batch_process_memory_strategy)
                    list(APPEND _pf_outputs_cases files limit_without_sink memory number) # these count memory too
                endif()
                foreach(case IN LISTS _pf_outputs_cases)
                    add_test(NAME test_batch_outputs_${case}
                        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_outputs.py
                            ${case} $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:batch_outputs_strategy>
                            $<TARGET_FILE:batch_outputs_without_sink_strategy>)
                endforeach()
                if(TARGET batch_process_memory_strategy)
                    set_tests_properties(test_batch_outputs_memory test_batch_outputs_number PROPERTIES
                        LABELS "slow;mem")
                endif()
            endif()
            foreach(case magnifier_samples warmup repeats magnifier_not_set magnifier_false)
                add_test(NAME test_batch_count_${case}
                    COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_memory_limit.py
                        ${case} $<TARGET_FILE:pineforge-run> $<TARGET_FILE:batch_aux_security_strategy>
                        $<TARGET_FILE:run_json_stdout_strategy>)
            endforeach()
            add_library(batch_cash_fee_strategy MODULE
                ${PROJECT_SOURCE_DIR}/tests/batch_cash_fee_strategy.cpp)
            target_link_libraries(batch_cash_fee_strategy PRIVATE PineForge::pineforge)
            target_compile_options(batch_cash_fee_strategy PRIVATE -ffp-contract=off)
            add_test(NAME test_batch_program
                COMMAND ${CMAKE_COMMAND} -E env
                    "TEST_PINEFORGE_RUN=$<TARGET_FILE:pineforge-run>"
                    "TEST_AUX_SO=$<TARGET_FILE:batch_aux_security_strategy>"
                    "TEST_CASH_SO=$<TARGET_FILE:batch_cash_fee_strategy>"
                    "TEST_FEEDS_SO=$<TARGET_FILE:own_feeds_strategy>"
                    "TEST_NO_FEEDS_SO=$<TARGET_FILE:run_json_stdout_strategy>"
                    ${Python3_EXECUTABLE} -B -m pytest -q -p no:cacheprovider
                    --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_batch_program"
                    ${PROJECT_SOURCE_DIR}/tests/test_batch_program.py)
            foreach(case report entrypoint metrics replay units cut replay_sum descriptor)
                add_test(NAME test_batch_missing_values_${case}
                    COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_missing_values.py
                        ${case} $<TARGET_FILE:pineforge-run> $<TARGET_FILE:batch_cash_fee_strategy>)
            endforeach()
            foreach(case idle open zero)
                add_test(NAME test_batch_no_closed_trade_${case}
                    COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_no_closed_trade.py
                        ${case} $<TARGET_FILE:pineforge-run> $<TARGET_FILE:batch_cash_fee_strategy>)
            endforeach()
            foreach(case library chart index both)
                add_test(NAME test_batch_missing_options_${case}
                    COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_missing_options.py
                        ${case} $<TARGET_FILE:pineforge-run> $<TARGET_FILE:batch_cash_fee_strategy>)
            endforeach()
            add_test(NAME test_batch_tv_compat
                COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_tv_compat.py
                    $<TARGET_FILE:pineforge-run> $<TARGET_FILE:batch_cash_fee_strategy>)
            add_test(NAME test_batch_untold_settings
                COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_untold_settings.py
                    $<TARGET_FILE:pineforge-run> $<TARGET_FILE:batch_cash_fee_strategy>)
            foreach(case rows border refusals long_bars pipe sums notes)
                add_test(NAME test_batch_csv_read_${case}
                    COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_csv_read.py
                        ${case} $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:batch_aux_security_strategy>)
            endforeach()
            if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
                # The cash fee strategy with the whole engine, as a released module has it, so
                # that it takes a price step from a symbol file.
                add_library(batch_price_step_strategy MODULE
                    ${PROJECT_SOURCE_DIR}/tests/batch_cash_fee_strategy.cpp)
                target_link_libraries(batch_price_step_strategy PRIVATE PineForge::pineforge)
                target_link_options(batch_price_step_strategy PRIVATE
                    "-Wl,--whole-archive" "$<TARGET_FILE:pineforge>" "-Wl,--no-whole-archive")
                target_compile_options(batch_price_step_strategy PRIVATE -ffp-contract=off)
                foreach(case finer coarser table named two)
                    add_test(NAME test_batch_price_step_${case}
                        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_price_step.py
                            ${case} $<TARGET_FILE:pineforge-run> $<TARGET_FILE:batch_price_step_strategy>)
                endforeach()
                # A native module sets its own step.
                add_test(NAME test_batch_price_step_native
                    COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_price_step.py
                        native $<TARGET_FILE:pineforge-run> $<TARGET_FILE:report_rows_strategy>)
                # What the converter warns of, on the screen of the container and in the report.
                foreach(case scripts order many transpile_only build_only converters window files)
                    add_test(NAME test_batch_converter_warnings_${case}
                        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_converter_warnings.py
                            ${case} $<TARGET_FILE:pineforge-run> $<TARGET_FILE:batch_price_step_strategy>
                            $<TARGET_FILE:pineforge_window_plan>)
                endforeach()
                # The same run written as text and as blocks, in both programs.
                add_library(result_file_strategy MODULE ${PROJECT_SOURCE_DIR}/tests/result_file_strategy.cpp)
                target_link_libraries(result_file_strategy PRIVATE PineForge::pineforge)
                target_link_options(result_file_strategy PRIVATE
                    "-Wl,--whole-archive" "$<TARGET_FILE:pineforge>" "-Wl,--no-whole-archive")
                target_compile_options(result_file_strategy PRIVATE -ffp-contract=off)
                foreach(case trades no_trade open_trade outputs window trace_and_hashes many_rows)
                    add_test(NAME test_result_file_runs_${case}
                        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_result_file_runs.py
                            ${case} $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:result_file_strategy>
                            $<TARGET_FILE:pineforge_window_plan>)
                endforeach()
                # A strategy in a library from before there was a result file: its own two setters
                # stand in front of those in the engine's archive.
                add_library(batch_lines_only_strategy MODULE
                    ${PROJECT_SOURCE_DIR}/tests/batch_cash_fee_strategy.cpp)
                target_link_libraries(batch_lines_only_strategy PRIVATE PineForge::pineforge)
                target_link_options(batch_lines_only_strategy PRIVATE "-Wl,--allow-multiple-definition")
                target_compile_definitions(batch_lines_only_strategy PRIVATE TEST_LINES_ONLY=1)
                target_compile_options(batch_lines_only_strategy PRIVATE -ffp-contract=off)
                foreach(case trades replay bench full reader_gone usage outputs jailed supervised stopped old_library)
                    set(_pf_result_module batch_cash_fee_strategy)
                    if(case MATCHES "^(outputs|jailed|supervised|stopped)$")
                        set(_pf_result_module batch_outputs_strategy)
                    elseif(case STREQUAL "old_library")
                        set(_pf_result_module batch_lines_only_strategy)
                    endif()
                    add_test(NAME test_batch_result_file_${case}
                        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_result_file.py
                            ${case} $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:${_pf_result_module}>)
                endforeach()
            endif()
        endif()
        # The peak is that of the plain program, so not under a checker that adds its own:
        # ThreadSanitizer keeps several bytes for each byte the program holds.
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT PINEFORGE_ENABLE_SANITIZERS
           AND NOT PINEFORGE_ENABLE_COVERAGE AND NOT PINEFORGE_LIVE_TSAN)
            set(_pf_csv_roads native_chart native_chart_pipe native_symbol
                run_json_chart run_json_quoted_chart run_json_chart_pipe run_json_request_bars run_json_symbol
                run_strategy_chart_without_numpy run_strategy_pinned_symbol)
            if(_pf_numpy_import STREQUAL "0")
                list(APPEND _pf_csv_roads run_strategy_chart run_strategy_request_bars)
            endif()
            foreach(road IN LISTS _pf_csv_roads)
                add_test(NAME test_csv_read_memory_${road}
                    COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_csv_read_memory.py
                        ${road} $<TARGET_FILE:pineforge-run-test>)
                set_tests_properties(test_csv_read_memory_${road} PROPERTIES LABELS "mem")
            endforeach()
        endif()
        if(TARGET own_feeds_strategy)
            foreach(case own_daily own_absent own_week own_missing_day own_shape own_dup own_record session_hours
                    record_fields many_fields ignored_names ticker_from_id refused_fact)
                add_test(NAME test_batch_${case}
                    COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_own_feeds.py
                        ${case} $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:own_feeds_strategy>)
            endforeach()
            add_test(NAME test_entrypoint_own_feeds
                COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_own_feeds.py
                    own_entrypoint $<TARGET_FILE:pineforge-run> $<TARGET_FILE:own_feeds_strategy>)
        endif()
    endif()
    install(TARGETS pineforge-run pineforge_window_plan
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT batch
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR} COMPONENT batch)
    install(FILES
        ${PROJECT_SOURCE_DIR}/docker/pineforge_report_supervise.py
        ${PROJECT_SOURCE_DIR}/docker/pineforge_report_deadlines.py
        ${PROJECT_SOURCE_DIR}/docker/pineforge_sink_finalize.py
        ${PROJECT_SOURCE_DIR}/docker/pf_sink.py
        ${PROJECT_SOURCE_DIR}/docker/pineforge_result_file.py
        ${PROJECT_SOURCE_DIR}/docker/run_failure_codes.json
        DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT batch)
    # The market profiles, and what stands beside them.
    install(DIRECTORY ${PROJECT_SOURCE_DIR}/share/pineforge
        DESTINATION share COMPONENT batch ${_pf_market_profile_installed})
    # The image stages the batch host once, before per-request strategy compilation.
    add_custom_target(pineforge-run-image
        COMMAND ${CMAKE_COMMAND} --install "${PROJECT_BINARY_DIR}" --component batch
        DEPENDS pineforge-run pineforge_window_plan
        VERBATIM)
endif()

# The live runner's targets follow; a batch-only build skips them.
if(PINEFORGE_BUILD_LIVE_RUNNER)

# Dependencies belong only to the optional executable, not PineForge::pineforge.
find_package(SQLite3 REQUIRED)
find_package(CURL 8.14.1 REQUIRED)
find_package(OpenSSL REQUIRED COMPONENTS Crypto)
find_package(Threads REQUIRED)

if(PINEFORGE_ENABLE_SANITIZERS)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()
add_library(pineforge_live_support STATIC store.cpp ratio_report.cpp transport.cpp routing.cpp delivery.cpp service.cpp)
target_compile_features(pineforge_live_support PUBLIC cxx_std_17)
target_include_directories(pineforge_live_support PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
if(TARGET SQLite3::SQLite3)
    set(_pf_sqlite_target SQLite3::SQLite3)
else()
    set(_pf_sqlite_target SQLite::SQLite3)
endif()
target_link_libraries(pineforge_live_support PUBLIC PineForge::pineforge ${_pf_sqlite_target} CURL::libcurl OpenSSL::Crypto Threads::Threads)
target_compile_options(pineforge_live_support PRIVATE -Wall -Wextra -Wpedantic)
# symbol_file.cpp reads a file of facts and a market profile as pineforge-run does, with its JSON.
add_library(pineforge_live_startup STATIC native_startup.cpp live_heap.cpp live_memory.cpp process_memory.cpp
    saved_run.cpp symbol_file.cpp batch_json.cpp)
target_compile_features(pineforge_live_startup PUBLIC cxx_std_17)
target_include_directories(pineforge_live_startup PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/include ${PROJECT_BINARY_DIR}/include
    PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(pineforge_live_startup PUBLIC pineforge_live_support PineForge::pineforge)
target_compile_options(pineforge_live_startup PRIVATE -Wall -Wextra -Wpedantic -ffp-contract=off)
add_executable(pineforge-live main.cpp)
target_include_directories(pineforge-live PRIVATE
    ${PROJECT_SOURCE_DIR}/include ${PROJECT_BINARY_DIR}/include)
target_link_libraries(pineforge-live PRIVATE pineforge_live_startup ${CMAKE_DL_LIBS})
target_compile_options(pineforge-live PRIVATE -Wall -Wextra -Wpedantic -Werror=switch -ffp-contract=off)
install(TARGETS pineforge-live RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY ${PROJECT_SOURCE_DIR}/share/pineforge DESTINATION share ${_pf_market_profile_installed})
# examples/strategy.cpp derives from pineforge::source::PineStrategyHost, so
# it is the one example that a kernel-only build cannot compile.
if(PINEFORGE_BUILD_SOURCE_LAYER)
    add_library(native_live_example MODULE examples/strategy.cpp)
    target_link_libraries(native_live_example PRIVATE PineForge::pineforge)
    target_compile_options(native_live_example PRIVATE -fvisibility=hidden -ffp-contract=off -UNDEBUG)
    set_target_properties(native_live_example PROPERTIES PREFIX "" OUTPUT_NAME "native-live-example")
else()
    message(STATUS
        "Live runner example strategy.cpp skipped: it is Pine-bound and "
        "PINEFORGE_BUILD_SOURCE_LAYER is OFF")
endif()
add_library(native_market_example MODULE
    ${PROJECT_SOURCE_DIR}/examples/native/native_market_strategy.cpp)
target_link_libraries(native_market_example PRIVATE PineForge::pineforge)
target_compile_options(native_market_example PRIVATE -fvisibility=hidden -ffp-contract=off)
set_target_properties(native_market_example PROPERTIES PREFIX "" OUTPUT_NAME "native-market-example")

add_library(native_selected_example MODULE
    ${PROJECT_SOURCE_DIR}/examples/native/native_selected_strategy.cpp)
target_link_libraries(native_selected_example PRIVATE PineForge::pineforge)
target_compile_options(native_selected_example PRIVATE -fvisibility=hidden -ffp-contract=off)
set_target_properties(native_selected_example PROPERTIES PREFIX "" OUTPUT_NAME "native-selected-example")

# Both modules are examples/native sources, which check their own results with
# assert(); test_native_example_batch and test_native_example_selected drive
# them through the C ABI. Keep assert() live here too, as
# examples/native/CMakeLists.txt does for their example_* executables: strip
# NDEBUG after the build-type flags, so it wins over Release's -DNDEBUG.
# scripts/ci_verify.py's examples-assert-live stage checks every compile of an
# examples/native source for it.
foreach(_pf_example_module native_market_example native_selected_example)
    target_compile_options(${_pf_example_module} PRIVATE -UNDEBUG)
endforeach()

if(PINEFORGE_BUILD_TESTS)
    # Rows with explicit TIMEOUT 0 have no per-test CTest time limit.
    # CTest-wide stop limits and external job control still apply.
    add_executable(test_live_json ${PROJECT_SOURCE_DIR}/tests/test_live_json.cpp)
    target_include_directories(test_live_json PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(test_live_json PRIVATE -UNDEBUG)
    add_test(NAME test_live_json COMMAND test_live_json)
    add_executable(test_live_identity ${PROJECT_SOURCE_DIR}/tests/test_live_identity.cpp)
    target_link_libraries(test_live_identity PRIVATE pineforge_live_support)
    target_compile_options(test_live_identity PRIVATE -UNDEBUG)
    add_test(NAME test_live_identity COMMAND test_live_identity)
    add_executable(test_native_live_startup ${PROJECT_SOURCE_DIR}/tests/test_native_live_startup.cpp)
    target_link_libraries(test_native_live_startup PRIVATE pineforge_live_startup)
    target_compile_options(test_native_live_startup PRIVATE -UNDEBUG)
    add_test(NAME test_native_live_startup COMMAND test_native_live_startup)
    add_test(NAME native_live_help COMMAND pineforge-live --help)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    # The same program with what only a test sets: how much one spool file takes. It compiles
    # every source that includes report_spool.hpp itself, so that all of them read it alike.
    add_executable(pineforge-live-test main.cpp store.cpp ratio_report.cpp)
    target_include_directories(pineforge-live-test PRIVATE
        ${PROJECT_SOURCE_DIR}/include ${PROJECT_BINARY_DIR}/include)
    target_compile_definitions(pineforge-live-test PRIVATE PINEFORGE_TEST_PROGRAM)
    target_link_libraries(pineforge-live-test PRIVATE pineforge_live_startup ${CMAKE_DL_LIBS})
    target_compile_options(pineforge-live-test PRIVATE -Wall -Wextra -Wpedantic -ffp-contract=off)
    add_test(NAME test_native_live_shipped_switches
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_shipped_switches.py
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:pineforge-live-test> PINEFORGE_LIVE_TEST_SPOOL_FILE_LIMIT)
    add_test(NAME native_live_checkpoint_e2e COMMAND ${Python3_EXECUTABLE}
        ${PROJECT_SOURCE_DIR}/tests/native_live_checkpoint_e2e.py $<TARGET_FILE:pineforge-live>
        $<TARGET_FILE:native_market_example>)
    set_tests_properties(native_live_checkpoint_e2e PROPERTIES TIMEOUT 0)
    add_test(NAME native_live_large_checkpoint_e2e COMMAND ${Python3_EXECUTABLE}
        ${PROJECT_SOURCE_DIR}/tests/native_live_checkpoint_e2e.py $<TARGET_FILE:pineforge-live>
        $<TARGET_FILE:native_live_report_example> large)
    set_tests_properties(native_live_large_checkpoint_e2e PROPERTIES TIMEOUT 0)
    if(PINEFORGE_BUILD_SOURCE_LAYER)
        add_library(native_live_service_example MODULE ${PROJECT_SOURCE_DIR}/tests/native_live_service_strategy.cpp)
        target_link_libraries(native_live_service_example PRIVATE PineForge::pineforge)
        target_compile_options(native_live_service_example PRIVATE -fvisibility=hidden -ffp-contract=off -UNDEBUG)
        set_target_properties(native_live_service_example PROPERTIES PREFIX "")
        add_test(NAME native_live_service_e2e COMMAND ${Python3_EXECUTABLE}
            ${PROJECT_SOURCE_DIR}/tests/native_live_service_e2e.py $<TARGET_FILE:pineforge-live>
            $<TARGET_FILE:native_live_example> $<TARGET_FILE:native_live_service_example>)
        add_test(NAME test_native_live_list_limits COMMAND ${Python3_EXECUTABLE}
            ${PROJECT_SOURCE_DIR}/tests/test_native_live_list_limits.py $<TARGET_FILE:pineforge-live>
            $<TARGET_FILE:native_live_service_example>)
        target_sources(native_live_example PRIVATE $<TARGET_OBJECTS:native_live_equivalence_observer>)
        set(_pf_report_strategies $<TARGET_FILE:native_live_example>)
        # The corpus is private. Without it native_live_report_e2e asks its example alone.
        set(_pf_report_probes)
        if(EXISTS "${PROJECT_SOURCE_DIR}/corpus/CMakeLists.txt")
            set(_pf_report_probes ta-rsi14-cross-50-01 order-entry-implicit-reversal-exit-01
                order-tranche-partial-market-close-01 bracket-atr-trailing-stop-state-01)
        else()
            message(STATUS "native_live_report_e2e asks its example alone: the private corpus isn't here")
        endif()
        foreach(probe IN LISTS _pf_report_probes)
            add_library(live_report_${probe} MODULE
                ${PROJECT_SOURCE_DIR}/corpus/validation/${probe}/generated.cpp
                $<TARGET_OBJECTS:native_live_equivalence_observer>)
            target_link_libraries(live_report_${probe} PRIVATE PineForge::pineforge)
            if(APPLE)
                target_link_options(live_report_${probe} PRIVATE "LINKER:-u,_pf_abi_version")
            else()
                target_link_options(live_report_${probe} PRIVATE "LINKER:-u,pf_abi_version")
            endif()
            target_compile_options(live_report_${probe} PRIVATE -ffp-contract=off)
            set_target_properties(live_report_${probe} PROPERTIES PREFIX "")
            list(APPEND _pf_report_strategies $<TARGET_FILE:live_report_${probe}>)
        endforeach()
        add_executable(native_live_report_oracle ${PROJECT_SOURCE_DIR}/tests/native_live_report_oracle.cpp)
        target_link_libraries(native_live_report_oracle PRIVATE pineforge_live_startup ${CMAKE_DL_LIBS})
        target_compile_options(native_live_report_oracle PRIVATE -ffp-contract=off)
        add_test(NAME native_live_report_e2e COMMAND ${Python3_EXECUTABLE}
            ${PROJECT_SOURCE_DIR}/tests/native_live_report_e2e.py $<TARGET_FILE:pineforge-live>
            $<TARGET_FILE:native_live_report_oracle> ${_pf_report_strategies})
        add_test(NAME native_live_chart_input_e2e COMMAND ${Python3_EXECUTABLE}
            ${PROJECT_SOURCE_DIR}/tests/native_live_chart_input_e2e.py $<TARGET_FILE:pineforge-live>
            $<TARGET_FILE:native_live_report_oracle> $<TARGET_FILE:native_live_example>)
        add_test(NAME native_live_chart_calendar_e2e COMMAND ${Python3_EXECUTABLE}
            ${PROJECT_SOURCE_DIR}/tests/native_live_chart_calendar_e2e.py $<TARGET_FILE:pineforge-live>
            $<TARGET_FILE:native_live_report_oracle> $<TARGET_FILE:native_live_example>)
        add_library(native_live_declared_strategy MODULE
            ${PROJECT_SOURCE_DIR}/tests/native_live_declared_strategy.cpp
            $<TARGET_OBJECTS:native_live_equivalence_observer>)
        target_link_libraries(native_live_declared_strategy PRIVATE PineForge::pineforge)
        target_compile_options(native_live_declared_strategy PRIVATE -fvisibility=hidden -ffp-contract=off -UNDEBUG)
        set_target_properties(native_live_declared_strategy PROPERTIES PREFIX "")
        foreach(case currency switches fill_limits open_market record)
            add_test(NAME test_native_live_declared_${case} COMMAND ${Python3_EXECUTABLE}
                ${PROJECT_SOURCE_DIR}/tests/test_native_live_declared_settings.py ${case}
                $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_report_oracle>
                $<TARGET_FILE:native_live_declared_strategy>)
        endforeach()
        add_test(NAME native_live_e2e COMMAND ${Python3_EXECUTABLE}
            ${PROJECT_SOURCE_DIR}/tests/native_live_e2e.py $<TARGET_FILE:pineforge-live>
            $<TARGET_FILE:native_live_example>)
        add_test(NAME native_live_requested_periods_e2e
            COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/native_live_requested_periods_e2e.py
                $<TARGET_FILE:pineforge-live> ${CMAKE_CXX_COMPILER}
                ${PROJECT_SOURCE_DIR}/include ${PROJECT_BINARY_DIR}/include ${PROJECT_SOURCE_DIR}/tests)
    endif()
    foreach(contract_kind absent unknown native_no_export native_stub)
        add_library(live_contract_${contract_kind} MODULE
            ${PROJECT_SOURCE_DIR}/tests/test_live_contract_plugins.cpp)
        target_include_directories(live_contract_${contract_kind} PRIVATE
            ${PROJECT_SOURCE_DIR}/include ${PROJECT_BINARY_DIR}/include)
        target_compile_options(live_contract_${contract_kind} PRIVATE -fvisibility=hidden)
        set_target_properties(live_contract_${contract_kind} PROPERTIES PREFIX "")
    endforeach()
    target_compile_definitions(live_contract_absent PRIVATE PF_LIVE_CONTRACT_ABSENT=1)
    target_compile_definitions(live_contract_unknown PRIVATE PF_LIVE_CONTRACT_UNKNOWN=1)
    target_compile_definitions(live_contract_native_no_export PRIVATE PF_LIVE_CONTRACT_NATIVE_NO_EXPORT=1)
    target_compile_definitions(live_contract_native_stub PRIVATE PF_LIVE_CONTRACT_NATIVE_STUB=1)
    add_library(live_contract_old_layout MODULE
        ${PROJECT_SOURCE_DIR}/tests/test_live_contract_old_layout_plugin.cpp)
    target_include_directories(live_contract_old_layout PRIVATE
        ${PROJECT_SOURCE_DIR}/include ${PROJECT_BINARY_DIR}/include)
    target_compile_options(live_contract_old_layout PRIVATE -fvisibility=hidden)
    set_target_properties(live_contract_old_layout PROPERTIES PREFIX "")
    add_library(live_contract_prior_release_layout MODULE
        ${PROJECT_SOURCE_DIR}/tests/test_live_contract_prior_release_layout_plugin.cpp)
    target_include_directories(live_contract_prior_release_layout PRIVATE
        ${PROJECT_SOURCE_DIR}/include ${PROJECT_BINARY_DIR}/include)
    target_compile_options(live_contract_prior_release_layout PRIVATE -fvisibility=hidden)
    set_target_properties(live_contract_prior_release_layout PROPERTIES PREFIX "")
    add_library(live_contract_stamp6_layout MODULE
        ${PROJECT_SOURCE_DIR}/tests/test_live_contract_stamp6_layout_plugin.cpp)
    target_include_directories(live_contract_stamp6_layout PRIVATE
        ${PROJECT_SOURCE_DIR}/include ${PROJECT_BINARY_DIR}/include)
    target_compile_options(live_contract_stamp6_layout PRIVATE -fvisibility=hidden)
    set_target_properties(live_contract_stamp6_layout PROPERTIES PREFIX "")
    if(PINEFORGE_BUILD_SOURCE_LAYER)
        add_test(NAME native_live_startup_e2e COMMAND ${Python3_EXECUTABLE}
            ${PROJECT_SOURCE_DIR}/tests/native_live_startup_e2e.py $<TARGET_FILE:pineforge-live>
            $<TARGET_FILE:native_live_example> $<TARGET_FILE:native_market_example>
            $<TARGET_FILE:live_contract_absent> $<TARGET_FILE:live_contract_unknown>
            $<TARGET_FILE:live_contract_native_no_export> $<TARGET_FILE:live_contract_native_stub>)
        add_test(NAME native_live_limit_fill_penetration_e2e COMMAND ${Python3_EXECUTABLE}
            ${PROJECT_SOURCE_DIR}/tests/test_native_live_limit_fill_penetration.py
            $<TARGET_FILE:pineforge-live> ${PROJECT_SOURCE_DIR} $<TARGET_FILE:native_live_service_example>)
    endif()
    # Exercise the real MODULE through its C ABI, without linking a second engine.
    add_executable(test_native_example_batch
        ${PROJECT_SOURCE_DIR}/tests/test_native_example_batch.cpp)
    target_include_directories(test_native_example_batch PRIVATE
        ${PROJECT_SOURCE_DIR}/include ${PROJECT_BINARY_DIR}/include)
    target_compile_options(test_native_example_batch PRIVATE -UNDEBUG -ffp-contract=off)
    target_link_libraries(test_native_example_batch PRIVATE ${CMAKE_DL_LIBS})
    add_dependencies(test_native_example_batch native_market_example)
    add_test(NAME test_native_example_batch
        COMMAND test_native_example_batch $<TARGET_FILE:native_market_example>)
    # Exercise the second native MODULE through the same C ABI boundary.
    add_executable(test_native_example_selected
        ${PROJECT_SOURCE_DIR}/tests/test_native_example_selected.cpp)
    target_include_directories(test_native_example_selected PRIVATE
        ${PROJECT_SOURCE_DIR}/include ${PROJECT_BINARY_DIR}/include)
    target_compile_options(test_native_example_selected PRIVATE -UNDEBUG -ffp-contract=off)
    target_link_libraries(test_native_example_selected PRIVATE ${CMAKE_DL_LIBS})
    add_dependencies(test_native_example_selected native_selected_example)
    add_test(NAME test_native_example_selected
        COMMAND test_native_example_selected $<TARGET_FILE:native_selected_example>)
    add_library(pineforge_live_legacy_test_support STATIC store.cpp ratio_report.cpp transport.cpp)
    target_compile_features(pineforge_live_legacy_test_support PUBLIC cxx_std_17)
    target_include_directories(pineforge_live_legacy_test_support PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_definitions(pineforge_live_legacy_test_support PUBLIC PINEFORGE_LIVE_LEGACY_TEST_API)
    target_link_libraries(pineforge_live_legacy_test_support PUBLIC
        PineForge::pineforge ${_pf_sqlite_target} CURL::libcurl OpenSSL::Crypto Threads::Threads)
    add_executable(native_live_ledger_fixture_writer EXCLUDE_FROM_ALL
        ${PROJECT_SOURCE_DIR}/tests/native_live_ledger_fixture_writer.cpp)
    target_link_libraries(native_live_ledger_fixture_writer PRIVATE pineforge_live_legacy_test_support)
    foreach(native_test test_native_live_store test_native_live_websocket test_native_live_routing test_native_live_service
            test_native_live_thread_memory test_native_live_ledger_memory)
        add_executable(${native_test} ${PROJECT_SOURCE_DIR}/tests/${native_test}.cpp)
        if(native_test STREQUAL "test_native_live_store")
            target_link_libraries(${native_test} PRIVATE pineforge_live_legacy_test_support)
        else()
            target_link_libraries(${native_test} PRIVATE pineforge_live_support)
        endif()
        target_compile_options(${native_test} PRIVATE -UNDEBUG)
        add_test(NAME ${native_test} COMMAND ${native_test})
    endforeach()
    set_tests_properties(test_native_live_service PROPERTIES TIMEOUT 0)
    add_executable(test_native_live_transport_progress_under_ledger_stall
        ${PROJECT_SOURCE_DIR}/tests/test_native_live_transport_progress_under_ledger_stall.cpp)
    target_link_libraries(test_native_live_transport_progress_under_ledger_stall PRIVATE pineforge_live_support)
    target_compile_options(test_native_live_transport_progress_under_ledger_stall PRIVATE -UNDEBUG)
    add_test(NAME test_native_live_transport_progress_under_ledger_stall
        COMMAND test_native_live_transport_progress_under_ledger_stall)
    set_tests_properties(test_native_live_transport_progress_under_ledger_stall PROPERTIES TIMEOUT 0)
    add_executable(test_native_live_report_cli ${PROJECT_SOURCE_DIR}/tests/test_native_live_report_cli.cpp)
    target_link_libraries(test_native_live_report_cli PRIVATE pineforge_live_startup ${CMAKE_DL_LIBS})
    target_compile_options(test_native_live_report_cli PRIVATE -UNDEBUG -ffp-contract=off)
    add_dependencies(test_native_live_report_cli pineforge-live native_market_example)
    add_test(NAME test_native_live_report_first_commit COMMAND test_native_live_report_cli
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_market_example> first-commit)
    add_test(NAME test_native_live_report_summary_only COMMAND test_native_live_report_cli
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_market_example> summary-only)
    add_test(NAME test_native_live_report_options COMMAND test_native_live_report_cli
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_market_example> options)
    add_test(NAME test_native_live_report_default_recovery COMMAND test_native_live_report_cli
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_market_example> default-recovery)
    set_tests_properties(test_native_live_report_first_commit test_native_live_report_summary_only
        test_native_live_report_options test_native_live_report_default_recovery PROPERTIES TIMEOUT 0)
    add_test(NAME test_native_live_report_ready_child_exit COMMAND test_native_live_report_cli
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_market_example> ready-child-exit)
    set_tests_properties(test_native_live_report_ready_child_exit PROPERTIES TIMEOUT 0)
    set_tests_properties(test_native_live_websocket PROPERTIES SKIP_RETURN_CODE 77)
    add_executable(test_native_live_checkpoint
        ${PROJECT_SOURCE_DIR}/tests/test_native_live_checkpoint.cpp)
    target_link_libraries(test_native_live_checkpoint PRIVATE pineforge_live_legacy_test_support)
    target_compile_options(test_native_live_checkpoint PRIVATE -UNDEBUG)
    add_test(NAME test_native_live_checkpoint COMMAND test_native_live_checkpoint)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_executable(test_native_live_checkpoint_measurement
            ${PROJECT_SOURCE_DIR}/tests/test_native_live_checkpoint_measurement.cpp)
        target_link_libraries(test_native_live_checkpoint_measurement PRIVATE
            pineforge_live_legacy_test_support)
        target_compile_options(test_native_live_checkpoint_measurement PRIVATE -UNDEBUG)
        add_test(NAME test_native_live_checkpoint_measurement
            COMMAND test_native_live_checkpoint_measurement)
        set_tests_properties(test_native_live_checkpoint_measurement PROPERTIES
            LABELS "slow;diagnostic;serial-slice" RUN_SERIAL TRUE)
    endif()
    if(PINEFORGE_BUILD_SOURCE_LAYER)
        add_test(NAME native_live_routing_e2e COMMAND ${Python3_EXECUTABLE}
            ${PROJECT_SOURCE_DIR}/tests/native_live_routing_e2e.py $<TARGET_FILE:pineforge-live>
            $<TARGET_FILE:native_live_example>)
        add_test(NAME native_live_websocket_e2e COMMAND ${Python3_EXECUTABLE}
            ${PROJECT_SOURCE_DIR}/tests/native_live_websocket_e2e.py $<TARGET_FILE:pineforge-live>
            $<TARGET_FILE:native_live_example>)
        set_tests_properties(native_live_websocket_e2e PROPERTIES SKIP_RETURN_CODE 77)
    endif()
endif()

if(PINEFORGE_BUILD_TESTS AND PINEFORGE_BUILD_SOURCE_LAYER)
    # PR 1b (private fixtures): everything below compiles fixtures whose second
    # private-fixture removal takes them (checked_settings/generated.cpp,
    # strategy_capabilities.cpp, strategy_capabilities/generated/*,
    # confirmed_capabilities/*); with the fixtures absent every row below is
    # registered as the pinned SKIP placeholder instead, so the public tree
    # still configures and the rows stay visible (tests/private_fixture_rows.txt).
    set(_pf_confirmed_cases htf5_close htf5_close_active htf15_sma htf15_sma_pooc htf60_close daily_close heikinashi5
        htf60_ema_gaps period_previous pooc_dual_stop pooc_limit_reversal pooc_slipped_short
        pooc_short_exit constant_daily helper5 heikinashi_alias5 varip pooc_market pooc_close pooc_close_entry
        pooc_close_short pooc_close_short_entry)
    if(EXISTS "${PROJECT_SOURCE_DIR}/tests/fixtures/checked_settings/generated.cpp"
       AND EXISTS "${PROJECT_SOURCE_DIR}/tests/fixtures/strategy_capabilities.cpp"
       AND EXISTS "${PROJECT_SOURCE_DIR}/tests/fixtures/strategy_capabilities/generated/close.cpp"
       AND EXISTS "${PROJECT_SOURCE_DIR}/tests/fixtures/confirmed_capabilities/generated/htf5_close.cpp"
       AND EXISTS "${PROJECT_SOURCE_DIR}/tests/fixtures/confirmed_capabilities/receipt_versions.cpp")
    add_library(checked_settings_example MODULE $<TARGET_OBJECTS:checked_settings_fixture>)
    target_link_libraries(checked_settings_example PRIVATE PineForge::pineforge)
    if(APPLE)
        target_link_options(checked_settings_example PRIVATE "LINKER:-u,_pf_abi_version")
    else()
        target_link_options(checked_settings_example PRIVATE "LINKER:-u,pf_abi_version")
    endif()
    set_target_properties(checked_settings_example PROPERTIES PREFIX "")
    add_test(NAME checked_settings_e2e COMMAND ${Python3_EXECUTABLE}
        ${PROJECT_SOURCE_DIR}/tests/checked_settings_e2e.py $<TARGET_FILE:pineforge-live>
        $<TARGET_FILE:checked_settings_example> $<TARGET_FILE:native_live_example>)
    foreach(capabilities_kind unknown)
        add_library(capabilities_${capabilities_kind} MODULE
            ${PROJECT_SOURCE_DIR}/tests/fixtures/strategy_capabilities.cpp
            $<TARGET_OBJECTS:checked_settings_fixture>)
        target_link_libraries(capabilities_${capabilities_kind} PRIVATE PineForge::pineforge)
        if(APPLE)
            target_link_options(capabilities_${capabilities_kind} PRIVATE "LINKER:-u,_pf_abi_version")
        else()
            target_link_options(capabilities_${capabilities_kind} PRIVATE "LINKER:-u,pf_abi_version")
        endif()
        set_target_properties(capabilities_${capabilities_kind} PROPERTIES PREFIX "")
    endforeach()
    target_compile_definitions(capabilities_unknown PRIVATE PF_TEST_CAPABILITIES_VERSION=2)
    set(capabilities_libraries)
    foreach(capabilities_kind close clock_flags tick fills pooc magnifier standard limits currency
            timeframe history_tick unresolved unresolved_tick varip realtime timenow islast
            lastconfirmedhistory last_bar_index last_bar_time security lower_tf recorded unpinned footprint positional)
        add_library(capabilities_${capabilities_kind} MODULE
            ${PROJECT_SOURCE_DIR}/tests/fixtures/strategy_capabilities/generated/${capabilities_kind}.cpp)
        target_link_libraries(capabilities_${capabilities_kind} PRIVATE PineForge::pineforge)
        target_compile_options(capabilities_${capabilities_kind} PRIVATE -ffp-contract=off)
        if(APPLE)
            target_link_options(capabilities_${capabilities_kind} PRIVATE "LINKER:-u,_pf_abi_version")
        else()
            target_link_options(capabilities_${capabilities_kind} PRIVATE "LINKER:-u,pf_abi_version")
        endif()
        set_target_properties(capabilities_${capabilities_kind} PROPERTIES PREFIX "")
        list(APPEND capabilities_libraries "${capabilities_kind}=$<TARGET_FILE:capabilities_${capabilities_kind}>")
    endforeach()
    add_test(NAME strategy_capabilities_e2e COMMAND ${Python3_EXECUTABLE}
        ${PROJECT_SOURCE_DIR}/tests/strategy_capabilities_e2e.py $<TARGET_FILE:pineforge-live>
        $<TARGET_FILE:native_live_example> ${capabilities_libraries}
        "unknown=$<TARGET_FILE:capabilities_unknown>")
    foreach(capabilities_kind close clock_flags)
        add_executable(test_capabilities_equivalence_${capabilities_kind}
            ${PROJECT_SOURCE_DIR}/tests/test_capabilities_equivalence.cpp
            ${PROJECT_SOURCE_DIR}/tests/fixtures/strategy_capabilities/generated/${capabilities_kind}.cpp)
        target_link_libraries(test_capabilities_equivalence_${capabilities_kind} PRIVATE PineForge::pineforge)
        target_compile_options(test_capabilities_equivalence_${capabilities_kind} PRIVATE -UNDEBUG -ffp-contract=off)
        add_test(NAME capabilities_equivalence_${capabilities_kind}
            COMMAND test_capabilities_equivalence_${capabilities_kind})
    endforeach()
    if(PINEFORGE_BUILD_SOURCE_LAYER)
        include("${PROJECT_SOURCE_DIR}/tests/confirmed_capabilities_refusals.cmake")
        set(_pf_confirmed_refusals)
        foreach(refusal_source IN LISTS _pf_confirmed_refusal_sources)
            get_filename_component(refusal_case "${refusal_source}" NAME_WE)
            list(APPEND _pf_confirmed_refusals "${refusal_case}")
        endforeach()
        set(_pf_confirmed_libraries)
        foreach(confirmed_case IN LISTS _pf_confirmed_cases _pf_confirmed_refusals)
            add_library(confirmed_${confirmed_case} MODULE
                ${PROJECT_SOURCE_DIR}/tests/fixtures/confirmed_capabilities/generated/${confirmed_case}.cpp
                $<TARGET_OBJECTS:native_live_equivalence_observer>)
            target_link_libraries(confirmed_${confirmed_case} PRIVATE PineForge::pineforge)
            target_compile_options(confirmed_${confirmed_case} PRIVATE -ffp-contract=off)
            if(APPLE)
                target_link_options(confirmed_${confirmed_case} PRIVATE "LINKER:-u,_pf_abi_version")
            else()
                target_link_options(confirmed_${confirmed_case} PRIVATE "LINKER:-u,pf_abi_version")
            endif()
            set_target_properties(confirmed_${confirmed_case} PROPERTIES PREFIX "")
            list(APPEND _pf_confirmed_libraries "${confirmed_case}=$<TARGET_FILE:confirmed_${confirmed_case}>")
        endforeach()
        set(_pf_confirmed_refusal_requests)
        set(_pf_confirmed_refusal_pooc)
        foreach(confirmed_library IN LISTS _pf_confirmed_libraries)
            if(confirmed_library MATCHES "^(pooc_|refused_pooc_|htf15_sma_pooc=)")
                list(APPEND _pf_confirmed_refusal_pooc "${confirmed_library}")
            else()
                list(APPEND _pf_confirmed_refusal_requests "${confirmed_library}")
            endif()
        endforeach()
        foreach(refusal_family requests pooc)
            set(refusal_libraries ${_pf_confirmed_refusal_${refusal_family}})
            list(LENGTH refusal_libraries refusal_library_count)
            set(refusal_offset 0)
            set(refusal_shard 1)
            while(refusal_offset LESS refusal_library_count)
                list(SUBLIST refusal_libraries ${refusal_offset} 8 refusal_shard_libraries)
                set(refusal_test "confirmed_capabilities_refusals_${refusal_family}_${refusal_shard}")
                add_test(NAME ${refusal_test} COMMAND ${Python3_EXECUTABLE}
                    ${PROJECT_SOURCE_DIR}/tests/confirmed_capabilities_refusals.py $<TARGET_FILE:pineforge-live>
                    ${refusal_shard_libraries})
                set_tests_properties(${refusal_test} PROPERTIES
                    LABELS confirmed_refusal_shard)
                math(EXPR refusal_offset "${refusal_offset} + 8")
                math(EXPR refusal_shard "${refusal_shard} + 1")
            endwhile()
        endforeach()
        foreach(receipt_variant ordinary request pooc missing)
            add_library(confirmed_receipt_${receipt_variant} MODULE
                ${PROJECT_SOURCE_DIR}/tests/fixtures/confirmed_capabilities/receipt_versions.cpp)
            target_link_libraries(confirmed_receipt_${receipt_variant} PRIVATE PineForge::pineforge)
            target_compile_definitions(confirmed_receipt_${receipt_variant} PRIVATE PF_RECEIPT_${receipt_variant}=1)
            if(APPLE)
                target_link_options(confirmed_receipt_${receipt_variant} PRIVATE "LINKER:-u,_pf_abi_version")
            else()
                target_link_options(confirmed_receipt_${receipt_variant} PRIVATE "LINKER:-u,pf_abi_version")
            endif()
            set_target_properties(confirmed_receipt_${receipt_variant} PROPERTIES PREFIX "")
        endforeach()
        add_test(NAME confirmed_capabilities_receipt_versions COMMAND ${Python3_EXECUTABLE}
            ${PROJECT_SOURCE_DIR}/tests/confirmed_receipt_versions.py $<TARGET_FILE:pineforge-live>
            $<TARGET_FILE:confirmed_receipt_ordinary> $<TARGET_FILE:confirmed_receipt_request>
            $<TARGET_FILE:confirmed_receipt_pooc> $<TARGET_FILE:confirmed_receipt_missing>)
        foreach(confirmed_case IN LISTS _pf_confirmed_cases)
            if(confirmed_case MATCHES "^pooc_" OR confirmed_case STREQUAL "htf15_sma_pooc")
                add_test(NAME confirmed_capabilities_${confirmed_case}_refusal_e2e COMMAND ${Python3_EXECUTABLE}
                    ${PROJECT_SOURCE_DIR}/tests/confirmed_capabilities_refusals.py $<TARGET_FILE:pineforge-live>
                    "${confirmed_case}=$<TARGET_FILE:confirmed_${confirmed_case}>")
            else()
                add_test(NAME confirmed_capabilities_${confirmed_case}_e2e COMMAND ${Python3_EXECUTABLE}
                    ${PROJECT_SOURCE_DIR}/tests/confirmed_capabilities_e2e.py $<TARGET_FILE:pineforge-live>
                    $<TARGET_FILE:native_live_report_oracle> ${confirmed_case} $<TARGET_FILE:confirmed_${confirmed_case}>)
            endif()
            add_executable(test_confirmed_equivalence_${confirmed_case}
                ${PROJECT_SOURCE_DIR}/tests/test_stream_security_equivalence.cpp
                ${PROJECT_SOURCE_DIR}/tests/fixtures/confirmed_capabilities/generated/${confirmed_case}.cpp)
            target_link_libraries(test_confirmed_equivalence_${confirmed_case} PRIVATE PineForge::pineforge)
            target_compile_options(test_confirmed_equivalence_${confirmed_case} PRIVATE -UNDEBUG -ffp-contract=off)
            target_compile_definitions(test_confirmed_equivalence_${confirmed_case} PRIVATE PINEFORGE_SECURITY_CASE="${confirmed_case}")
            add_test(NAME confirmed_capabilities_${confirmed_case}_equivalence COMMAND test_confirmed_equivalence_${confirmed_case} 1 500)
            if(confirmed_case MATCHES "^pooc_" OR confirmed_case STREQUAL "htf15_sma_pooc")
                set_tests_properties(confirmed_capabilities_${confirmed_case}_equivalence PROPERTIES LABELS "future_admission")
            endif()
        endforeach()
        foreach(confirmed_control htf5_close_active htf60_close)
            if(confirmed_control STREQUAL "htf60_close")
                set(_pf_confirmed_clock 15)
            else()
                set(_pf_confirmed_clock 5)
            endif()
            add_test(NAME confirmed_capabilities_${confirmed_control}_tf${_pf_confirmed_clock}_e2e COMMAND ${Python3_EXECUTABLE}
                ${PROJECT_SOURCE_DIR}/tests/confirmed_capabilities_e2e.py $<TARGET_FILE:pineforge-live>
                $<TARGET_FILE:native_live_report_oracle> ${confirmed_control} $<TARGET_FILE:confirmed_${confirmed_control}> ${_pf_confirmed_clock})
            add_test(NAME confirmed_capabilities_${confirmed_control}_tf${_pf_confirmed_clock}_equivalence
                COMMAND test_confirmed_equivalence_${confirmed_control} ${_pf_confirmed_clock} 500)
        endforeach()
    endif()
    else()
        add_test(NAME checked_settings_e2e COMMAND ${CMAKE_COMMAND} -E echo "SKIP private fixtures not present: tests/fixtures/checked_settings/generated.cpp")
        set_tests_properties(checked_settings_e2e PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP private fixtures not present: " LABELS private_fixtures)
        add_test(NAME strategy_capabilities_e2e COMMAND ${CMAKE_COMMAND} -E echo "SKIP private fixtures not present: tests/fixtures/strategy_capabilities.cpp")
        set_tests_properties(strategy_capabilities_e2e PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP private fixtures not present: " LABELS private_fixtures)
        foreach(_pf_ph close clock_flags)
            add_test(NAME capabilities_equivalence_${_pf_ph} COMMAND ${CMAKE_COMMAND} -E echo "SKIP private fixtures not present: tests/fixtures/strategy_capabilities/generated/${_pf_ph}.cpp")
            set_tests_properties(capabilities_equivalence_${_pf_ph} PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP private fixtures not present: " LABELS private_fixtures)
        endforeach()
        add_test(NAME confirmed_capabilities_receipt_versions COMMAND ${CMAKE_COMMAND} -E echo "SKIP private fixtures not present: tests/fixtures/confirmed_capabilities/receipt_versions.cpp")
        set_tests_properties(confirmed_capabilities_receipt_versions PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP private fixtures not present: " LABELS private_fixtures)
        foreach(confirmed_case IN LISTS _pf_confirmed_cases)
            if(confirmed_case MATCHES "^pooc_" OR confirmed_case STREQUAL "htf15_sma_pooc")
                add_test(NAME confirmed_capabilities_${confirmed_case}_refusal_e2e COMMAND ${CMAKE_COMMAND} -E echo "SKIP private fixtures not present: tests/fixtures/confirmed_capabilities/generated/${confirmed_case}.cpp")
                set_tests_properties(confirmed_capabilities_${confirmed_case}_refusal_e2e PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP private fixtures not present: " LABELS private_fixtures)
            else()
                add_test(NAME confirmed_capabilities_${confirmed_case}_e2e COMMAND ${CMAKE_COMMAND} -E echo "SKIP private fixtures not present: tests/fixtures/confirmed_capabilities/generated/${confirmed_case}.cpp")
                set_tests_properties(confirmed_capabilities_${confirmed_case}_e2e PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP private fixtures not present: " LABELS private_fixtures)
            endif()
            add_test(NAME confirmed_capabilities_${confirmed_case}_equivalence COMMAND ${CMAKE_COMMAND} -E echo "SKIP private fixtures not present: tests/fixtures/confirmed_capabilities/generated/${confirmed_case}.cpp")
            set_tests_properties(confirmed_capabilities_${confirmed_case}_equivalence PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP private fixtures not present: " LABELS private_fixtures)
        endforeach()
        foreach(confirmed_control htf5_close_active htf60_close)
            if(confirmed_control STREQUAL "htf60_close")
                set(_pf_confirmed_clock 15)
            else()
                set(_pf_confirmed_clock 5)
            endif()
            add_test(NAME confirmed_capabilities_${confirmed_control}_tf${_pf_confirmed_clock}_e2e COMMAND ${CMAKE_COMMAND} -E echo "SKIP private fixtures not present: tests/fixtures/confirmed_capabilities/generated/${confirmed_control}.cpp")
            set_tests_properties(confirmed_capabilities_${confirmed_control}_tf${_pf_confirmed_clock}_e2e PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP private fixtures not present: " LABELS private_fixtures)
            add_test(NAME confirmed_capabilities_${confirmed_control}_tf${_pf_confirmed_clock}_equivalence COMMAND ${CMAKE_COMMAND} -E echo "SKIP private fixtures not present: tests/fixtures/confirmed_capabilities/generated/${confirmed_control}.cpp")
            set_tests_properties(confirmed_capabilities_${confirmed_control}_tf${_pf_confirmed_clock}_equivalence PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP private fixtures not present: " LABELS private_fixtures)
        endforeach()
        # The refusal shard rows above split the fixture-backed refusal
        # libraries into 8-library batches: 3 request shards and 9 pooc shards
        # over the pinned inventory (the 22 _pf_confirmed_cases plus the 67
        # generated/refused_*.cpp files the fixture removal takes, partitioned
        # by the same regex the present branch uses). The libraries cannot
        # build here, so the shard names that inventory yields are pinned
        # literally, once, each with the removed generated.cpp of its first
        # library, so the row set does not shrink with the fixtures. The ROW
        # list is sorted; the MARKER list is the first library of each shard in
        # the row list's order, and it pairs with the rows by position,
        # POP_FRONT consuming one per row. Drift guard: the two-world check
        # re-derives both from the split over the live tree and requires them.
        set(_pf_refusal_shard_rows
            confirmed_capabilities_refusals_pooc_1
            confirmed_capabilities_refusals_pooc_2
            confirmed_capabilities_refusals_pooc_3
            confirmed_capabilities_refusals_pooc_4
            confirmed_capabilities_refusals_pooc_5
            confirmed_capabilities_refusals_pooc_6
            confirmed_capabilities_refusals_pooc_7
            confirmed_capabilities_refusals_pooc_8
            confirmed_capabilities_refusals_pooc_9
            confirmed_capabilities_refusals_requests_1
            confirmed_capabilities_refusals_requests_2
            confirmed_capabilities_refusals_requests_3
        )
        set(_pf_refusal_shard_first_library
            htf15_sma_pooc
            pooc_close_short
            refused_pooc_close_rule
            refused_pooc_entry_alert
            refused_pooc_fixed_limit
            refused_pooc_mixed_market_bracket
            refused_pooc_pending_bracket
            refused_pooc_risk_direction
            refused_pooc_varip
            htf5_close
            constant_daily
            refused_clock_W
        )
        foreach(_pf_refusal_shard IN LISTS _pf_refusal_shard_rows)
            list(POP_FRONT _pf_refusal_shard_first_library _pf_refusal_shard_marker)
            add_test(NAME ${_pf_refusal_shard} COMMAND ${CMAKE_COMMAND} -E echo "SKIP private fixtures not present: tests/fixtures/confirmed_capabilities/generated/${_pf_refusal_shard_marker}.cpp")
            set_tests_properties(${_pf_refusal_shard} PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP private fixtures not present: " LABELS private_fixtures)
        endforeach()
    endif()
endif()

# The confirmed-capabilities policy witness compiles no fixture; it stays
# registered on the fixture-less tree too.
if(PINEFORGE_BUILD_TESTS AND PINEFORGE_BUILD_SOURCE_LAYER)
        add_executable(test_confirmed_capabilities ${PROJECT_SOURCE_DIR}/tests/test_confirmed_capabilities.cpp)
        target_include_directories(test_confirmed_capabilities PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
        target_compile_features(test_confirmed_capabilities PRIVATE cxx_std_17)
        target_compile_options(test_confirmed_capabilities PRIVATE -UNDEBUG)
        add_test(NAME confirmed_capabilities_policy COMMAND test_confirmed_capabilities)
        add_executable(test_declared_currency ${PROJECT_SOURCE_DIR}/tests/test_declared_currency.cpp)
        target_include_directories(test_declared_currency PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
        target_compile_features(test_declared_currency PRIVATE cxx_std_17)
        add_test(NAME test_declared_currency COMMAND test_declared_currency)
endif()

if(PINEFORGE_BUILD_TESTS AND PINEFORGE_BUILD_SOURCE_LAYER)
    set(_pf_genuine_retry_sanitizer_args)
    if(PINEFORGE_ENABLE_SANITIZERS)
        set(_pf_genuine_retry_sanitizer asan)
    elseif(PINEFORGE_LIVE_TSAN)
        set(_pf_genuine_retry_sanitizer tsan)
    else()
        set(_pf_genuine_retry_sanitizer "")
    endif()
    if(_pf_genuine_retry_sanitizer)
        list(APPEND _pf_genuine_retry_sanitizer_args --sanitizer ${_pf_genuine_retry_sanitizer})
    endif()
    # These corpus-backed rows belong to the runner inventory selected by
    # live-sanitizers/live-tsan. Missing inputs are an explicit CTest SKIP;
    # once the driver starts, its failures cannot take the skip exit code.
    # The cover row checks this list against the driver's PROBES declaration.
    set(_pf_equivalence_probes
        ta-rsi14-cross-50-01
        order-keystone-limit-replace-01
        order-stop-entry-touch-boundary-01
        order-harbor-stop-limit-01
        bracket-trailing-activation-offset-path-01
        pyramid-terrace-staged-entry-01
        order-entry-implicit-reversal-exit-01
        order-tranche-partial-market-close-01)
    set(_pf_equivalence_rows)
    foreach(_pf_equivalence_probe IN LISTS _pf_equivalence_probes)
        add_test(NAME native_live_equivalence_e2e_${_pf_equivalence_probe}
            COMMAND ${Python3_EXECUTABLE} -B
            ${PROJECT_SOURCE_DIR}/tests/native_live_equivalence_ctest.py
            --script ${PROJECT_SOURCE_DIR}/tests/native_live_equivalence_e2e.py
            --probes ${_pf_equivalence_probe}
            --root ${PROJECT_SOURCE_DIR} --build-dir ${PROJECT_BINARY_DIR}
            --libraries-dir ${CMAKE_CURRENT_BINARY_DIR}/native_live_equivalence_e2e/${_pf_equivalence_probe}/libraries
            --out ${CMAKE_CURRENT_BINARY_DIR}/native_live_equivalence_e2e/${_pf_equivalence_probe}/output
            ${_pf_genuine_retry_sanitizer_args})
        set_tests_properties(native_live_equivalence_e2e_${_pf_equivalence_probe} PROPERTIES
            SKIP_RETURN_CODE 77 LABELS private_fixtures
            # The wrapper resolves these products through --build-dir.
            REQUIRED_FILES "$<TARGET_FILE:pineforge-live>;$<TARGET_FILE:pineforge>")
        list(APPEND _pf_equivalence_rows native_live_equivalence_e2e_${_pf_equivalence_probe})
    endforeach()
    add_test(NAME test_native_live_equivalence_split COMMAND ${Python3_EXECUTABLE} -B
        ${PROJECT_SOURCE_DIR}/scripts/test_native_live_equivalence_split.py)
    add_test(NAME native_live_genuine_retry_e2e COMMAND ${Python3_EXECUTABLE} -B
        ${PROJECT_SOURCE_DIR}/tests/native_live_genuine_retry_e2e.py
        --runner $<TARGET_FILE:pineforge-live> --library $<TARGET_FILE:native_live_example>
        --output ${CMAKE_CURRENT_BINARY_DIR}/native_live_genuine_retry_e2e
        ${_pf_genuine_retry_sanitizer_args})
    if(_pf_genuine_retry_sanitizer)
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            set(_pf_genuine_retry_runtime_name "lib${_pf_genuine_retry_sanitizer}.so")
        elseif(APPLE)
            set(_pf_genuine_retry_runtime_name "libclang_rt.${_pf_genuine_retry_sanitizer}_osx_dynamic.dylib")
        else()
            set(_pf_genuine_retry_runtime_name "libclang_rt.${_pf_genuine_retry_sanitizer}-${CMAKE_SYSTEM_PROCESSOR}.so")
        endif()
        execute_process(COMMAND ${CMAKE_CXX_COMPILER} "-print-file-name=${_pf_genuine_retry_runtime_name}"
            OUTPUT_VARIABLE _pf_genuine_retry_runtime OUTPUT_STRIP_TRAILING_WHITESPACE
            RESULT_VARIABLE _pf_genuine_retry_runtime_result)
        if(NOT _pf_genuine_retry_runtime_result EQUAL 0 OR NOT EXISTS "${_pf_genuine_retry_runtime}")
            message(FATAL_ERROR "The live ctypes witnesses require the compiler's shared sanitizer runtime")
        endif()
        if(APPLE)
            set(_pf_genuine_retry_environment "DYLD_INSERT_LIBRARIES=${_pf_genuine_retry_runtime}")
        else()
            set(_pf_genuine_retry_environment "LD_PRELOAD=${_pf_genuine_retry_runtime}")
            if(PINEFORGE_ENABLE_SANITIZERS)
                # AddressSanitizer looks up the real __cxa_throw as the process starts. Python loads
                # no C++ runtime, so without libstdc++ here the first throw in a strategy stops it.
                string(APPEND _pf_genuine_retry_environment ":libstdc++.so.6")
            endif()
        endif()
        if(PINEFORGE_ENABLE_SANITIZERS)
            # Match ci_verify: Apple's runtime has no LeakSanitizer.
            set(_pf_genuine_retry_detect_leaks 1)
            if(APPLE)
                set(_pf_genuine_retry_detect_leaks 0)
            endif()
            list(APPEND _pf_genuine_retry_environment
                "ASAN_OPTIONS=detect_leaks=${_pf_genuine_retry_detect_leaks}:halt_on_error=1:abort_on_error=1"
                "UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1"
                # Expose Python allocations to the allocator the preloaded
                # sanitizer intercepts, including the explicit LSan check.
                "PYTHONMALLOC=malloc")
        else()
            list(APPEND _pf_genuine_retry_environment "TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1")
        endif()
        set_tests_properties(native_live_genuine_retry_e2e ${_pf_equivalence_rows}
            PROPERTIES ENVIRONMENT "${_pf_genuine_retry_environment}")
    endif()
endif()

# Keep the live-only reader out of the installed batch/kernel archives.
# Reuse the runtime's compile options, including its floating-point rules.
add_library(pineforge_live_report STATIC ${PROJECT_SOURCE_DIR}/src/live_report.cpp)
target_link_libraries(pineforge_live_report PUBLIC PineForge::pineforge)
get_target_property(_pf_live_report_compile_options pineforge COMPILE_OPTIONS)
target_compile_options(pineforge_live_report PRIVATE ${_pf_live_report_compile_options})
target_link_libraries(pineforge_live_startup PUBLIC pineforge_live_report)
target_compile_options(pineforge_live_support PRIVATE -ffp-contract=off)

if(PINEFORGE_BUILD_TESTS)
    add_test(NAME ledger_observability_check_selftest COMMAND ${Python3_EXECUTABLE}
        ${PROJECT_SOURCE_DIR}/tests/native_live_ledger_behavior_e2e.py ledger_observability_check_selftest)
    set_tests_properties(ledger_observability_check_selftest PROPERTIES
        LABELS "live_ledger" TIMEOUT 0)
    target_compile_options(pineforge_live_legacy_test_support PRIVATE -ffp-contract=off)
    add_executable(test_live_report ${PROJECT_SOURCE_DIR}/tests/test_live_report.cpp)
    target_include_directories(test_live_report PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/include ${PROJECT_BINARY_DIR}/include)
    target_link_libraries(test_live_report PRIVATE PineForge::pineforge)
    target_compile_options(test_live_report PRIVATE -UNDEBUG)
    add_test(NAME test_live_report COMMAND test_live_report)
    add_executable(test_live_number_memory ${PROJECT_SOURCE_DIR}/tests/test_live_number_memory.cpp)
    target_include_directories(test_live_number_memory PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/include ${PROJECT_BINARY_DIR}/include)
    target_link_libraries(test_live_number_memory PRIVATE PineForge::pineforge)
    target_compile_options(test_live_number_memory PRIVATE -UNDEBUG)
    add_test(NAME test_live_number_memory COMMAND test_live_number_memory)
    add_executable(test_live_report_numbers ${PROJECT_SOURCE_DIR}/tests/test_live_report_numbers.cpp)
    target_link_libraries(test_live_report_numbers PRIVATE PineForge::pineforge)
    target_compile_options(test_live_report_numbers PRIVATE -UNDEBUG)
    add_test(NAME test_live_report_numbers COMMAND test_live_report_numbers)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_executable(test_report_spool_unlink_failure
            ${PROJECT_SOURCE_DIR}/tests/test_report_spool_unlink_failure.cpp)
        target_link_libraries(test_report_spool_unlink_failure PRIVATE PineForge::pineforge)
        target_compile_options(test_report_spool_unlink_failure PRIVATE -UNDEBUG)
        target_link_options(test_report_spool_unlink_failure PRIVATE "LINKER:--wrap=open" "LINKER:--wrap=unlink")
        add_test(NAME test_report_spool_unlink_failure COMMAND test_report_spool_unlink_failure)
    endif()

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_executable(test_service_unlink_failure ${PROJECT_SOURCE_DIR}/tests/test_service_unlink_failure.cpp)
        target_link_libraries(test_service_unlink_failure PRIVATE pineforge_live_support)
        target_link_options(test_service_unlink_failure PRIVATE "LINKER:--wrap=unlink")
        add_test(NAME test_service_unlink_failure COMMAND test_service_unlink_failure)
    endif()
    add_executable(test_live_report_accumulator
        ${PROJECT_SOURCE_DIR}/tests/test_live_report_accumulator.cpp)
    target_include_directories(test_live_report_accumulator PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(test_live_report_accumulator PRIVATE pineforge_live_support pineforge_live_report)
    target_compile_options(test_live_report_accumulator PRIVATE -UNDEBUG -ffp-contract=off)
    add_test(NAME test_live_report_accumulator_equivalence
        COMMAND test_live_report_accumulator equivalence)
    add_test(NAME test_live_report_accumulator_growth
        COMMAND test_live_report_accumulator growth)
    add_test(NAME test_live_ratio_export
        COMMAND test_live_report_accumulator export)
    add_executable(test_live_report_first_read
        ${PROJECT_SOURCE_DIR}/tests/test_live_report_first_read.cpp)
    target_include_directories(test_live_report_first_read PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(test_live_report_first_read PRIVATE pineforge_live_support pineforge_live_report)
    target_compile_options(test_live_report_first_read PRIVATE -UNDEBUG -ffp-contract=off)
    add_test(NAME test_live_report_first_read COMMAND test_live_report_first_read)
    set_tests_properties(test_live_report_first_read PROPERTIES LABELS "mem;LAB-DISKSCRATCH")
    add_test(NAME test_native_live_report_exact_ratio_recovery COMMAND test_native_live_report_cli
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_market_example> exact-ratio-recovery)
    add_test(NAME test_native_live_report_interval_ratio_recovery COMMAND test_native_live_report_cli
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_market_example> interval-ratio-recovery)
    set_tests_properties(test_native_live_report_exact_ratio_recovery
        test_native_live_report_interval_ratio_recovery PROPERTIES TIMEOUT 0)
    # Flat memory, the second row under a finite --max-ledger-bytes (budgeted mode). Their bound is
    # that of the plain program: ThreadSanitizer's own memory grows past it, so its build has no such rows.
    if(NOT PINEFORGE_LIVE_TSAN)
        add_test(NAME test_native_live_report_memory COMMAND test_native_live_report_cli
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_report_example> memory)
        add_test(NAME test_native_live_report_memory_budgeted COMMAND test_native_live_report_cli
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_report_example> memory-budgeted)
        set(_pf_live_memory_rows test_native_live_report_memory test_native_live_report_memory_budgeted)
        # The sanitizer and Debug builds run two sizes (PINEFORGE_REPORT_MEMORY_SIZES in the
        # test); the other builds run its default three. LABELS memory-flat selects the rows.
        if(CMAKE_BUILD_TYPE STREQUAL "Debug" OR PINEFORGE_ENABLE_SANITIZERS)
            set_property(TEST ${_pf_live_memory_rows}
                PROPERTY ENVIRONMENT "PINEFORGE_REPORT_MEMORY_SIZES=1000,10000")
        endif()
        set_tests_properties(${_pf_live_memory_rows} PROPERTIES
            TIMEOUT 0 SKIP_RETURN_CODE 77 LABELS memory-flat)
    endif()
    add_test(NAME test_native_live_report_event_retention COMMAND test_native_live_report_cli
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_market_example> event-retention)
    set_tests_properties(test_native_live_report_event_retention PROPERTIES TIMEOUT 0)
    add_test(NAME test_native_live_report_window_checkpoint_storage COMMAND test_native_live_report_cli
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_report_example> window-checkpoint-storage
        $<TARGET_FILE:live_contract_native_stub>)
    set_tests_properties(test_native_live_report_window_checkpoint_storage PROPERTIES TIMEOUT 0)
    add_test(NAME test_native_live_report_window_checkpoint_streaming COMMAND test_native_live_report_cli
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_report_example> window-checkpoint-streaming)
    set_tests_properties(test_native_live_report_window_checkpoint_streaming PROPERTIES
        TIMEOUT 0 SKIP_RETURN_CODE 77)
    add_dependencies(test_native_live_report_cli live_contract_native_stub)
    # A default run's equity export, pinned to the 1.13.0 build's SHA-256; 77 = not x86-64 Linux.
    add_test(NAME test_native_live_report_default_equity_export COMMAND test_native_live_report_cli
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_report_example> default-equity-export)
    set_tests_properties(test_native_live_report_default_equity_export PROPERTIES TIMEOUT 0 SKIP_RETURN_CODE 77)
    # A ledger on tmpfs (/dev/shm) warns that the spooled rows stay in memory; 77 = no tmpfs.
    add_test(NAME test_native_live_report_tmpfs_spool_warning COMMAND test_native_live_report_cli
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_report_example> tmpfs-spool-warning)
    set_tests_properties(test_native_live_report_tmpfs_spool_warning PROPERTIES TIMEOUT 0 SKIP_RETURN_CODE 77)
    # A default run opens no curve scratch file; the window run does. 77 = not Linux.
    add_test(NAME test_native_live_report_default_no_curve_scratch COMMAND test_native_live_report_cli
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_report_example> default-no-curve-scratch)
    set_tests_properties(test_native_live_report_default_no_curve_scratch PROPERTIES TIMEOUT 0 SKIP_RETURN_CODE 77)
    # Spool writes that fail mid-run, because the test sets a limit for each file: the run finishes, same bytes.
    add_test(NAME test_native_live_report_spool_write_failure COMMAND test_native_live_report_cli
        $<TARGET_FILE:pineforge-live-test> $<TARGET_FILE:native_live_report_example> spool-write-failure)
    set_tests_properties(test_native_live_report_spool_write_failure PROPERTIES TIMEOUT 0)
    add_dependencies(test_native_live_report_cli pineforge-live-test)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_test(NAME test_native_live_report_spool_probe_failure COMMAND test_native_live_report_cli
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_report_example> spool-probe-failure)
        set_tests_properties(test_native_live_report_spool_probe_failure PROPERTIES TIMEOUT 0)
    endif()
    add_executable(test_native_live_recovery_spool_warning
        ${PROJECT_SOURCE_DIR}/tests/test_native_live_recovery_spool_warning.cpp)
    target_link_libraries(test_native_live_recovery_spool_warning PRIVATE ${_pf_sqlite_target} Threads::Threads)
    target_compile_options(test_native_live_recovery_spool_warning PRIVATE -UNDEBUG)
    add_test(NAME test_native_live_recovery_spool_warning COMMAND test_native_live_recovery_spool_warning
        $<TARGET_FILE:pineforge-live-test> $<TARGET_FILE:native_live_report_example>)
    set_tests_properties(test_native_live_recovery_spool_warning PROPERTIES TIMEOUT 0)
    add_dependencies(test_native_live_recovery_spool_warning pineforge-live-test native_live_report_example)
    add_executable(test_native_live_report_curve_staging_work
        ${PROJECT_SOURCE_DIR}/tests/test_native_live_report_curve_staging_work.cpp)
    target_include_directories(test_native_live_report_curve_staging_work PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(test_native_live_report_curve_staging_work PRIVATE pineforge_live_support pineforge_live_report)
    target_compile_options(test_native_live_report_curve_staging_work PRIVATE -UNDEBUG -ffp-contract=off)
    add_test(NAME test_native_live_report_curve_staging_work
        COMMAND test_native_live_report_curve_staging_work)
    set_tests_properties(test_native_live_report_curve_staging_work PROPERTIES TIMEOUT 0)
    add_test(NAME test_native_live_report_storage_stop_refresh COMMAND test_native_live_report_cli
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_report_example> storage-stop-refresh)
    add_test(NAME test_native_live_report_ratio_marker_replay COMMAND test_native_live_report_cli
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_market_example> ratio-marker-replay)
    add_test(NAME test_native_live_report_historical_ratio_export COMMAND test_native_live_report_cli
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_report_example> historical-ratio-export)
    set_tests_properties(test_native_live_report_storage_stop_refresh
        test_native_live_report_ratio_marker_replay test_native_live_report_historical_ratio_export
        PROPERTIES TIMEOUT 0)
    add_library(native_live_report_example MODULE
        ${PROJECT_SOURCE_DIR}/tests/native_live_report_strategy.cpp)
    target_link_libraries(native_live_report_example PRIVATE PineForge::pineforge)
    target_compile_options(native_live_report_example PRIVATE -fvisibility=hidden -ffp-contract=off -UNDEBUG)
    set_target_properties(native_live_report_example PROPERTIES PREFIX "")
    add_dependencies(test_native_live_report_cli native_live_report_example)
    if(PINEFORGE_BUILD_SOURCE_LAYER)
        add_test(NAME native_live_ratio_interval_e2e COMMAND ${Python3_EXECUTABLE}
            ${PROJECT_SOURCE_DIR}/tests/native_live_ratio_interval_e2e.py $<TARGET_FILE:pineforge-live>
            $<TARGET_FILE:native_live_report_oracle> $<TARGET_FILE:native_live_example>)
        add_test(NAME native_live_stdin_idle_e2e COMMAND ${Python3_EXECUTABLE}
            ${PROJECT_SOURCE_DIR}/tests/native_live_stdin_idle_e2e.py $<TARGET_FILE:pineforge-live>
            $<TARGET_FILE:native_live_report_oracle> $<TARGET_FILE:native_live_example>)
    endif()
    add_test(NAME test_live_report_accumulator_commit_retry
        COMMAND test_live_report_accumulator commit-retry)
    add_test(NAME test_native_live_report_storage_stop_first_input COMMAND test_native_live_report_cli
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_report_example> storage-stop-first-input)
    add_test(NAME test_native_live_report_ratio_body_replay COMMAND test_native_live_report_cli
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_market_example> ratio-body-replay)
    set_tests_properties(test_live_report_accumulator_commit_retry
        test_native_live_report_storage_stop_first_input test_native_live_report_ratio_body_replay
        PROPERTIES TIMEOUT 0)
endif()

if(PINEFORGE_BUILD_TESTS AND PINEFORGE_BUILD_SOURCE_LAYER)
    set(_pf_layout_proof_command ${Python3_EXECUTABLE}
        ${PROJECT_SOURCE_DIR}/tests/native_live_startup_e2e.py $<TARGET_FILE:pineforge-live>
        $<TARGET_FILE:native_live_example> $<TARGET_FILE:native_market_example>
        $<TARGET_FILE:live_contract_absent> $<TARGET_FILE:live_contract_unknown>
        $<TARGET_FILE:live_contract_native_no_export> $<TARGET_FILE:live_contract_native_stub>
        $<TARGET_FILE:test_native_live_report_cli>)
    add_test(NAME native_live_engine_layout_e2e
        COMMAND ${_pf_layout_proof_command} engine-layout)
    add_test(NAME native_live_opaque_report_e2e
        COMMAND ${_pf_layout_proof_command} opaque-report)
    set_tests_properties(native_live_engine_layout_e2e native_live_opaque_report_e2e
        PROPERTIES TIMEOUT 0)
    add_test(NAME native_live_old_layout_report_e2e COMMAND ${Python3_EXECUTABLE}
        ${PROJECT_SOURCE_DIR}/tests/native_live_startup_e2e.py $<TARGET_FILE:pineforge-live>
        $<TARGET_FILE:native_live_example> $<TARGET_FILE:native_market_example>
        $<TARGET_FILE:live_contract_absent> $<TARGET_FILE:live_contract_unknown>
        $<TARGET_FILE:live_contract_native_no_export> $<TARGET_FILE:live_contract_old_layout>
        $<TARGET_FILE:test_native_live_report_cli> old-layout-report)
    add_dependencies(test_native_live_report_cli live_contract_old_layout)
    # A module built against 1.13.x headers declares stamp 4: the runner refuses it.
    add_test(NAME native_live_prior_release_layout_e2e COMMAND ${Python3_EXECUTABLE}
        ${PROJECT_SOURCE_DIR}/tests/native_live_startup_e2e.py $<TARGET_FILE:pineforge-live>
        $<TARGET_FILE:native_live_example> $<TARGET_FILE:native_market_example>
        $<TARGET_FILE:live_contract_absent> $<TARGET_FILE:live_contract_unknown>
        $<TARGET_FILE:live_contract_native_no_export> $<TARGET_FILE:live_contract_prior_release_layout>
        $<TARGET_FILE:test_native_live_report_cli> prior-release-layout-report)
    add_dependencies(test_native_live_report_cli live_contract_prior_release_layout)
    # A module built against stamp-6 headers declares stamp 6: the runner refuses it.
    add_test(NAME native_live_stamp6_layout_e2e COMMAND ${Python3_EXECUTABLE}
        ${PROJECT_SOURCE_DIR}/tests/native_live_startup_e2e.py $<TARGET_FILE:pineforge-live>
        $<TARGET_FILE:native_live_example> $<TARGET_FILE:native_market_example>
        $<TARGET_FILE:live_contract_absent> $<TARGET_FILE:live_contract_unknown>
        $<TARGET_FILE:live_contract_native_no_export> $<TARGET_FILE:live_contract_stamp6_layout>
        $<TARGET_FILE:test_native_live_report_cli> stamp6-layout-report)
    add_dependencies(test_native_live_report_cli live_contract_stamp6_layout)
endif()

if(PINEFORGE_BUILD_TESTS AND CMAKE_SYSTEM_NAME STREQUAL "Linux"
   AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    # The real CLI entry and libraries, with external link observers only.
    # This target can also be linked against the frozen runner implementation.
    add_executable(pineforge-live-observed main.cpp
        ${PROJECT_SOURCE_DIR}/tests/native_live_ledger_work_observer.cpp)
    target_link_libraries(pineforge-live-observed PRIVATE pineforge_live_startup ${CMAKE_DL_LIBS})
    target_compile_options(pineforge-live-observed PRIVATE -Wall -Wextra -Wpedantic -Werror=switch -ffp-contract=off)
    set(_pf_live_ratio_symbol
        "_ZN9pineforge7metrics20compute_equity_statsEPK17pf_equity_point_sldRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEddld")
    target_link_options(pineforge-live-observed PRIVATE
        "LINKER:--wrap=sqlite3_prepare_v2" "LINKER:--wrap=sqlite3_exec"
        "LINKER:--wrap=sqlite3_step" "LINKER:--wrap=sqlite3_finalize"
        "LINKER:--wrap=_ZNSt6chrono3_V212system_clock3nowEv"
        "LINKER:--wrap=_ZNSt6chrono3_V212steady_clock3nowEv"
        "LINKER:--wrap=_ZNSt10filesystem5spaceERKNS_7__cxx114pathERSt10error_code"
        "LINKER:--wrap=dlsym" "LINKER:--wrap=_ZNSolsEd"
        "LINKER:--wrap=_ZNSo9_M_insertIdEERSoT_" "LINKER:--wrap=_ZSt8to_charsPcS_dSt12chars_formati"
        "LINKER:--wrap=${_pf_live_ratio_symbol}")
    add_library(native_live_ledger_work_strategy MODULE
        ${PROJECT_SOURCE_DIR}/tests/native_live_ledger_work_strategy.cpp)
    target_link_libraries(native_live_ledger_work_strategy PRIVATE PineForge::pineforge)
    target_compile_options(native_live_ledger_work_strategy PRIVATE -fvisibility=hidden -ffp-contract=off -UNDEBUG)
    set_target_properties(native_live_ledger_work_strategy PROPERTIES PREFIX "")
    add_dependencies(pineforge-live-observed native_live_ledger_fixture_writer native_live_ledger_work_strategy)
    set(_pf_ledger_rows delivery_pending_tail_work ledger_observability_status report_default_delta_work
        restart_ratio_work restart_ledger_work restart_report_work restart_digest_work)
    if(PINEFORGE_ENABLE_SANITIZERS OR PINEFORGE_LIVE_TSAN)
        # These two count work and take about 14 minutes each even in Release: native and kernel run them.
        list(REMOVE_ITEM _pf_ledger_rows delivery_pending_tail_work report_default_delta_work)
    endif()
    foreach(_pf_ledger_row IN LISTS _pf_ledger_rows)
        add_test(NAME ${_pf_ledger_row} COMMAND ${Python3_EXECUTABLE}
            ${PROJECT_SOURCE_DIR}/tests/native_live_ledger_behavior_e2e.py ${_pf_ledger_row}
            --runner $<TARGET_FILE:pineforge-live-observed>
            --strategy $<TARGET_FILE:native_live_ledger_work_strategy>
            --fixture-writer $<TARGET_FILE:native_live_ledger_fixture_writer>
            --artifacts ${PROJECT_BINARY_DIR}/ledger-behavior-artifacts)
        set_tests_properties(${_pf_ledger_row} PROPERTIES LABELS "slow;live_ledger" TIMEOUT 0)
    endforeach()
    add_test(NAME ledger_observability_status_concurrent_write COMMAND ${Python3_EXECUTABLE}
        ${PROJECT_SOURCE_DIR}/tests/native_live_ledger_behavior_e2e.py ledger_observability_status
        --runner $<TARGET_FILE:pineforge-live-observed>
        --strategy $<TARGET_FILE:native_live_ledger_work_strategy>
        --fixture-writer $<TARGET_FILE:native_live_ledger_fixture_writer>
        --artifacts ${PROJECT_BINARY_DIR}/ledger-behavior-artifacts
        --force-write-between-samples-bytes 201326592)
    set_tests_properties(ledger_observability_status_concurrent_write PROPERTIES
        LABELS "slow;live_ledger;serial-slice" TIMEOUT 0 RUN_SERIAL TRUE)
    add_test(NAME native_live_ledger_behavior_e2e COMMAND ${Python3_EXECUTABLE}
        ${PROJECT_SOURCE_DIR}/tests/native_live_ledger_behavior_e2e.py report_jsonl_delta_v2_contract
        --runner $<TARGET_FILE:pineforge-live-observed>
        --strategy $<TARGET_FILE:native_live_ledger_work_strategy>
        --fixture-writer $<TARGET_FILE:native_live_ledger_fixture_writer>
        --artifacts ${PROJECT_BINARY_DIR}/ledger-behavior-artifacts)
    set_tests_properties(native_live_ledger_behavior_e2e PROPERTIES
        LABELS "slow;live_ledger" TIMEOUT 0)
endif()
# The finished trade text companion (--trade-text) and later opt-in test blocks
# stay at the end of this file so the cited line numbers above do not shift.
if(PINEFORGE_BUILD_TESTS AND PINEFORGE_BUILD_SOURCE_LAYER)
    add_library(trade_text_strategy MODULE
        ${PROJECT_SOURCE_DIR}/tests/test_trade_text_strategy.cpp)
    target_link_libraries(trade_text_strategy PRIVATE PineForge::pineforge)
    target_compile_definitions(trade_text_strategy PRIVATE PINEFORGE_TRADE_TEXT_MODULE=1)
    target_compile_options(trade_text_strategy PRIVATE -fvisibility=hidden -ffp-contract=off -UNDEBUG)
    add_test(NAME native_live_trade_text_e2e COMMAND ${Python3_EXECUTABLE} -B
        ${PROJECT_SOURCE_DIR}/tests/native_live_trade_text_e2e.py
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:trade_text_strategy>
        ${CMAKE_CURRENT_BINARY_DIR}/trade-text)
endif()

if(PINEFORGE_BUILD_TESTS)
    add_library(native_order_events_strategy MODULE
        ${PROJECT_SOURCE_DIR}/tests/test_native_live_order_events.cpp)
    target_compile_definitions(native_order_events_strategy PRIVATE PF_TEST_ORDER_EVENTS_PLUGIN=1)
    target_link_libraries(native_order_events_strategy PRIVATE PineForge::pineforge)
    target_compile_options(native_order_events_strategy PRIVATE -fvisibility=hidden -ffp-contract=off -UNDEBUG)
    if(APPLE)
        target_link_options(native_order_events_strategy PRIVATE "LINKER:-u,_pf_abi_version")
    else()
        target_link_options(native_order_events_strategy PRIVATE "LINKER:-u,pf_abi_version")
    endif()
    set_target_properties(native_order_events_strategy PROPERTIES PREFIX "")
    add_executable(test_native_live_order_events
        ${PROJECT_SOURCE_DIR}/tests/test_native_live_order_events.cpp)
    target_include_directories(test_native_live_order_events PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/include ${PROJECT_BINARY_DIR}/include)
    target_link_libraries(test_native_live_order_events PRIVATE pineforge_live_support pineforge_live_report)
    target_compile_options(test_native_live_order_events PRIVATE -Wswitch -Werror=switch -UNDEBUG -ffp-contract=off)
    add_dependencies(test_native_live_order_events pineforge-live native_order_events_strategy)
    if(PINEFORGE_BUILD_SOURCE_LAYER)
        add_library(native_order_events_pine_strategy MODULE
            ${PROJECT_SOURCE_DIR}/tests/test_native_live_order_events.cpp)
        target_compile_definitions(native_order_events_pine_strategy PRIVATE PF_TEST_ORDER_EVENTS_PINE_PLUGIN=1)
        target_link_libraries(native_order_events_pine_strategy PRIVATE PineForge::pineforge)
        target_compile_options(native_order_events_pine_strategy PRIVATE -fvisibility=hidden -ffp-contract=off -UNDEBUG)
        if(APPLE)
            target_link_options(native_order_events_pine_strategy PRIVATE "LINKER:-u,_pf_abi_version")
        else()
            target_link_options(native_order_events_pine_strategy PRIVATE "LINKER:-u,pf_abi_version")
        endif()
        set_target_properties(native_order_events_pine_strategy PROPERTIES PREFIX "")
        target_compile_definitions(test_native_live_order_events PRIVATE PF_TEST_HAS_SOURCE_LAYER=1)
        add_dependencies(test_native_live_order_events native_order_events_pine_strategy)
        add_test(NAME test_native_live_order_events COMMAND test_native_live_order_events
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_order_events_strategy>
            $<TARGET_FILE:native_order_events_pine_strategy>)
    else()
        add_test(NAME test_native_live_order_events COMMAND test_native_live_order_events
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_order_events_strategy>)
    endif()
endif()

if(PINEFORGE_BUILD_TESTS)
    add_library(issue_1165_live_stream_end_strategy MODULE
        ${PROJECT_SOURCE_DIR}/tests/test_issue_1165_live_stream_end_strategy.cpp)
    target_link_libraries(issue_1165_live_stream_end_strategy PRIVATE PineForge::pineforge)
    target_compile_options(issue_1165_live_stream_end_strategy PRIVATE -fvisibility=hidden -ffp-contract=off -UNDEBUG)
    set_target_properties(issue_1165_live_stream_end_strategy PROPERTIES PREFIX "")
    add_executable(test_issue_1165_live_stream_end
        ${PROJECT_SOURCE_DIR}/tests/test_issue_1165_live_stream_end.cpp)
    target_include_directories(test_issue_1165_live_stream_end PRIVATE
        ${PROJECT_SOURCE_DIR}/include ${PROJECT_BINARY_DIR}/include)
    target_compile_options(test_issue_1165_live_stream_end PRIVATE -UNDEBUG -ffp-contract=off)
    target_link_libraries(test_issue_1165_live_stream_end PRIVATE ${CMAKE_DL_LIBS} Threads::Threads)
    add_dependencies(test_issue_1165_live_stream_end pineforge-live issue_1165_live_stream_end_strategy)
    add_test(NAME test_issue_1165_live_stream_end COMMAND test_issue_1165_live_stream_end
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:issue_1165_live_stream_end_strategy>)
endif()
if(PINEFORGE_BUILD_TESTS)
    add_library(native_live_replay_native_strategy MODULE
        ${PROJECT_SOURCE_DIR}/tests/native_live_replay_native_strategy.cpp)
    target_link_libraries(native_live_replay_native_strategy PRIVATE PineForge::pineforge)
    target_compile_options(native_live_replay_native_strategy PRIVATE -fvisibility=hidden -ffp-contract=off -UNDEBUG)
    set_target_properties(native_live_replay_native_strategy PROPERTIES PREFIX "")
    add_executable(test_native_live_replay_equivalence
        ${PROJECT_SOURCE_DIR}/tests/test_native_live_replay_equivalence.cpp)
    target_link_libraries(test_native_live_replay_equivalence PRIVATE pineforge_live_startup ${CMAKE_DL_LIBS})
    target_compile_options(test_native_live_replay_equivalence PRIVATE -UNDEBUG -ffp-contract=off)
    add_dependencies(test_native_live_replay_equivalence pineforge-live native_live_replay_native_strategy)
    add_test(NAME test_native_live_replay_bars_native_config
        COMMAND test_native_live_replay_equivalence
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_native_strategy> bars-native-config)
    add_test(NAME test_native_live_replay_ticks_native_config
        COMMAND test_native_live_replay_equivalence
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_native_strategy> ticks-native-config)
    add_test(NAME test_native_live_replay_native_config_input
        COMMAND test_native_live_replay_equivalence
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_native_strategy> native-config-input)
    add_test(NAME test_native_live_replay_batch_intake_native_config
        COMMAND test_native_live_replay_equivalence
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_native_strategy> batch-intake-native-config)
    add_test(NAME test_native_live_replay_stop_resume_native_config
        COMMAND test_native_live_replay_equivalence
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_native_strategy> stop-resume-native-config)
    add_test(NAME test_native_live_replay_http_polling_native_config
        COMMAND test_native_live_replay_equivalence
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_native_strategy> http-polling-native-config)
    add_test(NAME test_native_live_replay_websocket_native_config
        COMMAND test_native_live_replay_equivalence
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_native_strategy> websocket-native-config)
    add_test(NAME test_native_live_replay_webhook_native_config
        COMMAND test_native_live_replay_equivalence
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_native_strategy> webhook-native-config)
    add_test(NAME test_native_live_replay_service_native_config
        COMMAND test_native_live_replay_equivalence
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_native_strategy> service-native-config)
    add_test(NAME test_native_live_replay_report_variants_native_config
        COMMAND test_native_live_replay_equivalence
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_native_strategy> report-variants-native-config)
    set_tests_properties(test_native_live_replay_bars_native_config
        test_native_live_replay_ticks_native_config
        test_native_live_replay_native_config_input
        test_native_live_replay_batch_intake_native_config
        test_native_live_replay_stop_resume_native_config
        test_native_live_replay_http_polling_native_config
        test_native_live_replay_websocket_native_config
        test_native_live_replay_webhook_native_config
        test_native_live_replay_service_native_config
        test_native_live_replay_report_variants_native_config PROPERTIES TIMEOUT 0)
    set_tests_properties(test_native_live_replay_websocket_native_config PROPERTIES SKIP_RETURN_CODE 77)
    if(PINEFORGE_BUILD_SOURCE_LAYER)
        add_library(native_live_replay_pine_strategy MODULE
            ${PROJECT_SOURCE_DIR}/tests/native_live_replay_pine_strategy.cpp)
        target_link_libraries(native_live_replay_pine_strategy PRIVATE PineForge::pineforge)
        target_compile_options(native_live_replay_pine_strategy PRIVATE -fvisibility=hidden -ffp-contract=off -UNDEBUG)
        set_target_properties(native_live_replay_pine_strategy PROPERTIES PREFIX "")
        add_dependencies(test_native_live_replay_equivalence native_live_replay_pine_strategy)
        add_test(NAME test_native_live_replay_bars_1m
            COMMAND test_native_live_replay_equivalence
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_pine_strategy> bars-1m)
        add_test(NAME test_native_live_replay_bars_chart_tf
            COMMAND test_native_live_replay_equivalence
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_pine_strategy> bars-chart-tf)
        add_test(NAME test_native_live_replay_ticks_pine
            COMMAND test_native_live_replay_equivalence
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_pine_strategy> ticks-pine)
        add_test(NAME test_native_live_replay_batch_intake_pine
            COMMAND test_native_live_replay_equivalence
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_pine_strategy> batch-intake-pine)
        add_test(NAME test_native_live_replay_stop_resume_pine
            COMMAND test_native_live_replay_equivalence
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_pine_strategy> stop-resume-pine)
        add_test(NAME test_native_live_replay_http_polling_pine
            COMMAND test_native_live_replay_equivalence
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_pine_strategy> http-polling-pine)
        add_test(NAME test_native_live_replay_websocket_pine
            COMMAND test_native_live_replay_equivalence
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_pine_strategy> websocket-pine)
        add_test(NAME test_native_live_replay_webhook_pine
            COMMAND test_native_live_replay_equivalence
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_pine_strategy> webhook-pine)
        add_test(NAME test_native_live_replay_service_pine
            COMMAND test_native_live_replay_equivalence
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_pine_strategy> service-pine)
        add_test(NAME test_native_live_replay_report_variants_pine
            COMMAND test_native_live_replay_equivalence
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_pine_strategy> report-variants-pine)
        set_tests_properties(test_native_live_replay_bars_1m test_native_live_replay_bars_chart_tf
            test_native_live_replay_ticks_pine test_native_live_replay_batch_intake_pine
            test_native_live_replay_stop_resume_pine
            test_native_live_replay_http_polling_pine
            test_native_live_replay_websocket_pine
            test_native_live_replay_webhook_pine
            test_native_live_replay_service_pine
            test_native_live_replay_report_variants_pine PROPERTIES TIMEOUT 0)
        set_tests_properties(test_native_live_replay_websocket_pine PROPERTIES SKIP_RETURN_CODE 77)
        add_test(NAME test_native_live_replay_order_events_bars_1m
            COMMAND test_native_live_replay_equivalence
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_pine_strategy> bars-1m-order-events)
        add_test(NAME test_native_live_replay_order_events_bars_chart_tf
            COMMAND test_native_live_replay_equivalence
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_pine_strategy> bars-chart-tf-order-events)
        add_test(NAME test_native_live_replay_order_events_ticks_pine
            COMMAND test_native_live_replay_equivalence
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_pine_strategy> ticks-pine-order-events)
        add_test(NAME test_native_live_replay_order_events_batch_intake_pine
            COMMAND test_native_live_replay_equivalence
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_pine_strategy> batch-intake-pine-order-events)
        add_test(NAME test_native_live_replay_order_events_stop_resume_pine
            COMMAND test_native_live_replay_equivalence
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_pine_strategy> stop-resume-pine-order-events)
        add_test(NAME test_native_live_replay_order_events_waiting_pine
            COMMAND test_native_live_replay_equivalence
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_pine_strategy> waiting-pine-order-events)
        add_test(NAME test_native_live_replay_order_events_http_polling_pine
            COMMAND test_native_live_replay_equivalence
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_pine_strategy> http-polling-pine-order-events)
        add_test(NAME test_native_live_replay_order_events_websocket_pine
            COMMAND test_native_live_replay_equivalence
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_pine_strategy> websocket-pine-order-events)
        add_test(NAME test_native_live_replay_order_events_webhook_pine
            COMMAND test_native_live_replay_equivalence
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_pine_strategy> webhook-pine-order-events)
        add_test(NAME test_native_live_replay_order_events_service_pine
            COMMAND test_native_live_replay_equivalence
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_pine_strategy> service-pine-order-events)
        add_test(NAME test_native_live_replay_order_events_report_variants_pine
            COMMAND test_native_live_replay_equivalence
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_pine_strategy> report-variants-pine-order-events)
        set_tests_properties(test_native_live_replay_order_events_bars_1m
            test_native_live_replay_order_events_bars_chart_tf
            test_native_live_replay_order_events_ticks_pine
            test_native_live_replay_order_events_batch_intake_pine
            test_native_live_replay_order_events_stop_resume_pine
            test_native_live_replay_order_events_waiting_pine
            test_native_live_replay_order_events_http_polling_pine
            test_native_live_replay_order_events_websocket_pine
            test_native_live_replay_order_events_webhook_pine
            test_native_live_replay_order_events_service_pine
            test_native_live_replay_order_events_report_variants_pine PROPERTIES TIMEOUT 0)
        set_tests_properties(test_native_live_replay_order_events_websocket_pine PROPERTIES SKIP_RETURN_CODE 77)
    endif()
    add_test(NAME test_native_live_replay_order_events_bars_native_config
        COMMAND test_native_live_replay_equivalence
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_native_strategy> bars-native-config-order-events)
    add_test(NAME test_native_live_replay_order_events_ticks_native_config
        COMMAND test_native_live_replay_equivalence
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_native_strategy> ticks-native-config-order-events)
    add_test(NAME test_native_live_replay_order_events_batch_intake_native_config
        COMMAND test_native_live_replay_equivalence
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_native_strategy> batch-intake-native-config-order-events)
    add_test(NAME test_native_live_replay_order_events_stop_resume_native_config
        COMMAND test_native_live_replay_equivalence
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_native_strategy> stop-resume-native-config-order-events)
    add_test(NAME test_native_live_replay_order_events_http_polling_native_config
        COMMAND test_native_live_replay_equivalence
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_native_strategy> http-polling-native-config-order-events)
    add_test(NAME test_native_live_replay_order_events_websocket_native_config
        COMMAND test_native_live_replay_equivalence
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_native_strategy> websocket-native-config-order-events)
    add_test(NAME test_native_live_replay_order_events_webhook_native_config
        COMMAND test_native_live_replay_equivalence
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_native_strategy> webhook-native-config-order-events)
    add_test(NAME test_native_live_replay_order_events_service_native_config
        COMMAND test_native_live_replay_equivalence
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_native_strategy> service-native-config-order-events)
    add_test(NAME test_native_live_replay_order_events_report_variants_native_config
        COMMAND test_native_live_replay_equivalence
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_replay_native_strategy> report-variants-native-config-order-events)
    set_tests_properties(test_native_live_replay_order_events_bars_native_config
        test_native_live_replay_order_events_ticks_native_config
        test_native_live_replay_order_events_batch_intake_native_config
        test_native_live_replay_order_events_stop_resume_native_config
        test_native_live_replay_order_events_http_polling_native_config
        test_native_live_replay_order_events_websocket_native_config
        test_native_live_replay_order_events_webhook_native_config
        test_native_live_replay_order_events_service_native_config
        test_native_live_replay_order_events_report_variants_native_config PROPERTIES TIMEOUT 0)
    set_tests_properties(test_native_live_replay_order_events_websocket_native_config PROPERTIES SKIP_RETURN_CODE 77)
endif()
# The peak is that of the plain program, so not under a checker that adds its own.
if(PINEFORGE_BUILD_TESTS AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT PINEFORGE_ENABLE_SANITIZERS
   AND NOT PINEFORGE_ENABLE_COVERAGE AND NOT PINEFORGE_LIVE_TSAN)
    set(_pf_live_memory_hosts native)
    if(PINEFORGE_BUILD_SOURCE_LAYER)
        list(APPEND _pf_live_memory_hosts pine)
    endif()
    foreach(host IN LISTS _pf_live_memory_hosts)
        # It holds the whole engine, as a released module does.
        add_library(native_live_memory_${host} MODULE
            ${PROJECT_SOURCE_DIR}/tests/native_live_memory_strategy.cpp)
        target_link_libraries(native_live_memory_${host} PRIVATE PineForge::pineforge)
        target_link_options(native_live_memory_${host} PRIVATE
            "-Wl,--whole-archive" "$<TARGET_FILE:pineforge>" "-Wl,--no-whole-archive")
        target_compile_options(native_live_memory_${host} PRIVATE -fvisibility=hidden -ffp-contract=off -UNDEBUG)
        set_target_properties(native_live_memory_${host} PROPERTIES PREFIX "")
        add_test(NAME native_live_memory_first_report_${host}
            COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_native_live_memory.py
                first_report ${host} $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_memory_${host}>)
        add_test(NAME native_live_memory_limit_${host}
            COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_native_live_memory.py
                limited ${host} $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_memory_${host}>)
        set_tests_properties(native_live_memory_first_report_${host} native_live_memory_limit_${host}
            PROPERTIES LABELS "slow;mem")
    endforeach()
    if(TARGET native_live_memory_pine)
        target_compile_definitions(native_live_memory_pine PRIVATE TEST_PINE_MODULE=1)
    endif()
    add_test(NAME native_live_memory_limit_refused
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_native_live_memory.py
            refused native $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_memory_native>)
    add_test(NAME native_live_memory_long_file
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_native_live_memory.py
            long_file native $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_memory_native>)
    add_executable(test_live_heap ${PROJECT_SOURCE_DIR}/tests/test_live_heap.cpp)
    target_link_libraries(test_live_heap PRIVATE pineforge_live_startup)
    target_compile_options(test_live_heap PRIVATE -UNDEBUG)
    add_test(NAME test_live_heap COMMAND test_live_heap)
    set_tests_properties(test_live_heap PROPERTIES LABELS "mem;LAB-DISKSCRATCH")
    # One limit for the whole run. TMPDIR, or else the build directory, has to lie on a disk.
    foreach(host IN LISTS _pf_live_memory_hosts)
        add_library(native_live_limit_${host} MODULE
            ${PROJECT_SOURCE_DIR}/tests/native_live_limit_strategy.cpp)
        target_link_libraries(native_live_limit_${host} PRIVATE PineForge::pineforge)
        target_link_options(native_live_limit_${host} PRIVATE
            "-Wl,--whole-archive" "$<TARGET_FILE:pineforge>" "-Wl,--no-whole-archive")
        target_compile_options(native_live_limit_${host} PRIVATE -fvisibility=hidden -ffp-contract=off -UNDEBUG)
        set_target_properties(native_live_limit_${host} PROPERTIES PREFIX "")
        set(_pf_live_limit_cases numbers numbers_large bars ticks budget resumed refused outgrows small_disk matrices
            throws ends goes_on)
        if(host STREQUAL "pine")
            target_compile_definitions(native_live_limit_${host} PRIVATE TEST_PINE_MODULE=1)
            list(APPEND _pf_live_limit_cases order_events few_calls)
        else()
            list(APPEND _pf_live_limit_cases divided memory_folder below_minimum full_disk pipe)
        endif()
        foreach(case IN LISTS _pf_live_limit_cases)
            set(_pf_live_limit_module native_live_memory_${host})
            if(case MATCHES "^(outgrows|small_disk|matrices|throws|ends|goes_on)$") # a script that keeps lists
                set(_pf_live_limit_module native_live_limit_${host})
            endif()
            set(_pf_live_limit_program pineforge-live)
            if(case STREQUAL "full_disk") # the test sets how much one file takes
                set(_pf_live_limit_program pineforge-live-test)
            endif()
            set(_pf_live_limit_labels mem LAB-DISKSCRATCH)
            if(case MATCHES "^(numbers_large|bars|ticks|budget|order_events)$")
                list(APPEND _pf_live_limit_labels slow)
            endif()
            add_test(NAME native_live_limit_${case}_${host}
                COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_native_live_limit.py
                    ${case} ${host} $<TARGET_FILE:${_pf_live_limit_program}> $<TARGET_FILE:${_pf_live_limit_module}>)
            set_tests_properties(native_live_limit_${case}_${host} PROPERTIES LABELS "${_pf_live_limit_labels}")
        endforeach()
    endforeach()
endif()
# The messages of a run that comes above its position limit.
if(PINEFORGE_BUILD_TESTS AND PINEFORGE_BUILD_SOURCE_LAYER)
    add_library(native_live_units_below_zero MODULE
        ${PROJECT_SOURCE_DIR}/tests/native_live_units_below_zero_strategy.cpp)
    target_link_libraries(native_live_units_below_zero PRIVATE PineForge::pineforge)
    target_compile_options(native_live_units_below_zero PRIVATE -fvisibility=hidden -ffp-contract=off -UNDEBUG)
    set_target_properties(native_live_units_below_zero PROPERTIES PREFIX "")
    add_test(NAME native_live_units_below_zero_e2e COMMAND ${Python3_EXECUTABLE} -B
        ${PROJECT_SOURCE_DIR}/tests/test_native_live_units_below_zero.py
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_units_below_zero>)
endif()
# 1.16.0 refused a price of 0 in the feed. 2.0.0 took it, and a stop filled at 0. Now it is time without a trade.
if(PINEFORGE_BUILD_TESTS AND PINEFORGE_BUILD_SOURCE_LAYER)
    add_library(native_live_price_of_zero_strategy MODULE
        ${PROJECT_SOURCE_DIR}/tests/native_live_price_of_zero_strategy.cpp)
    target_link_libraries(native_live_price_of_zero_strategy PRIVATE PineForge::pineforge)
    target_compile_options(native_live_price_of_zero_strategy PRIVATE
        -fvisibility=hidden -ffp-contract=off -UNDEBUG)
    set_target_properties(native_live_price_of_zero_strategy PROPERTIES PREFIX "")
    add_test(NAME native_live_price_of_zero_refused_by_1_16_0_taken_by_2_0_0 COMMAND ${Python3_EXECUTABLE} -B
        ${PROJECT_SOURCE_DIR}/tests/test_native_live_price_of_zero.py
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_price_of_zero_strategy>
        $<TARGET_FILE:native_live_replay_native_strategy>)
endif()
# A run that was stopped goes on from the state beside its ledger.
if(PINEFORGE_BUILD_TESTS AND PINEFORGE_BUILD_SOURCE_LAYER)
    add_library(native_live_saved_run_strategy MODULE
        ${PROJECT_SOURCE_DIR}/tests/native_live_saved_run_strategy.cpp)
    target_link_libraries(native_live_saved_run_strategy PRIVATE PineForge::pineforge)
    target_compile_options(native_live_saved_run_strategy PRIVATE -fvisibility=hidden -ffp-contract=off -UNDEBUG)
    set_target_properties(native_live_saved_run_strategy PROPERTIES PREFIX "")
    set(_pf_saved_run_cases first market exits ticks order_events ratios started quiet finer weekend named_late older
        killed not_written damaged foreign listed changed forgotten requests requests_killed requests_changed warnings
        unpaid noted many_open)
    # A checker takes more memory than the limit of a run leaves.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT PINEFORGE_ENABLE_SANITIZERS
       AND NOT PINEFORGE_ENABLE_COVERAGE AND NOT PINEFORGE_LIVE_TSAN)
        list(APPEND _pf_saved_run_cases limited pipe)
    endif()
    foreach(case IN LISTS _pf_saved_run_cases)
        add_test(NAME native_live_saved_run_${case} COMMAND ${Python3_EXECUTABLE} -B
            ${PROJECT_SOURCE_DIR}/tests/test_native_live_saved_run.py
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_saved_run_strategy> ${case})
    endforeach()
    if("limited" IN_LIST _pf_saved_run_cases)
        set_tests_properties(native_live_saved_run_limited native_live_saved_run_pipe PROPERTIES
            LABELS "mem;LAB-DISKSCRATCH")
    endif()
    add_test(NAME native_live_saved_types COMMAND ${Python3_EXECUTABLE} -B
        ${PROJECT_SOURCE_DIR}/scripts/check_saved_members.py --nm ${CMAKE_NM} --library
        $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_saved_run_strategy>)
    add_executable(test_native_live_saved_run_cost
        ${PROJECT_SOURCE_DIR}/tests/test_native_live_saved_run_cost.cpp
        ${PROJECT_SOURCE_DIR}/tests/native_live_saved_run_strategy.cpp)
    target_link_libraries(test_native_live_saved_run_cost PRIVATE pineforge_live_startup)
    target_compile_options(test_native_live_saved_run_cost PRIVATE -UNDEBUG -ffp-contract=off)
    add_test(NAME test_native_live_saved_run_cost COMMAND test_native_live_saved_run_cost)
    set_tests_properties(test_native_live_saved_run_cost PROPERTIES
        LABELS "slow;serial-slice" RUN_SERIAL TRUE)
endif()
endif()

# A window that starts inside a chart bar: both batch runners with the built planner, and one plan that counts too much.
if(PINEFORGE_BUILD_BATCH_RUNNER AND PINEFORGE_BUILD_TESTS AND TARGET replay_rq_strategy)
    add_library(batch_window_planner MODULE ${PROJECT_SOURCE_DIR}/tests/batch_window_planner.cpp)
    target_link_libraries(batch_window_planner PRIVATE PineForge::pineforge)
    foreach(case cut no_warmup empty aligned overfed)
        add_test(NAME test_batch_window_${case}
            COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_window_start.py
                ${case} $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:replay_rq_strategy>
                $<TARGET_FILE:pineforge_window_plan> $<TARGET_FILE:batch_window_planner>)
    endforeach()
    add_test(NAME test_batch_result_file_window
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_result_file.py
            window $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:replay_rq_strategy>
            $<TARGET_FILE:pineforge_window_plan>)
    foreach(case day day_no_warmup week month night)
        add_test(NAME test_batch_window_calendar_${case}
            COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_window_calendar.py
                ${case} $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:replay_rq_strategy>
                $<TARGET_FILE:pineforge_window_plan>)
    endforeach()
endif()

# A CSV of bars is read one time, by the runner and by both Python programs with a strategy library.
# The system counts the bytes and the memory.
if(TARGET batch_aux_security_strategy AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_test(NAME test_batch_csv_read_once
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_csv_read.py
            once $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:batch_aux_security_strategy>)
    add_test(NAME test_library_csv_bars
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_library_csv_bars.py
            $<TARGET_FILE:batch_aux_security_strategy>)
    foreach(road run_json_library_chart run_strategy_library_chart)
        add_test(NAME test_csv_read_memory_${road}
            COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_csv_read_memory.py
                ${road} $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:batch_aux_security_strategy>)
        set_tests_properties(test_csv_read_memory_${road} PROPERTIES LABELS "mem")
    endforeach()
endif()

# A quotation mark that is never closed, in every reader of a price file.
if(TARGET batch_aux_security_strategy)
    add_test(NAME test_open_quote_batch
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_open_quote.py
            batch $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:batch_aux_security_strategy>)
endif()
if(PINEFORGE_BUILD_TESTS AND TARGET native_live_example)
    add_test(NAME test_open_quote_live
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_open_quote.py
            live $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_example>)
endif()

# The rows of a report go from the engine's file into the report as they stand, in both programs.
if(TARGET pineforge-run AND TARGET report_rows_strategy AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT PINEFORGE_LIVE_TSAN)
    # Each strategy also in a library that leaves the rows to the program.
    foreach(strategy report_rows batch_outputs)
        if(TARGET ${strategy}_strategy)
            add_library(${strategy}_left_strategy MODULE ${PROJECT_SOURCE_DIR}/tests/${strategy}_strategy.cpp)
            target_link_libraries(${strategy}_left_strategy PRIVATE PineForge::pineforge)
            target_link_options(${strategy}_left_strategy PRIVATE
                "-Wl,--whole-archive" "$<TARGET_FILE:pineforge>" "-Wl,--no-whole-archive"
                "-Wl,--version-script=${PROJECT_SOURCE_DIR}/tests/report_rows_left.exports")
            target_compile_options(${strategy}_left_strategy PRIVATE -ffp-contract=off -UNDEBUG)
        endif()
    endforeach()
    set(_pf_report_rows_libraries $<TARGET_FILE:report_rows_strategy> $<TARGET_FILE:report_rows_left_strategy>)
    if(TARGET batch_outputs_strategy)
        list(APPEND _pf_report_rows_libraries
            $<TARGET_FILE:batch_outputs_strategy> $<TARGET_FILE:batch_outputs_left_strategy>)
    endif()
    add_library(count_allocations MODULE ${PROJECT_SOURCE_DIR}/tests/count_allocations.c)
    add_test(NAME test_report_rows_once
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_report_rows_once.py
            $<TARGET_FILE:pineforge-run> $<TARGET_FILE:count_allocations> ${_pf_report_rows_libraries})
    if(TARGET batch_outputs_strategy)
        add_test(NAME test_batch_outputs_once
            COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_outputs.py
                once $<TARGET_FILE:pineforge-run> $<TARGET_FILE:batch_outputs_strategy>
                $<TARGET_FILE:batch_outputs_without_sink_strategy> $<TARGET_FILE:count_allocations>)
    endif()
    # Where a run waits for the disk, with the program's own report file and with a named one. The library that
    # counts is loaded ahead of the program, and there a sanitizer's own library has to be the first.
    if(NOT PINEFORGE_ENABLE_SANITIZERS)
        add_library(count_disk_waits MODULE ${PROJECT_SOURCE_DIR}/tests/count_disk_waits.c)
        add_test(NAME test_report_file_waits
            COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_report_file_waits.py
                $<TARGET_FILE:pineforge-run> $<TARGET_FILE:count_disk_waits> $<TARGET_FILE:report_rows_strategy>)
    endif()
endif()

# A damaged file of a report sink. The program only reads the file, as the batch runner does.
if(PINEFORGE_BUILD_BATCH_RUNNER AND PINEFORGE_BUILD_TESTS)
    add_test(NAME test_batch_scan
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_scan.py
            $<TARGET_FILE:test_batch_scan>)
endif()

# The names and comments of the trades in a file of their own (--trade-text of the batch runner).
if(PINEFORGE_BUILD_BATCH_RUNNER AND PINEFORGE_BUILD_TESTS AND PINEFORGE_BUILD_SOURCE_LAYER)
    add_library(batch_trade_text_strategy MODULE ${PROJECT_SOURCE_DIR}/tests/batch_trade_text_strategy.cpp)
    target_link_libraries(batch_trade_text_strategy PRIVATE PineForge::pineforge)
    target_compile_options(batch_trade_text_strategy PRIVATE -ffp-contract=off)
    foreach(case rows refusals)
        add_test(NAME test_batch_trade_text_${case}
            COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_trade_text.py
                ${case} $<TARGET_FILE:pineforge-run> $<TARGET_FILE:batch_trade_text_strategy>)
    endforeach()
endif()

# A closed trade in the reports of both programs. The module has the whole engine, as a live run needs it.
if(TARGET pineforge-run AND TARGET pineforge-live AND TARGET batch_price_step_strategy)
    add_test(NAME test_report_trade_fields
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_report_trade_fields.py
            $<TARGET_FILE:pineforge-run> $<TARGET_FILE:pineforge-live> $<TARGET_FILE:batch_price_step_strategy>)
endif()

# A chart of several days that comes from shorter bars, live beside its backtest. This module has the whole engine, too.
if(TARGET pineforge-run AND TARGET pineforge-live AND PINEFORGE_BUILD_TESTS AND PINEFORGE_BUILD_SOURCE_LAYER
   AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_library(native_live_several_days_strategy MODULE
        ${PROJECT_SOURCE_DIR}/tests/native_live_several_days_strategy.cpp)
    target_link_libraries(native_live_several_days_strategy PRIVATE PineForge::pineforge)
    target_link_options(native_live_several_days_strategy PRIVATE
        "-Wl,--whole-archive" "$<TARGET_FILE:pineforge>" "-Wl,--no-whole-archive")
    target_compile_options(native_live_several_days_strategy PRIVATE -ffp-contract=off)
    foreach(case bars_new_york bars_hong_kong bars_chicago bars_taipei bars_all_days
            other_charts_new_york other_charts_hong_kong other_charts_chicago other_charts_taipei other_charts_all_days
            closes_late_60 closes_late_240 closes_late_D
            days_off trading_days named_late profile_learns_days_off restart quiet_times closing_prints requests
            begins_inside early_and_late no_multiple break_inside_an_hour time_before_a_print prints_round_the_clock
            before_a_weekend weekend_date)
        add_test(NAME native_live_several_days_${case}
            COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_native_live_several_days.py
                ${case} $<TARGET_FILE:pineforge-run> $<TARGET_FILE:pineforge-live>
                $<TARGET_FILE:native_live_several_days_strategy>)
    endforeach()
endif()
