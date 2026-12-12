if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_any_close_ends_with_its_lots)
    pineforge_add_unit_test(test_any_close_ends_with_its_lots)
endif()
