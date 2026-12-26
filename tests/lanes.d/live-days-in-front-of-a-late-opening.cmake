if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_days_in_front_of_a_late_opening)
    pineforge_add_unit_test(test_live_days_in_front_of_a_late_opening)
endif()
