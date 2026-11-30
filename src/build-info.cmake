# Capture the revision at build time, including when an existing build directory is reused.
set(revision "unknown")
find_program(GIT git)
if(GIT)
    execute_process(COMMAND "${GIT}" -C "${SOURCE_DIR}" rev-parse --verify HEAD
        RESULT_VARIABLE rc OUTPUT_VARIABLE commit OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if(rc EQUAL 0 AND commit MATCHES "^[0-9a-f]+$")
        execute_process(COMMAND "${GIT}" -C "${SOURCE_DIR}" status --porcelain -- .
            RESULT_VARIABLE rc OUTPUT_VARIABLE changes OUTPUT_STRIP_TRAILING_WHITESPACE)
        if(rc EQUAL 0)
            set(revision "${commit}")
            if(changes)
                string(APPEND revision "-dirty")
            endif()
        endif()
    endif()
endif()
string(SUBSTRING "${revision}" 0 8 short_revision)
if(revision MATCHES "-dirty$")
    string(APPEND short_revision "-dirty")
endif()
file(CONFIGURE OUTPUT "${BINARY_DIR}/generated/studio_build.h" CONTENT [=[
#pragma once
#define STUDIO_DISPLAY_VERSION "@DISPLAY_VERSION@"
#define STUDIO_BUILD_REVISION "@short_revision@"
]=] @ONLY)
file(CONFIGURE OUTPUT "${BINARY_DIR}/build-info.json" CONTENT [=[
{"version":"@DISPLAY_VERSION@","source_revision":"@revision@","brand":"@BRAND@","executable":"@EXECUTABLE@"}
]=] @ONLY)
