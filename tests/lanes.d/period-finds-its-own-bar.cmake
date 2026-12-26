if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_period_finds_its_own_bar_on_file)
    pineforge_add_unit_test(test_period_finds_its_own_bar_on_file)
endif()
