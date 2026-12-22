if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_risk_limits_one_look)
    pineforge_add_unit_test(test_risk_limits_one_look)
endif()
