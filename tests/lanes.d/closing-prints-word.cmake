# What a live run asks about closing prints before it starts. Python loads the module, so it is not instrumented.
if(PINEFORGE_BUILD_SOURCE_LAYER AND PINEFORGE_BUILD_LIVE_RUNNER AND CMAKE_SYSTEM_NAME STREQUAL "Linux"
   AND NOT PINEFORGE_ENABLE_SANITIZERS AND NOT PINEFORGE_ENABLE_COVERAGE AND NOT PINEFORGE_LIVE_TSAN)
    add_test(NAME test_closing_prints_word
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_closing_prints_word.py
            $<TARGET_FILE:pineforge-live> $<TARGET_FILE:currency_rates_strategy>)
endif()
