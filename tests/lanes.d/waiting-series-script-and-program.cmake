if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_waiting_series_script_and_program)
    pineforge_add_unit_test(test_waiting_series_script_and_program)
endif()
