if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_day_opens_with_its_own_stamp)
    pineforge_add_unit_test(test_live_day_opens_with_its_own_stamp)
endif()
