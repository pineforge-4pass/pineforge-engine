# What every strategy would compile again although the library has it.
if(PINEFORGE_BUILD_SOURCE_LAYER)
    add_test(NAME test_strategy_object
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/test_strategy_object.py
                --compiler ${CMAKE_CXX_COMPILER} --nm ${CMAKE_NM}
                --include ${PROJECT_SOURCE_DIR}/include --include ${PROJECT_BINARY_DIR}/include)
endif()
