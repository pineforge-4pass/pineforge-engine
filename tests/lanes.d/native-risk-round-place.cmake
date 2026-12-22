if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_native_risk_round_place)
    pineforge_add_unit_test(test_native_risk_round_place)
endif()
