if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_magnifier_walks_sunday_evening)
    pineforge_add_unit_test(test_magnifier_walks_sunday_evening)
endif()
