if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_pooc_old_exit_cancel_flip_payload)
    pineforge_add_unit_test(test_pooc_old_exit_cancel_flip_payload)
endif()
