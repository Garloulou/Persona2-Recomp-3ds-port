cmake_minimum_required(VERSION 3.20)
if(POLICY CMP0207)
    cmake_policy(SET CMP0207 NEW)
endif()
if(NOT DEFINED TARGET_EXE OR NOT EXISTS "${TARGET_EXE}")
    return()
endif()
# SEARCH_DIRS_FILE holds the folder list (a CMake list), written at configure time.
if(DEFINED SEARCH_DIRS_FILE AND EXISTS "${SEARCH_DIRS_FILE}")
    file(READ "${SEARCH_DIRS_FILE}" SEARCH_DIRS)
endif()
file(GET_RUNTIME_DEPENDENCIES
    EXECUTABLES "${TARGET_EXE}"
    RESOLVED_DEPENDENCIES_VAR _resolved
    UNRESOLVED_DEPENDENCIES_VAR _unresolved
    CONFLICTING_DEPENDENCIES_PREFIX _conflicts
    DIRECTORIES ${SEARCH_DIRS}
    PRE_EXCLUDE_REGEXES "api-ms-.*" "ext-ms-.*"
    POST_EXCLUDE_REGEXES ".*[\\\\/][Ww][Ii][Nn][Dd][Oo][Ww][Ss][\\\\/][Ss][Yy][Ss][Tt][Ee][Mm]32[\\\\/].*"
)
foreach(_dll IN LISTS _resolved)
    get_filename_component(_name "${_dll}" NAME)
    execute_process(COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_dll}" "${TARGET_DIR}/${_name}")
endforeach()
