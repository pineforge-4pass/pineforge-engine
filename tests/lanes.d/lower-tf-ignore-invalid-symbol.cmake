if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_lower_tf_ignore_invalid_symbol)
    pineforge_add_unit_test(test_lower_tf_ignore_invalid_symbol)
endif()
