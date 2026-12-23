if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_removed_settings)
    pineforge_add_unit_test(test_removed_settings)
endif()
