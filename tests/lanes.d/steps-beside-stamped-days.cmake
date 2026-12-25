if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_steps_beside_stamped_days)
    pineforge_add_unit_test(test_steps_beside_stamped_days)
endif()
