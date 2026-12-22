if(PINEFORGE_BUILD_SOURCE_LAYER AND UNIX)
    list(APPEND TEST_SOURCES test_listed_trading_periods)
    pineforge_add_unit_test(test_listed_trading_periods)
endif()
