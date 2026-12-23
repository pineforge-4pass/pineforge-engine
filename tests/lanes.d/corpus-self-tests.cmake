# The self-tests of the corpus grading fail in a tree without their recordings.
add_test(NAME test_corpus_self_tests
    COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_corpus_self_tests.py)
