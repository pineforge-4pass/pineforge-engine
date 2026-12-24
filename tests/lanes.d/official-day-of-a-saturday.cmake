if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_official_day_of_a_saturday)
    pineforge_add_unit_test(test_official_day_of_a_saturday)
endif()
