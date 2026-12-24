if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_volume_on_history_ticks)
    pineforge_add_unit_test(test_volume_on_history_ticks)
endif()
