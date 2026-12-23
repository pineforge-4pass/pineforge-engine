if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_currency_rates_by_pair)
    pineforge_add_unit_test(test_currency_rates_by_pair)
endif()
# The programs that read the list of pairs. Python loads the module, so it is not instrumented.
if(PINEFORGE_BUILD_SOURCE_LAYER AND UNIX AND NOT PINEFORGE_ENABLE_SANITIZERS
   AND NOT PINEFORGE_ENABLE_COVERAGE AND NOT PINEFORGE_LIVE_TSAN)
    if(PINEFORGE_BUILD_BATCH_RUNNER)
        add_test(NAME test_currency_rates_programs_history
            COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_currency_rates_programs.py history
                $<TARGET_FILE:pineforge-run> $<TARGET_FILE:currency_rates_strategy>)
    endif()
    if(PINEFORGE_BUILD_LIVE_RUNNER)
        add_test(NAME test_currency_rates_programs_live
            COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_currency_rates_programs.py live
                $<TARGET_FILE:pineforge-live> $<TARGET_FILE:currency_rates_strategy>)
    endif()
endif()
