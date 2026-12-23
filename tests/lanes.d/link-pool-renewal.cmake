if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_link_pool_renewal)
    pineforge_add_unit_test(test_link_pool_renewal NO_DEFAULT_ROW ROWS
        test_link_pool_renewal_sizes sizes
        test_link_pool_renewal_same same
        test_link_pool_renewal_copies copies)
endif()
