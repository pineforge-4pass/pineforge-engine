if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_listed_saturday_ahead_of_own_hours)
    pineforge_add_unit_test(test_listed_saturday_ahead_of_own_hours)
endif()
