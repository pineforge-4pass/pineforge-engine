# A library compiled from counts needs the counts of its own build and stops at a changed
# report.
add_test(NAME test_profile_build
    COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/test_profile_build.py
            --cmake ${CMAKE_COMMAND} --compiler ${CMAKE_CXX_COMPILER} --objdump ${CMAKE_OBJDUMP}
            --compiler-id ${CMAKE_CXX_COMPILER_ID})
# The program that the libraries are counted with compiles and trades on this tree. On
# macOS it doesn't link without a script: it names a script's functions as weak ones.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    list(APPEND TEST_SOURCES test_usual_orders)
    pineforge_add_unit_test(test_usual_orders)
endif()
