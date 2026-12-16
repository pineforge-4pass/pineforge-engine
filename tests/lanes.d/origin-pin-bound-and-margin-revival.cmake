# Lifecycle retention.
if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_k1_origin_pin_bound)
    pineforge_add_unit_test(test_k1_origin_pin_bound)
endif()
