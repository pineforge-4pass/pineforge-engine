if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_newest_monday_on_file)
    pineforge_add_unit_test(test_newest_monday_on_file)
endif()
