if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_listed_day_takes_its_first_row)
    pineforge_add_unit_test(test_listed_day_takes_its_first_row)
endif()
