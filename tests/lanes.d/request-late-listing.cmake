if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_request_late_listing)
    pineforge_add_unit_test(test_request_late_listing)
endif()
