# One text of hours means the same hours on a day of clock change, whoever gives it.
if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_same_hours_over_clock_change)
    pineforge_add_unit_test(test_same_hours_over_clock_change)
endif()
