# Run at build time, not configure time: Git state can change without CMake rerunning.
execute_process(COMMAND git rev-parse --short=7 HEAD
    WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}" RESULT_VARIABLE result
    OUTPUT_VARIABLE revision OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(result EQUAL 0)
    execute_process(COMMAND git status --porcelain --untracked-files=normal
        WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}" RESULT_VARIABLE result
        OUTPUT_VARIABLE changes ERROR_QUIET)
    if(NOT result EQUAL 0 OR NOT changes STREQUAL "")
        string(APPEND revision "-dirty")
    endif()
else()
    set(revision "unknown")
endif()
string(TIMESTAMP built "%Y%m%d-%H%M%S")
file(WRITE "${OUTPUT}" "#define ATOMCAM_BUILD_ID \"${revision}_${built}\"\n")
