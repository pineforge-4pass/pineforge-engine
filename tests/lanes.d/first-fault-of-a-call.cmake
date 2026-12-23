if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_first_fault_of_a_call)
    pineforge_add_unit_test(test_first_fault_of_a_call)
endif()
