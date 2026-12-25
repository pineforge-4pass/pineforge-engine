# Real disk-backed rows, registered like the neighbouring strings/maps tests.
if(UNIX)
    list(APPEND TEST_SOURCES test_cr559_map_capacity_default)
    pineforge_add_unit_test(test_cr559_map_capacity_default ROWS test_cr559_map_capacity_default_plain --plain)
    list(APPEND TEST_SOURCES test_cr559_map_capacity_resident)
    pineforge_add_unit_test(test_cr559_map_capacity_resident)
    # The map-capacity fence in tests/CMakeLists.txt makes a selected consumer run its producers.
    list(APPEND TEST_SOURCES test_cr559_map_capacity_prefix)
    pineforge_add_unit_test(test_cr559_map_capacity_prefix)
    add_test(NAME test_cr559_map_capacity_resident_slice_1
        COMMAND test_cr559_map_capacity_resident --slice 1/2)
    add_test(NAME test_cr559_map_capacity_resident_slices_cover
        COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/scripts/test_cr559_map_capacity_resident_split.py)
    set_tests_properties(
        test_cr559_map_capacity_prefix
        test_cr559_map_capacity_resident
        test_cr559_map_capacity_resident_slice_1
        PROPERTIES LABELS slow)
    list(APPEND TEST_SOURCES test_cr559_map_capacity_limit)
    pineforge_add_unit_test(test_cr559_map_capacity_limit)
    list(APPEND TEST_SOURCES test_cr559_map_capacity_rehash)
    pineforge_add_unit_test(test_cr559_map_capacity_rehash ROWS test_cr559_map_capacity_rehash_plain --plain)
    list(APPEND TEST_SOURCES test_cr559_map_capacity_rollback)
    pineforge_add_unit_test(test_cr559_map_capacity_rollback ROWS test_cr559_map_capacity_rollback_plain --plain)
    list(APPEND TEST_SOURCES test_cr559_map_capacity_error_context)
    pineforge_add_unit_test(test_cr559_map_capacity_error_context)
    if(PINEFORGE_BUILD_SOURCE_LAYER)
        list(APPEND TEST_SOURCES test_cr559_map_capacity_run)
        pineforge_add_unit_test(test_cr559_map_capacity_run)
        list(APPEND TEST_SOURCES test_cr559_map_capacity_calc_on_fill)
        pineforge_add_unit_test(test_cr559_map_capacity_calc_on_fill)
        # Every part grows the map across all bars, owning a share of the restores.
        add_test(NAME test_cr559_map_capacity_calc_on_fill_slice_1
            COMMAND test_cr559_map_capacity_calc_on_fill --slice 1/5)
        add_test(NAME test_cr559_map_capacity_calc_on_fill_slice_2
            COMMAND test_cr559_map_capacity_calc_on_fill --slice 2/5)
        add_test(NAME test_cr559_map_capacity_calc_on_fill_slice_3
            COMMAND test_cr559_map_capacity_calc_on_fill --slice 3/5)
        add_test(NAME test_cr559_map_capacity_calc_on_fill_slice_4
            COMMAND test_cr559_map_capacity_calc_on_fill --slice 4/5)
        add_test(NAME test_cr559_map_capacity_calc_on_fill_slice_5
            COMMAND test_cr559_map_capacity_calc_on_fill --slice 5/5)
        add_test(NAME test_cr559_map_capacity_calc_on_fill_slices_cover
            COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/scripts/test_cr559_map_capacity_calc_on_fill_split.py)
        if(NOT PINEFORGE_ENABLE_SANITIZERS AND NOT PINEFORGE_ENABLE_COVERAGE)
            add_test(NAME test_cr559_map_capacity_cli
                COMMAND bash "${PROJECT_SOURCE_DIR}/tests/cr559_cli_pair.sh"
                    "${PROJECT_SOURCE_DIR}" "$<TARGET_FILE:cr559_cli_pair>"
                    "${CMAKE_CURRENT_BINARY_DIR}/cr559-cli-pair")
            set_tests_properties(test_cr559_map_capacity_cli PROPERTIES LABELS slow)
        endif()
    endif()
endif()
