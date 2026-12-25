if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_monday_night_on_a_sunday)
    pineforge_add_unit_test(test_monday_night_on_a_sunday)
endif()
