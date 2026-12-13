add_test(NAME test_arena_bound_formulas COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_arena_bound.py --formulas-only)
set_tests_properties(test_arena_bound_formulas PROPERTIES LABELS "arena-bound")
if(UNIX AND PINEFORGE_BUILD_SOURCE_LAYER)
    add_test(NAME test_arena_bound_runtime COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_arena_bound.py --adversarial-only --build-dir ${CMAKE_BINARY_DIR})
    set_tests_properties(test_arena_bound_runtime PROPERTIES LABELS "slow;arena-bound;serial-slice" SKIP_RETURN_CODE 77 RUN_SERIAL TRUE)
    if(PINEFORGE_BUILD_CORPUS_STRATEGIES)
        add_test(NAME test_arena_bound_corpus COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_arena_bound.py --build-dir ${CMAKE_BINARY_DIR} --corpus ${PROJECT_SOURCE_DIR}/corpus)
        set_tests_properties(test_arena_bound_corpus PROPERTIES
            LABELS "slow;arena-bound;corpus;corpus-lfs:data/ohlcv_ETH-USDT-USDT_1m.csv;serial-slice"
            SKIP_RETURN_CODE 77 RUN_SERIAL TRUE)
    endif()
endif()
