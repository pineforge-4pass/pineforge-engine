if(PINEFORGE_BUILD_SOURCE_LAYER AND UNIX)
    list(APPEND TEST_SOURCES test_total_memory_setting)
    pineforge_add_unit_test(test_total_memory_setting)
endif()
