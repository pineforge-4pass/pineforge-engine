if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_calendar_answers_agree)
    # A row for each kind of trading hours, and for each other way in which it is asked.
    pineforge_add_unit_test(test_calendar_answers_agree NO_DEFAULT_ROW ROWS
        test_calendar_answers_agree_one one/rows
        test_calendar_answers_agree_clock clock/rows
        test_calendar_answers_agree_joined joined/rows
        test_calendar_answers_agree_night night/rows
        test_calendar_answers_agree_weekday_nights weekday_nights/rows
        test_calendar_answers_agree_behind behind/rows
        test_calendar_answers_agree_pause pause/rows
        test_calendar_answers_agree_half half/rows
        test_calendar_answers_agree_friday friday/rows
        test_calendar_answers_agree_ahead ahead/rows
        test_calendar_answers_agree_evening evening/rows
        test_calendar_answers_agree_round round/rows
        test_calendar_answers_agree_entries entries/rows
        test_calendar_answers_agree_late_sunday late_sunday/rows
        test_calendar_answers_agree_own_night own_night/rows
        test_calendar_answers_agree_changed changed/rows
        test_calendar_answers_agree_moved moved/rows
        test_calendar_answers_agree_morning morning/rows
        test_calendar_answers_agree_broken_night broken_night/rows
        test_calendar_answers_agree_two_evenings two_evenings/rows
        test_calendar_answers_agree_united united/rows
        test_calendar_answers_agree_united_live united/live
        test_calendar_answers_agree_united_behind united_behind/rows
        test_calendar_answers_agree_united_behind_live united_behind/live
        test_calendar_answers_agree_evening_behind evening_behind/rows
        test_calendar_answers_agree_unnamed unnamed/rows
        test_calendar_answers_agree_unnamed_entries unnamed_entries/rows
        test_calendar_answers_agree_one_on_file one/on_file
        test_calendar_answers_agree_clock_on_file clock/on_file
        test_calendar_answers_agree_joined_on_file joined/on_file
        test_calendar_answers_agree_night_on_file night/on_file
        test_calendar_answers_agree_weekday_nights_on_file weekday_nights/on_file
        test_calendar_answers_agree_behind_on_file behind/on_file
        test_calendar_answers_agree_ahead_on_file ahead/on_file
        test_calendar_answers_agree_evening_on_file evening/on_file
        test_calendar_answers_agree_moved_on_file moved/on_file
        test_calendar_answers_agree_one_days_beside one/days_beside
        test_calendar_answers_agree_one_all_beside one/all_beside
        test_calendar_answers_agree_one_live one/live
        test_calendar_answers_agree_night_days_beside night/days_beside
        test_calendar_answers_agree_night_all_beside night/all_beside
        test_calendar_answers_agree_night_live night/live
        test_calendar_answers_agree_weekday_nights_days_beside weekday_nights/days_beside
        test_calendar_answers_agree_weekday_nights_all_beside weekday_nights/all_beside
        test_calendar_answers_agree_weekday_nights_live weekday_nights/live
        test_calendar_answers_agree_behind_days_beside behind/days_beside
        test_calendar_answers_agree_behind_all_beside behind/all_beside
        test_calendar_answers_agree_behind_live behind/live
        test_calendar_answers_agree_ahead_days_beside ahead/days_beside
        test_calendar_answers_agree_ahead_all_beside ahead/all_beside
        test_calendar_answers_agree_ahead_live ahead/live
        test_calendar_answers_agree_evening_days_beside evening/days_beside
        test_calendar_answers_agree_evening_all_beside evening/all_beside
        test_calendar_answers_agree_evening_live evening/live
        test_calendar_answers_agree_moved_days_beside moved/days_beside
        test_calendar_answers_agree_moved_all_beside moved/all_beside
        test_calendar_answers_agree_moved_live moved/live
        test_calendar_answers_agree_round_live round/live
        test_calendar_answers_agree_entries_live entries/live
        test_calendar_answers_agree_late_sunday_live late_sunday/live
        test_calendar_answers_agree_one_told_by_file one/told_by_file
        test_calendar_answers_agree_joined_told_by_file joined/told_by_file
        test_calendar_answers_agree_night_told_by_file night/told_by_file
        test_calendar_answers_agree_weekday_nights_told_by_file weekday_nights/told_by_file
        test_calendar_answers_agree_joined_other_symbol joined/other_symbol
        test_calendar_answers_agree_night_other_symbol night/other_symbol
        test_calendar_answers_agree_weekday_nights_other_symbol weekday_nights/other_symbol
        test_calendar_answers_agree_noon_prints noon/prints
        test_calendar_answers_agree_united_noon_prints united_noon/prints
        test_calendar_answers_agree_sunday_night_prints sunday_night/prints
        test_calendar_answers_agree_own_hours_text own_hours/text
        test_calendar_answers_agree_own_hours_by_night_text own_hours_by_night/text)
    # These take more than half a minute in a Debug build, so Debug and sanitizers leave them to Release.
    set_tests_properties(
        test_calendar_answers_agree_ahead
        test_calendar_answers_agree_ahead_on_file
        test_calendar_answers_agree_ahead_days_beside
        test_calendar_answers_agree_ahead_all_beside
        test_calendar_answers_agree_ahead_live
        test_calendar_answers_agree_behind
        test_calendar_answers_agree_behind_on_file
        test_calendar_answers_agree_behind_days_beside
        test_calendar_answers_agree_behind_all_beside
        test_calendar_answers_agree_behind_live
        test_calendar_answers_agree_evening
        test_calendar_answers_agree_evening_on_file
        test_calendar_answers_agree_evening_days_beside
        test_calendar_answers_agree_evening_all_beside
        test_calendar_answers_agree_evening_live
        test_calendar_answers_agree_moved
        test_calendar_answers_agree_moved_on_file
        test_calendar_answers_agree_moved_days_beside
        test_calendar_answers_agree_moved_all_beside
        test_calendar_answers_agree_moved_live
        test_calendar_answers_agree_night
        test_calendar_answers_agree_night_on_file
        test_calendar_answers_agree_night_days_beside
        test_calendar_answers_agree_night_all_beside
        test_calendar_answers_agree_night_live
        test_calendar_answers_agree_night_told_by_file
        test_calendar_answers_agree_weekday_nights
        test_calendar_answers_agree_weekday_nights_on_file
        test_calendar_answers_agree_weekday_nights_days_beside
        test_calendar_answers_agree_weekday_nights_all_beside
        test_calendar_answers_agree_weekday_nights_live
        test_calendar_answers_agree_weekday_nights_told_by_file
        test_calendar_answers_agree_one
        test_calendar_answers_agree_one_on_file
        test_calendar_answers_agree_one_days_beside
        test_calendar_answers_agree_one_all_beside
        test_calendar_answers_agree_one_told_by_file
        test_calendar_answers_agree_joined
        test_calendar_answers_agree_joined_on_file
        test_calendar_answers_agree_joined_told_by_file
        test_calendar_answers_agree_entries
        test_calendar_answers_agree_entries_live
        test_calendar_answers_agree_round
        test_calendar_answers_agree_round_live
        test_calendar_answers_agree_changed
        test_calendar_answers_agree_friday
        test_calendar_answers_agree_half
        test_calendar_answers_agree_late_sunday
        test_calendar_answers_agree_own_night
        test_calendar_answers_agree_pause
        test_calendar_answers_agree_unnamed_entries
        PROPERTIES LABELS slow)
endif()
