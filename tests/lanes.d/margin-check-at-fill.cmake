if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_margin_check_at_fill)
    pineforge_add_unit_test(test_margin_check_at_fill)
endif()
