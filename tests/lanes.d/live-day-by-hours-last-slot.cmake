if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_day_by_hours_last_slot)
    pineforge_add_unit_test(test_live_day_by_hours_last_slot)
endif()
