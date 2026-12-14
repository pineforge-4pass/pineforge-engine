if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_erased_source_ids)
    pineforge_add_unit_test(test_erased_source_ids)
endif()
