if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_used_bars_digest)
    pineforge_add_unit_test(test_used_bars_digest)
endif()
