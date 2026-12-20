if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_strategy_gross_loss)
    pineforge_add_unit_test(test_strategy_gross_loss)
endif()
