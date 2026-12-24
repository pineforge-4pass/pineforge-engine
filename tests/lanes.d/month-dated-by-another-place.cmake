if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_month_dated_by_another_place)
    pineforge_add_unit_test(test_month_dated_by_another_place)
endif()
