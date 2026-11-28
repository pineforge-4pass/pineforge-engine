add_test(NAME test_check_corpus_codegen_pin
    COMMAND ${Python3_EXECUTABLE} -B "${PROJECT_SOURCE_DIR}/scripts/test_check_corpus_codegen_pin.py" -v)
add_test(NAME test_check_corpus_source_hash
    COMMAND ${Python3_EXECUTABLE} -B "${PROJECT_SOURCE_DIR}/scripts/test_check_corpus_source_hash.py" -v)
add_test(NAME test_corpus_readme_figure
    COMMAND ${Python3_EXECUTABLE} -B "${PROJECT_SOURCE_DIR}/scripts/test_corpus_readme_figure.py" -v)
