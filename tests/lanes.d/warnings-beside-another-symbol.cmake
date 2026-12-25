if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_warnings_beside_another_symbol)
    pineforge_add_unit_test(test_warnings_beside_another_symbol)
endif()
