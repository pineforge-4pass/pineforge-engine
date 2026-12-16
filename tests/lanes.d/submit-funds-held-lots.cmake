if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_submit_funds_held_lots)
    pineforge_add_unit_test(test_submit_funds_held_lots)
endif()
