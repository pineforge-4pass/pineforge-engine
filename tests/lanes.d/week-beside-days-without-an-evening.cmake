if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_week_beside_days_without_an_evening)
    pineforge_add_unit_test(test_week_beside_days_without_an_evening)
endif()
