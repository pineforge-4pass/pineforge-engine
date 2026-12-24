if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_saturday_ends_the_data)
    pineforge_add_unit_test(test_saturday_ends_the_data)
endif()
