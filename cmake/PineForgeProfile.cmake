# PineForgeProfile.cmake
#
#   pineforge_profile(<library> <source of the training program>...)
#
# Compiles a library from counts of which way each of its branches goes. The way that is
# usually taken then stands in one piece, and a bar takes less time. No value changes.
# The counts are taken in the build that uses them:
#
#   cmake -S . -B build -DPINEFORGE_PROFILE=count     the library counts its branches
#   cmake --build build --target pineforge_profile    its training program runs
#   cmake -S . -B build -DPINEFORGE_PROFILE=use       the library comes from the counts
#   cmake --build build
#   cmake --build build --target pineforge_profile    stops if a report isn't the same
#
# A function that the training program never reaches is compiled as without counts.
# Without PINEFORGE_PROFILE nothing of this happens.
set(PINEFORGE_PROFILE "" CACHE STRING
    "count: the libraries count their branches; use: they are compiled from the counts")

function(pineforge_profile library)
    if(NOT PINEFORGE_PROFILE)
        return()
    endif()
    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "GNU" OR NOT PINEFORGE_PROFILE MATCHES "^(count|use)$")
        message(FATAL_ERROR "PINEFORGE_PROFILE is count or use, and it needs GCC")
    endif()
    set(folder "${PROJECT_BINARY_DIR}/profile/${library}")
    set(program "${library}_training")
    add_executable(${program} EXCLUDE_FROM_ALL ${ARGN})
    target_link_libraries(${program} PRIVATE ${library})
    if(PINEFORGE_PROFILE STREQUAL "count")
        target_compile_options(${library} PRIVATE "-fprofile-generate=${folder}")
        target_link_options(${library} INTERFACE -fprofile-generate)
        # Counts add up from run to run, so those of an earlier one go first.
        add_custom_target(${program}_run
            COMMAND ${CMAKE_COMMAND} -E remove_directory "${folder}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${folder}"
            COMMAND ${program} > "${folder}/reports.txt")
    else()
        file(GLOB_RECURSE counts "${folder}/*.gcda")
        if(NOT counts)
            message(FATAL_ERROR "No counts in ${folder}: with PINEFORGE_PROFILE=count, "
                                "build the target pineforge_profile first")
        endif()
        # With a section of its own a function that a program never calls can be left out of it.
        target_compile_options(${library} PRIVATE
            "-fprofile-use=${folder}" -fprofile-partial-training -ffunction-sections)
        add_custom_target(${program}_run
            COMMAND ${program} > "${folder}/reports-now.txt"
            COMMAND ${CMAKE_COMMAND} -E echo "reports.txt and reports-now.txt in ${folder} have to be the same"
            COMMAND ${CMAKE_COMMAND} -E compare_files "${folder}/reports.txt" "${folder}/reports-now.txt")
    endif()
    if(NOT TARGET pineforge_profile)
        add_custom_target(pineforge_profile)
    endif()
    add_dependencies(pineforge_profile ${program}_run)
endfunction()
