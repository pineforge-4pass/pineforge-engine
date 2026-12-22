if(PINEFORGE_BUILD_SOURCE_LAYER AND PINEFORGE_BUILD_LIVE_RUNNER)
    add_test(NAME native_live_requested_periods_e2e
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/native_live_requested_periods_e2e.py
            $<TARGET_FILE:pineforge-live> ${CMAKE_CXX_COMPILER}
            ${PROJECT_SOURCE_DIR}/include ${PROJECT_BINARY_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR})
endif()
