# The quiet bars of a compiled script go by together, and nothing that it reads tells.
if(PINEFORGE_BUILD_SOURCE_LAYER AND UNIX)
    list(APPEND TEST_SOURCES test_script_quiet_stretch)
    pineforge_add_unit_test(test_script_quiet_stretch)
endif()
