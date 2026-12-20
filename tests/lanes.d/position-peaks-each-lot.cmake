if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_position_peaks_each_lot)
    pineforge_add_unit_test(test_position_peaks_each_lot)
endif()
