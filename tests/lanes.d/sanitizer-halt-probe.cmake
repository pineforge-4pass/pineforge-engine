# The sanitizer build stops at a UBSan error even when the runtime's options do not apply.
if(PINEFORGE_ENABLE_SANITIZERS AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    list(APPEND TEST_SOURCES test_sanitizer_halt_probe)
    pineforge_add_unit_test(test_sanitizer_halt_probe)
endif()
