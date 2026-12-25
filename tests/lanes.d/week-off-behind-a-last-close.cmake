if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_week_off_behind_a_last_close)
    pineforge_add_unit_test(test_week_off_behind_a_last_close)
endif()
