if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_old_settlement_moves)
    pineforge_add_unit_test(test_old_settlement_moves)
endif()
