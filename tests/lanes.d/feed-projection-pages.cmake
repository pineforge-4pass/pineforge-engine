if(UNIX)
    list(APPEND TEST_SOURCES test_feed_projection_pages)
    pineforge_add_unit_test(test_feed_projection_pages)
    if(PINEFORGE_BUILD_SOURCE_LAYER)
        list(APPEND TEST_SOURCES test_recorded_series_residency)
        list(APPEND TEST_SOURCES test_feed_projection_security)
        pineforge_add_unit_test(test_recorded_series_residency)
        pineforge_add_unit_test(test_feed_projection_security)
        add_test(NAME test_feed_projection_security_slice_1
            COMMAND test_feed_projection_security --slice 1/7)
        add_test(NAME test_feed_projection_security_slice_2
            COMMAND test_feed_projection_security --slice 2/7)
        add_test(NAME test_feed_projection_security_slice_3
            COMMAND test_feed_projection_security --slice 3/7)
        add_test(NAME test_feed_projection_security_slice_4
            COMMAND test_feed_projection_security --slice 4/7)
        add_test(NAME test_feed_projection_security_slice_5
            COMMAND test_feed_projection_security --slice 5/7)
        add_test(NAME test_feed_projection_security_slice_6
            COMMAND test_feed_projection_security --slice 6/7)
        add_test(NAME test_feed_projection_security_slice_7
            COMMAND test_feed_projection_security --slice 7/7)
        add_test(NAME test_feed_projection_security_slices_cover
            COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/ctest_population_split.py
                test_feed_projection_security)
    endif()
endif()
