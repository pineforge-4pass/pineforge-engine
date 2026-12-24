if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_str_match_patterns)
    pineforge_add_unit_test(test_str_match_patterns)
endif()
