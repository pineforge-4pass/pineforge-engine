if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_listed_day_off_values)
    pineforge_add_unit_test(test_listed_day_off_values)
endif()
