if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_request_ends_on_a_traded_day_off)
    pineforge_add_unit_test(test_request_ends_on_a_traded_day_off)
endif()
