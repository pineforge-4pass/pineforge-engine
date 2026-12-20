# Run by the tests test_removed_margin_hook_<name>: compiling CASE.cpp, a host
# that overrides a margin hook removed in 2.0.0 with its 1.x signature, must
# fail, and the error must name the hook or a type removed with it.
# Inputs: CXX (the C++ compiler), SRC (the source tree), BIN (the build tree),
# CASE (the source file name without .cpp), EXPECT (a regular expression).
execute_process(
    COMMAND "${CXX}" -std=c++17 -fsyntax-only "-I${SRC}/include" "-I${BIN}/include"
            "${SRC}/tests/compile_fail/${CASE}.cpp"
    RESULT_VARIABLE status
    OUTPUT_VARIABLE out
    ERROR_VARIABLE err)
if(status EQUAL 0)
    message(FATAL_ERROR "${CASE}.cpp compiled; an override of a removed hook must not")
endif()
if(NOT err MATCHES "${EXPECT}")
    message(FATAL_ERROR "${CASE}.cpp failed to compile for another reason:\n${err}")
endif()
message(STATUS "${CASE}.cpp is refused at compile time")
