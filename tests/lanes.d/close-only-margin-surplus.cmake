if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_close_only_margin_surplus)
    pineforge_add_unit_test(test_close_only_margin_surplus)
endif()
