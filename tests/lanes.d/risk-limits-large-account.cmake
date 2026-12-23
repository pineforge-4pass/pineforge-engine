if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_risk_limits_large_account)
    pineforge_add_unit_test(test_risk_limits_large_account)
endif()
