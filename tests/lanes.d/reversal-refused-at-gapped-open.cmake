if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_reversal_refused_at_gapped_open)
    pineforge_add_unit_test(test_reversal_refused_at_gapped_open)
endif()
