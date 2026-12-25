if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_joined_holiday_from_another_source)
    pineforge_add_unit_test(test_joined_holiday_from_another_source)
endif()
