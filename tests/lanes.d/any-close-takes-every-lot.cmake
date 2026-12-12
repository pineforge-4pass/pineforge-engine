if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_any_close_takes_every_lot)
    pineforge_add_unit_test(test_any_close_takes_every_lot)
endif()
