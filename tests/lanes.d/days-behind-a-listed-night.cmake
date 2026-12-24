if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_days_behind_a_listed_night)
    pineforge_add_unit_test(test_days_behind_a_listed_night)
endif()
