if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_unused_account_rate)
    pineforge_add_unit_test(test_unused_account_rate)
endif()
