if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_days_without_closes_end_with_their_hours)
    pineforge_add_unit_test(test_days_without_closes_end_with_their_hours)
endif()
