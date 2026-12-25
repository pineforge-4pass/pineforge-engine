if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_memtext)
    pineforge_add_unit_test(test_memtext ROWS test_memtext_plain --plain)
endif()
