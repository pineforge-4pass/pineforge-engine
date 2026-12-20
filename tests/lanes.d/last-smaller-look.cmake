if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_last_smaller_look)
    pineforge_add_unit_test(test_last_smaller_look)
endif()
