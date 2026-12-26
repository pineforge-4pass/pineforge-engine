if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_joined_bars_at_their_ends_say_so)
    pineforge_add_unit_test(test_joined_bars_at_their_ends_say_so)
endif()
