if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_weeks_beside_joined_holidays)
    pineforge_add_unit_test(test_weeks_beside_joined_holidays)
endif()
