if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_listed_days_cut_on_file)
    pineforge_add_unit_test(test_listed_days_cut_on_file)
endif()
