if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_exits_asleep_at_limit_close)
    pineforge_add_unit_test(test_exits_asleep_at_limit_close)
endif()
