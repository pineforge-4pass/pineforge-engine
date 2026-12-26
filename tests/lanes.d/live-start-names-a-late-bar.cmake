if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_start_names_a_late_bar)
    pineforge_add_unit_test(test_live_start_names_a_late_bar)
endif()
