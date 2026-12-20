if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_retired_rows_released_in_cycle)
    pineforge_add_unit_test(test_retired_rows_released_in_cycle)
endif()
