# An order sent from a run inside a historical bar fills at that run's price.
# Plain registrations only; nothing here reconfigures another lane.
if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_history_tick_run_fill)
    pineforge_add_unit_test(test_history_tick_run_fill)
    # One slice per row; the slices share the executable above.
    add_test(NAME test_history_tick_run_fill_slice_1
        COMMAND test_history_tick_run_fill --slice 1/6)
    add_test(NAME test_history_tick_run_fill_slice_2
        COMMAND test_history_tick_run_fill --slice 2/6)
    add_test(NAME test_history_tick_run_fill_slice_3
        COMMAND test_history_tick_run_fill --slice 3/6)
    add_test(NAME test_history_tick_run_fill_slice_4
        COMMAND test_history_tick_run_fill --slice 4/6)
    add_test(NAME test_history_tick_run_fill_slice_5
        COMMAND test_history_tick_run_fill --slice 5/6)
    add_test(NAME test_history_tick_run_fill_slice_6
        COMMAND test_history_tick_run_fill --slice 6/6)
endif()
