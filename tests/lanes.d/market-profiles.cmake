# The programs that read a symbol's facts, from a file and from a market profile. Python loads the module, so it is not
# instrumented.
if(PINEFORGE_BUILD_SOURCE_LAYER AND PINEFORGE_BUILD_BATCH_RUNNER AND PINEFORGE_BUILD_LIVE_RUNNER AND UNIX
   AND NOT PINEFORGE_ENABLE_SANITIZERS AND NOT PINEFORGE_ENABLE_COVERAGE AND NOT PINEFORGE_LIVE_TSAN)
    add_test(NAME test_market_profiles_history
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_market_profiles.py history
            $<TARGET_FILE:pineforge-run> $<TARGET_FILE:pineforge-live> $<TARGET_FILE:symbol_facts_strategy>)
    add_test(NAME test_market_profiles_live
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_market_profiles.py live
            $<TARGET_FILE:pineforge-run> $<TARGET_FILE:pineforge-live> $<TARGET_FILE:symbol_facts_strategy>)
    add_test(NAME test_market_profiles_names
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_market_profiles.py names
            $<TARGET_FILE:pineforge-run> $<TARGET_FILE:pineforge-live> $<TARGET_FILE:symbol_facts_strategy>)
    add_test(NAME test_symbol_facts_every_reader_same
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_symbol_facts_every_reader.py same
            $<TARGET_FILE:pineforge-run> $<TARGET_FILE:pineforge-live> $<TARGET_FILE:symbol_facts_strategy>)
    add_test(NAME test_symbol_facts_every_reader_refused
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_symbol_facts_every_reader.py refused
            $<TARGET_FILE:pineforge-run> $<TARGET_FILE:pineforge-live> $<TARGET_FILE:symbol_facts_strategy>)
endif()
