if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_fridays_tell_own_closes)
    pineforge_add_unit_test(test_fridays_tell_own_closes)
endif()
