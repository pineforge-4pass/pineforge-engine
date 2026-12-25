if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_day_without_its_last_rows)
    pineforge_add_unit_test(test_day_without_its_last_rows)
endif()
