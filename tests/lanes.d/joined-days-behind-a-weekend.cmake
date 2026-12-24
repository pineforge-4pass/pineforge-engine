if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_joined_days_behind_a_weekend)
    pineforge_add_unit_test(test_joined_days_behind_a_weekend)
endif()
