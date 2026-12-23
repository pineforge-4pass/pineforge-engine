if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_like_history)
    pineforge_add_unit_test(test_live_like_history)
endif()
