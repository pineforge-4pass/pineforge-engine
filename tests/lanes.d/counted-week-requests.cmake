if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_counted_week_requests)
    pineforge_add_unit_test(test_counted_week_requests)
endif()
