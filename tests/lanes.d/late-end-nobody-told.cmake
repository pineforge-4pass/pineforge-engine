if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_late_end_nobody_told)
    pineforge_add_unit_test(test_late_end_nobody_told)
endif()
