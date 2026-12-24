if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_weeks_beside_hours_with_nights)
    pineforge_add_unit_test(test_weeks_beside_hours_with_nights)
endif()
