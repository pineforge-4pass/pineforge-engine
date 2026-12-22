if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_native_applied_at_halt)
    pineforge_add_unit_test(test_native_applied_at_halt)
endif()
