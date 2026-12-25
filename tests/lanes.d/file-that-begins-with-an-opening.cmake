if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_file_that_begins_with_an_opening)
    pineforge_add_unit_test(test_file_that_begins_with_an_opening)
endif()
