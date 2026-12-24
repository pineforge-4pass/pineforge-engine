if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_several_days_on_file_beside_weeks)
    pineforge_add_unit_test(test_several_days_on_file_beside_weeks)
endif()
