if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_no_later_price_beside_other_stamps)
    pineforge_add_unit_test(test_no_later_price_beside_other_stamps)
endif()
