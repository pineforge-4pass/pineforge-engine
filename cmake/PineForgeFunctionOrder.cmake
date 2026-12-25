# PineForgeFunctionOrder.cmake
#
#   pineforge_function_order(<list> <library>...)
#
# Puts the functions that a list names side by side in every program that links one
# of the libraries. The list holds one mangled name a line, # begins a comment.
#
# Every function of the library gets a section of its own. Behind the build this file
# runs as a script and renames the sections of the named functions to
# .text.sorted.<number>. The GNU linker puts sections of that name side by side, in
# the order of their numbers, so whoever links the library needs no flag.
#
# A name that isn't in the library does nothing; the build says how many are in it. A
# function that isn't in the list stays where it is. Debug builds, and builds by
# another compiler or for another processor, are left alone.
if(CMAKE_SCRIPT_MODE_FILE STREQUAL CMAKE_CURRENT_LIST_FILE)
    # A name holds the versions of its namespaces (15native_order_v9). Names are
    # compared without them, or raising one would make the whole list old. The section
    # of a function that is known to be busy is called .text.hot.<name>, here or in the
    # library that the list was made from.
    set(version "[0-9]+([a-z_]+_v)[0-9]+")
    execute_process(COMMAND "${objdump}" -h "${library}" OUTPUT_VARIABLE told RESULT_VARIABLE failed)
    if(failed)
        message(FATAL_ERROR "${objdump} -h ${library}: ${failed}")
    endif()
    string(REGEX MATCHALL "\\.text\\.[A-Za-z0-9_.$]+" sections "${told}")
    list(REMOVE_DUPLICATES sections)
    foreach(section IN LISTS sections)
        string(REGEX REPLACE "${version}" "\\1" name "${section}")
        string(REPLACE ".text.hot." ".text." name "${name}")
        list(APPEND "called ${name}" "${section}")
    endforeach()
    file(STRINGS "${list}" names REGEX "^[A-Za-z0-9_.$]+$")
    list(REMOVE_DUPLICATES names)
    list(LENGTH names listed)
    set(found 0)
    set(renames "")
    set(number 10000)
    foreach(name IN LISTS names)
        math(EXPR number "${number} + 1")
        string(REGEX REPLACE "${version}" "\\1" name ".text.${name}")
        string(REPLACE ".text.hot." ".text." name "${name}")
        if(DEFINED "called ${name}")
            math(EXPR found "${found} + 1")
        endif()
        foreach(section IN LISTS "called ${name}")
            string(APPEND renames "--rename-section ${section}=.text.sorted.${number}\n")
        endforeach()
        # objcopy stops at a section that is renamed twice.
        unset("called ${name}")
    endforeach()
    get_filename_component(stem "${library}" NAME_WE)
    file(WRITE "${list}.${stem}" "${renames}")
    execute_process(COMMAND "${objcopy}" "@${list}.${stem}" "${library}" RESULT_VARIABLE failed)
    if(failed)
        message(FATAL_ERROR "${objcopy} @${list}.${stem} ${library}: ${failed}")
    endif()
    message(STATUS "Function order: ${found} of ${listed} listed functions are in ${stem}")
    return()
endif()

set(PINEFORGE_FUNCTION_ORDER_STEP "${CMAKE_CURRENT_LIST_FILE}")

function(pineforge_function_order list)
    if(CMAKE_BUILD_TYPE STREQUAL "Debug" OR NOT CMAKE_OBJCOPY OR NOT CMAKE_OBJDUMP
            OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "GNU"
            OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
        return()
    endif()
    # The copy's name changes with the list, so a new list makes a new library.
    file(SHA256 "${list}" sum)
    string(SUBSTRING "${sum}" 0 12 sum)
    set(copy "${CMAKE_CURRENT_BINARY_DIR}/function_order-${sum}.txt")
    configure_file("${list}" "${copy}" COPYONLY)
    foreach(library IN LISTS ARGN)
        target_compile_options(${library} PRIVATE -ffunction-sections)
        add_custom_command(TARGET ${library} POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -D "list=${copy}" -D "library=$<TARGET_FILE:${library}>"
                    -D "objdump=${CMAKE_OBJDUMP}" -D "objcopy=${CMAKE_OBJCOPY}"
                    -P "${PINEFORGE_FUNCTION_ORDER_STEP}" VERBATIM)
    endforeach()
endfunction()
