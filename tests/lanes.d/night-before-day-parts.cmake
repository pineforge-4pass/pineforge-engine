# A night counts for the next day part, however many parts a day has.
if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_night_before_day_parts)
    pineforge_add_unit_test(test_night_before_day_parts)
endif()
