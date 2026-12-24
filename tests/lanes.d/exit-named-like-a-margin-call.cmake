if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_exit_named_like_a_margin_call)
    pineforge_add_unit_test(test_exit_named_like_a_margin_call)
endif()
