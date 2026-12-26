if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_day_asked_once)
    pineforge_add_unit_test(test_live_day_asked_once)
endif()
