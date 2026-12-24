if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_source_trail_pause_hash)
    pineforge_add_unit_test(test_source_trail_pause_hash)
endif()
