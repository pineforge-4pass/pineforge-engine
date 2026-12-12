if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_two_stops_one_point)
    # The helper registers R1. The remaining slices are C1, C2 and R2.
    pineforge_add_unit_test(test_two_stops_one_point)
    add_test(NAME test_two_stops_one_point_slice_2
        COMMAND test_two_stops_one_point --slice 2/4)
    add_test(NAME test_two_stops_one_point_slice_3
        COMMAND test_two_stops_one_point --slice 3/4)
    add_test(NAME test_two_stops_one_point_slice_4
        COMMAND test_two_stops_one_point --slice 4/4)
endif()
