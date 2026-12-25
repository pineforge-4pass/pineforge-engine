if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_saturday_behind_a_traded_day_off)
    pineforge_add_unit_test(test_saturday_behind_a_traded_day_off)
endif()
