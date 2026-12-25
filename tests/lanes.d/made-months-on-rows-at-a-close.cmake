if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_made_months_on_rows_at_a_close)
    pineforge_add_unit_test(test_made_months_on_rows_at_a_close)
endif()
