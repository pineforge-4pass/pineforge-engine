if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_made_week_is_over_once)
    pineforge_add_unit_test(test_made_week_is_over_once)
endif()
