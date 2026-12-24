if(PINEFORGE_BUILD_SOURCE_LAYER AND UNIX)
    list(APPEND TEST_SOURCES test_run_first_pages)
    pineforge_add_unit_test(test_run_first_pages)
endif()
