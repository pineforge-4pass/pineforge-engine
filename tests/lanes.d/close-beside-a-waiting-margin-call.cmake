if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_close_beside_a_waiting_margin_call)
    pineforge_add_unit_test(test_close_beside_a_waiting_margin_call)
endif()
