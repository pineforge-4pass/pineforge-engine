if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_settled_bracket_archive_bound)
    pineforge_add_unit_test(test_settled_bracket_archive_bound)
endif()
