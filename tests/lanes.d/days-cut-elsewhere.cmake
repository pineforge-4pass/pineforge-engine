if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_days_cut_elsewhere)
    pineforge_add_unit_test(test_days_cut_elsewhere)
endif()
