if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_drawdown_when_units_end)
    pineforge_add_unit_test(test_drawdown_when_units_end)
endif()
