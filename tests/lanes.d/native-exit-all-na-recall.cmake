if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_native_exit_all_na_recall)
    pineforge_add_unit_test(test_native_exit_all_na_recall)
endif()
