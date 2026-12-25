if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_months_together_on_a_monthly_file)
    pineforge_add_unit_test(test_months_together_on_a_monthly_file)
endif()
