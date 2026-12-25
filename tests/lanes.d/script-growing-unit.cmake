if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_script_growing_unit)
    pineforge_add_unit_test(test_script_growing_unit)
endif()
