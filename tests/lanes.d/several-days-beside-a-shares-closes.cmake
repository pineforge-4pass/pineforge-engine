if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_several_days_beside_a_shares_closes)
    pineforge_add_unit_test(test_several_days_beside_a_shares_closes)
endif()
