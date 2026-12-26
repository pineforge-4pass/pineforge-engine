# A sanitizer keeps the heap itself, and there the library isn't built.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT PINEFORGE_ENABLE_SANITIZERS)
    add_test(NAME test_compile_heap
        COMMAND ${CMAKE_COMMAND} -E env "TEST_COMPILE_HEAP=$<TARGET_FILE:pineforge_compile_heap>"
            ${Python3_EXECUTABLE} -B -m pytest -q -p no:cacheprovider
            --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_compile_heap"
            ${PROJECT_SOURCE_DIR}/tests/test_compile_heap.py)
    set_tests_properties(test_compile_heap PROPERTIES LABELS "mem;LAB-DISKSCRATCH")
endif()
