if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_share_of_a_lot)
    pineforge_add_unit_test(test_share_of_a_lot)
endif()
