# A strategy.entry reversal and its sign image leave the same book. The row
# holds the exits a reversal ends to one book in both directions.
if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_reversal_purge_direction)
    pineforge_add_unit_test(test_reversal_purge_direction)
endif()
