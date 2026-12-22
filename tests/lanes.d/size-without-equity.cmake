if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_size_without_equity)
    pineforge_add_unit_test(test_size_without_equity)
endif()
