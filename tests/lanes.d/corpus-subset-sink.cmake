add_test(NAME test_corpus_subset_sink_cr150
    COMMAND ${Python3_EXECUTABLE} -B -m pytest -q -p no:cacheprovider
        --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_corpus_subset_sink_cr150"
        ${PROJECT_SOURCE_DIR}/tests/test_corpus_subset_sink.py)
set_tests_properties(test_corpus_subset_sink_cr150 PROPERTIES LABELS slow)
