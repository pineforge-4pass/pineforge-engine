if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_several_days_over_an_evening_alone)
    pineforge_add_unit_test(test_several_days_over_an_evening_alone)
endif()
