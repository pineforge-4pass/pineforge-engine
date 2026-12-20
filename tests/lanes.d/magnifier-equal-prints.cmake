if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_magnifier_equal_prints)
    pineforge_add_unit_test(test_magnifier_equal_prints)
endif()
