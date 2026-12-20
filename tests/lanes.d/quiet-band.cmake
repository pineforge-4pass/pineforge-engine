if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_quiet_band)
    pineforge_add_unit_test(test_quiet_band)
endif()
