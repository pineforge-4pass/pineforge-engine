if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_opening_without_work)
    pineforge_add_unit_test(test_opening_without_work)
endif()
