if(PINEFORGE_BUILD_SOURCE_LAYER AND UNIX AND NOT PINEFORGE_ENABLE_SANITIZERS AND NOT PINEFORGE_ENABLE_COVERAGE)
    add_test(NAME test_run_strategy_security_warmup_session
        COMMAND ${CMAKE_COMMAND} -E env
            "PINEFORGE_SECURITY_WARMUP_DRIVER_SO=$<TARGET_FILE:security_range_start_driver_strategy>"
            ${Python3_EXECUTABLE} -B
            ${PROJECT_SOURCE_DIR}/scripts/test_run_strategy_security_warmup.py
            SessionBoundSymbolTests)
    add_test(NAME test_run_strategy_security_warmup_24x7
        COMMAND ${CMAKE_COMMAND} -E env
            "PINEFORGE_SECURITY_WARMUP_DRIVER_SO=$<TARGET_FILE:security_range_start_driver_strategy>"
            ${Python3_EXECUTABLE} -B
            ${PROJECT_SOURCE_DIR}/scripts/test_run_strategy_security_warmup.py
            AroundTheClockSymbolTests)
endif()
