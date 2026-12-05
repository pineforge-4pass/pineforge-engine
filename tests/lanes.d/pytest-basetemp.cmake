# pytest makes only the last part of a --basetemp path.
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/pytest-tmp")

add_test(NAME test_pytest_entries_own_basetemp
    COMMAND ${Python3_EXECUTABLE} -B
        ${PROJECT_SOURCE_DIR}/scripts/check_pytest_basetemp.py
        --ctest ${CMAKE_CTEST_COMMAND}
        --test-dir ${CMAKE_CURRENT_BINARY_DIR}
        --source-dir ${PROJECT_SOURCE_DIR})
