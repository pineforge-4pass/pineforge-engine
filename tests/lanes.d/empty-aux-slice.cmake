if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_empty_aux_slice)
    pineforge_add_unit_test(test_empty_aux_slice)
endif()
