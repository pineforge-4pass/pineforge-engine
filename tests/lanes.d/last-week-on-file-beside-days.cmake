if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_last_week_on_file_beside_days)
    pineforge_add_unit_test(test_last_week_on_file_beside_days)
endif()
