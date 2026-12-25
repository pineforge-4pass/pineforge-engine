if(PINEFORGE_BUILD_SOURCE_LAYER AND UNIX)
    list(APPEND TEST_SOURCES test_streamed_run_pages)
    pineforge_add_unit_test(test_streamed_run_pages)
endif()
