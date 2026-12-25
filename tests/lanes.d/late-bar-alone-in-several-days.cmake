if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_late_bar_alone_in_several_days)
    pineforge_add_unit_test(test_late_bar_alone_in_several_days)
endif()
