if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_last_week_goes_on_behind_the_data)
    pineforge_add_unit_test(test_last_week_goes_on_behind_the_data)
endif()
