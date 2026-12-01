if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_samebar_reentry_after_close)
    pineforge_add_unit_test(test_samebar_reentry_after_close)
endif()
