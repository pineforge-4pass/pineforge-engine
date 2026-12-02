if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_history_tick_adapter test_history_tick_flat_lower)
    pineforge_add_unit_test(test_history_tick_flat_lower)
    add_executable(test_history_tick_adapter test_history_tick_adapter.cpp)
    target_link_libraries(test_history_tick_adapter PRIVATE pineforge)
    target_compile_options(test_history_tick_adapter PRIVATE -ffp-contract=off)
    foreach(row IN ITEMS projection omitted_and_disabled chart_transaction store_admission quarter_ownership
            input_admission empty_id_close full_percent_close cap_partial_close
            reissued_exit immediate_close two_closes live_site same_execution_site)
        add_test(NAME test_history_tick_${row} COMMAND test_history_tick_adapter ${row})
    endforeach()
endif()
