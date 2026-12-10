if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_same_bar_exit_stop_reversal_binding)
    pineforge_add_unit_test(test_same_bar_exit_stop_reversal_binding)
endif()
