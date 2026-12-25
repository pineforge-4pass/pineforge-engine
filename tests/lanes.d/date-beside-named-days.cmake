if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_date_beside_named_days)
    pineforge_add_unit_test(test_date_beside_named_days)
endif()
