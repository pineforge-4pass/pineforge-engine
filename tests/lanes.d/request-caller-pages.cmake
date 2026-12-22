if(PINEFORGE_BUILD_SOURCE_LAYER AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    list(APPEND TEST_SOURCES test_request_caller_pages)
    pineforge_add_unit_test(test_request_caller_pages)
endif()
