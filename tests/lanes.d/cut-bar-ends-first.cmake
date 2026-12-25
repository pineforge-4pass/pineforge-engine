if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_cut_bar_ends_first)
    pineforge_add_unit_test(test_cut_bar_ends_first)
endif()
