if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_reversing_entry_bracket)
    pineforge_add_unit_test(test_reversing_entry_bracket)
endif()
