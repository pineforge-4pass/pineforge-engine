if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_week_on_file_ends_with_a_traded_day_off)
    pineforge_add_unit_test(test_week_on_file_ends_with_a_traded_day_off)
endif()
