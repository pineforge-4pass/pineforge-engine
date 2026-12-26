if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_ready_weeks_behind_a_traded_friday_off)
    pineforge_add_unit_test(test_ready_weeks_behind_a_traded_friday_off)
endif()
