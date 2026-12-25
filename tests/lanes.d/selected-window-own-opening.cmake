if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_selected_window_own_opening)
    pineforge_add_unit_test(test_selected_window_own_opening)
endif()
