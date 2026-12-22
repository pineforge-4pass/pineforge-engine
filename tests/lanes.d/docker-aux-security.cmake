add_test(NAME test_docker_aux_staging
    COMMAND ${Python3_EXECUTABLE} -B -m pytest -q -p no:cacheprovider
        --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_docker_aux_staging"
        ${PROJECT_SOURCE_DIR}/tests/test_docker_aux_security.py::test_docker_aux_staging)
add_test(NAME test_entrypoint_aux_pair
    COMMAND ${Python3_EXECUTABLE} -B -m pytest -q -p no:cacheprovider
        --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_entrypoint_aux_pair"
        ${PROJECT_SOURCE_DIR}/tests/test_docker_aux_security.py::test_entrypoint_aux_pair)
add_test(NAME test_run_json_aux_feed
    COMMAND ${Python3_EXECUTABLE} -B -m pytest -q -p no:cacheprovider
        --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_run_json_aux_feed"
        ${PROJECT_SOURCE_DIR}/tests/test_docker_aux_security.py::test_run_json_aux_feed)
if(PINEFORGE_BUILD_SOURCE_LAYER AND UNIX AND NOT PINEFORGE_ENABLE_SANITIZERS AND NOT PINEFORGE_ENABLE_COVERAGE)
    add_test(NAME test_aux_engine_trades
        COMMAND ${CMAKE_COMMAND} -E env
            "PINEFORGE_ENTRY_EXPLICIT_LIBRARY=$<TARGET_FILE:entry_quantity_explicit>"
            ${Python3_EXECUTABLE} -B -m pytest -q -p no:cacheprovider
            --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_aux_engine_trades"
            ${PROJECT_SOURCE_DIR}/tests/test_docker_aux_security.py::test_aux_engine_trades)
    add_test(NAME test_aux_engine_long_feed
        COMMAND ${CMAKE_COMMAND} -E env
            "PINEFORGE_ENTRY_EXPLICIT_LIBRARY=$<TARGET_FILE:entry_quantity_explicit>"
            ${Python3_EXECUTABLE} -B -m pytest -q -p no:cacheprovider
            --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_aux_engine_long_feed"
            ${PROJECT_SOURCE_DIR}/tests/test_docker_aux_security.py::test_aux_engine_long_feed)
endif()
