if(PINEFORGE_BUILD_SOURCE_LAYER AND UNIX)
    list(APPEND TEST_SOURCES test_close_exit_id_readers)
    pineforge_add_unit_test(test_close_exit_id_readers)
endif()
