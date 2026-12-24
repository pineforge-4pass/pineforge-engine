if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_other_symbol_stamped_early)
    pineforge_add_unit_test(test_other_symbol_stamped_early)
endif()
