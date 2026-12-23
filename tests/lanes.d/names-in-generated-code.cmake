if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_names_in_generated_code)
    pineforge_add_unit_test(test_names_in_generated_code)
endif()
