if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_week_on_file_opens_with_a_night)
    pineforge_add_unit_test(test_week_on_file_opens_with_a_night)
endif()
