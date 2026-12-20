if(PINEFORGE_BUILD_SOURCE_LAYER AND UNIX)
    list(APPEND TEST_SOURCES test_auxiliary_feed_window)
    pineforge_add_unit_test(test_auxiliary_feed_window)
endif()
