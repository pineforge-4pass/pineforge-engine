if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_cut_bar_fill_notice)
    pineforge_add_unit_test(test_cut_bar_fill_notice)
endif()
