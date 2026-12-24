if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_official_stamps_beside_daily_rows)
    pineforge_add_unit_test(test_official_stamps_beside_daily_rows)
endif()
