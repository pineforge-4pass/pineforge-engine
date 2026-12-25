if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_day_behind_a_dated_saturday)
    pineforge_add_unit_test(test_day_behind_a_dated_saturday)
endif()
