if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_month_behind_an_unlisted_stamp)
    pineforge_add_unit_test(test_month_behind_an_unlisted_stamp)
endif()
