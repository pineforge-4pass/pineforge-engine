if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_history_ticks_beside_own_hours)
    pineforge_add_unit_test(test_history_ticks_beside_own_hours)
endif()
