if(PINEFORGE_BUILD_SOURCE_LAYER)
    # One row per point of the path (open, nearer, farther) and per magnifier setting.
    add_executable(test_history_tick_run_fill test_history_tick_run_fill.cpp)
    target_link_libraries(test_history_tick_run_fill PRIVATE pineforge)
    target_compile_options(test_history_tick_run_fill PRIVATE -ffp-contract=off -UNDEBUG)
    foreach(row plain_open plain_near plain_far magnified_open magnified_near magnified_far)
        add_test(NAME test_history_tick_run_fill_${row} COMMAND test_history_tick_run_fill ${row})
    endforeach()
endif()
