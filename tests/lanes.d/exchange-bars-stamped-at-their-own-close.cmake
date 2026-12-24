if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_exchange_bars_stamped_at_their_own_close)
    pineforge_add_unit_test(test_exchange_bars_stamped_at_their_own_close)
endif()
