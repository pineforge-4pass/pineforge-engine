if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_days_at_a_close_in_several_days)
    pineforge_add_unit_test(test_days_at_a_close_in_several_days)
endif()
