if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_sunday_stamped_on_saturday)
    pineforge_add_unit_test(test_sunday_stamped_on_saturday)
endif()
