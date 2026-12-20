# Run by the test test_old_margin_hook_refused: compiling old_margin_hook.cpp,
# which overrides the hook removed in 2.0.0, must fail on the final hook.
# Inputs: CXX (the C++ compiler), SRC (the source tree), BIN (the build tree).
execute_process(
    COMMAND "${CXX}" -std=c++17 -fsyntax-only "-I${SRC}/include" "-I${BIN}/include"
            "${SRC}/tests/compile_fail/old_margin_hook.cpp"
    RESULT_VARIABLE status
    OUTPUT_VARIABLE out
    ERROR_VARIABLE err)
if(status EQUAL 0)
    message(FATAL_ERROR "an override of on_native_margin_call compiled; it must not")
endif()
if(NOT err MATCHES "on_native_margin_call" OR NOT err MATCHES "final")
    message(FATAL_ERROR "the override failed to compile for another reason:\n${err}")
endif()
message(STATUS "an override of on_native_margin_call is refused at compile time")
