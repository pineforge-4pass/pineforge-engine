if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_monday_of_several_days)
    pineforge_add_unit_test(test_live_monday_of_several_days)
endif()
