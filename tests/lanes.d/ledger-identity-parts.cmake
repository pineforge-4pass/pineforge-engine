# What a live run's ledger says of its own identity. Python loads the module, so it is not instrumented.
if(PINEFORGE_BUILD_SOURCE_LAYER AND PINEFORGE_BUILD_LIVE_RUNNER AND CMAKE_SYSTEM_NAME STREQUAL "Linux"
   AND NOT PINEFORGE_ENABLE_SANITIZERS AND NOT PINEFORGE_ENABLE_COVERAGE AND NOT PINEFORGE_LIVE_TSAN)
    add_test(NAME test_ledger_identity_parts
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_ledger_identity_parts.py
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:currency_rates_strategy>)
endif()
