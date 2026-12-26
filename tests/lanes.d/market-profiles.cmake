# The programs that read a symbol's facts, from a file and from a market profile. Python loads the module, so it is not
# instrumented.
if(PINEFORGE_BUILD_SOURCE_LAYER AND PINEFORGE_BUILD_BATCH_RUNNER AND PINEFORGE_BUILD_LIVE_RUNNER AND UNIX
   AND NOT PINEFORGE_ENABLE_SANITIZERS AND NOT PINEFORGE_ENABLE_COVERAGE AND NOT PINEFORGE_LIVE_TSAN)
    add_test(NAME test_market_profiles_history
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_market_profiles.py history
            $<TARGET_FILE:pineforge-run> $<TARGET_FILE:pineforge-live> $<TARGET_FILE:symbol_facts_strategy>)
    add_test(NAME test_market_profiles_together
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_market_profiles.py together
            $<TARGET_FILE:pineforge-run> $<TARGET_FILE:pineforge-live> $<TARGET_FILE:symbol_facts_strategy>)
    add_test(NAME test_market_profiles_dates
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_market_profiles.py dates
            $<TARGET_FILE:pineforge-run> $<TARGET_FILE:pineforge-live> $<TARGET_FILE:symbol_facts_strategy>)
    add_test(NAME test_market_profiles_live
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_market_profiles.py live
            $<TARGET_FILE:pineforge-run> $<TARGET_FILE:pineforge-live> $<TARGET_FILE:symbol_facts_strategy>)
    add_test(NAME test_market_profiles_ledger
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_market_profiles.py ledger
            $<TARGET_FILE:pineforge-run> $<TARGET_FILE:pineforge-live> $<TARGET_FILE:symbol_facts_strategy>)
    add_test(NAME test_market_profiles_closing
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_market_profiles.py closing
            $<TARGET_FILE:pineforge-run> $<TARGET_FILE:pineforge-live> $<TARGET_FILE:symbol_facts_strategy>)
    add_test(NAME test_market_profiles_names
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_market_profiles.py names
            $<TARGET_FILE:pineforge-run> $<TARGET_FILE:pineforge-live> $<TARGET_FILE:symbol_facts_strategy>)
    add_test(NAME test_market_profiles_shipped
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_market_profiles.py shipped
            $<TARGET_FILE:pineforge-run> $<TARGET_FILE:pineforge-live> $<TARGET_FILE:symbol_facts_strategy>)
    add_test(NAME test_market_profiles_sisters
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_market_profiles.py sisters
            $<TARGET_FILE:pineforge-run> $<TARGET_FILE:pineforge-live> $<TARGET_FILE:symbol_facts_strategy>)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux") # the programs count their memory there alone
        add_test(NAME test_market_profiles_plan
            COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_market_profiles.py plan
                $<TARGET_FILE:pineforge-run> $<TARGET_FILE:pineforge-live> $<TARGET_FILE:symbol_facts_strategy>)
    endif()
    add_test(NAME test_symbol_facts_every_reader_same
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_symbol_facts_every_reader.py same
            $<TARGET_FILE:pineforge-run> $<TARGET_FILE:pineforge-live> $<TARGET_FILE:symbol_facts_strategy>)
    add_test(NAME test_symbol_facts_every_reader_refused
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_symbol_facts_every_reader.py refused
            $<TARGET_FILE:pineforge-run> $<TARGET_FILE:pineforge-live> $<TARGET_FILE:symbol_facts_strategy>)
endif()
