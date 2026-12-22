add_test(NAME test_entrypoint_cpp_attest
    COMMAND ${CMAKE_COMMAND} -E env
        "PINEFORGE_ATTEST_RUNNER=$<TARGET_FILE:pineforge-run>"
        "PINEFORGE_ATTEST_ARCHIVE=$<TARGET_FILE:pineforge>"
        "PINEFORGE_ATTEST_CXX=${CMAKE_CXX_COMPILER}"
        "PINEFORGE_ATTEST_INCLUDE=${PROJECT_BINARY_DIR}/include"
        ${Python3_EXECUTABLE} -B -m pytest -q -p no:cacheprovider
        --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_entrypoint_cpp_attest"
        ${PROJECT_SOURCE_DIR}/tests/test_entrypoint_cpp_attest.py)
