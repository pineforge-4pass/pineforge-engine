if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_week_goes_on_into_a_saturday)
    pineforge_add_unit_test(test_live_week_goes_on_into_a_saturday)
endif()
