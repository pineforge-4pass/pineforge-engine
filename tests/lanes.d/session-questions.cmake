list(APPEND TEST_SOURCES test_kept_session_answers)
pineforge_add_unit_test(test_kept_session_answers)

# The work counters are part of the debug library.
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    list(APPEND TEST_SOURCES test_session_question_lookups)
    pineforge_add_unit_test(test_session_question_lookups)
endif()
