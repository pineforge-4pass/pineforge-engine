if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_official_days_beside_own_months)
    pineforge_add_unit_test(test_official_days_beside_own_months)
endif()
