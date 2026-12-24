if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_several_days_count_a_saturday)
    pineforge_add_unit_test(test_several_days_count_a_saturday)
endif()
