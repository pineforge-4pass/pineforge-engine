if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_pooc_last_bar_immediate_close)
    pineforge_add_unit_test(test_pooc_last_bar_immediate_close)
endif()
