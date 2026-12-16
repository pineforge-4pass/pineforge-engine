if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_cabi_pending_call_marks)
    pineforge_add_unit_test(test_cabi_pending_call_marks)
endif()
