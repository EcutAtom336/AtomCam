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
# Evaluate on every build so a diagnostic image never leaves a cached opt-in.
get_filename_component(output_dir "${OUTPUT}" DIRECTORY)
set(scope_header "${output_dir}/atomcam_scope.h")
if("$ENV{ATOMCAM_NAND_READ_DIAG}" STREQUAL "1")
    if("$ENV{ATOMCAM_SPI1_SCOPE}" STREQUAL "1")
        message(FATAL_ERROR "Select only one AtomCam diagnostic image")
    endif()
    message(WARNING "SD NAND read-only diagnostics: experimental APLL; no UI, mount or OTA")
    file(WRITE "${scope_header}" "#define ATOMCAM_NAND_READ_DIAG 1\n")
elseif("$ENV{ATOMCAM_SPI1_SCOPE}" STREQUAL "1")
    message(WARNING "SPI1 scope firmware: experimental APLL; no UI, storage or OTA")
    file(WRITE "${scope_header}" "#define ATOMCAM_SPI1_SCOPE 1\n")
else()
    file(WRITE "${scope_header}" "/* Normal camera firmware. */\n")
endif()
string(TIMESTAMP built "%Y%m%d-%H%M%S")
file(WRITE "${OUTPUT}" "#define ATOMCAM_BUILD_ID \"${revision}_${built}\"\n")
