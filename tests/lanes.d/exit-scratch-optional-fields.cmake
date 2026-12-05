if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_exit_scratch_optional_fields)
    pineforge_add_unit_test(test_exit_scratch_optional_fields)
endif()
