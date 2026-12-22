if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_risk_day_over_weekend)
    pineforge_add_unit_test(test_risk_day_over_weekend)
endif()
