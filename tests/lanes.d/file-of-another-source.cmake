if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_file_of_another_source)
    pineforge_add_unit_test(test_file_of_another_source)
endif()
