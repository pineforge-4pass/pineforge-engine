if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_symbol_text)
    pineforge_add_unit_test(test_symbol_text)
endif()
