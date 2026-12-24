if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_outer_bar_without_its_last_row)
    pineforge_add_unit_test(test_outer_bar_without_its_last_row)
endif()
