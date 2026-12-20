if(PINEFORGE_BUILD_SOURCE_LAYER AND UNIX)
    list(APPEND TEST_SOURCES test_position_tail_seal_cutoff)
    pineforge_add_unit_test(test_position_tail_seal_cutoff)
endif()
