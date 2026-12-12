if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_magnifier_equal_print_merge)
    pineforge_add_unit_test(test_magnifier_equal_print_merge)
endif()
