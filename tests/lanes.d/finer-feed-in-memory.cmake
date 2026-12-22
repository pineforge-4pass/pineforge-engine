# It reads the system's own count of the bytes that a process moves.
if(PINEFORGE_BUILD_SOURCE_LAYER AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    list(APPEND TEST_SOURCES test_finer_feed_in_memory)
    pineforge_add_unit_test(test_finer_feed_in_memory)
endif()
