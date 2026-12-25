# A library whose function list is out of date still builds, and the listed
# functions stand side by side where the step is at work.
add_test(NAME test_function_order
    COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/test_function_order.py
            --cmake ${CMAKE_COMMAND} --compiler ${CMAKE_CXX_COMPILER} --nm ${CMAKE_NM}
            --compiler-id ${CMAKE_CXX_COMPILER_ID} --processor ${CMAKE_SYSTEM_PROCESSOR})
