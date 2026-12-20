if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_native_removed_margin_ids)
    pineforge_add_unit_test(test_native_removed_margin_ids)
endif()
