if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_any_close_made_again)
    pineforge_add_unit_test(test_any_close_made_again)
endif()
