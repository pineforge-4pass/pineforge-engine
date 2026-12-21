if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_signed_margin_look)
    pineforge_add_unit_test(test_signed_margin_look)
endif()
