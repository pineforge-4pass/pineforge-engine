if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_one_input_bucket_after_pending)
    pineforge_add_unit_test(test_one_input_bucket_after_pending)
endif()
