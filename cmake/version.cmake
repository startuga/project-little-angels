# Finds out which commit is being built. Called with SOURCE, and with VERSION_CODE to write it as the code of src/common/version.hpp.
# package.cmake includes it for `version` alone.
set(version "unknown version")  # Without git, or in a copy that did not come from it
execute_process(COMMAND git log -1 --abbrev=7 "--format=%cs %h" WORKING_DIRECTORY "${SOURCE}"
                OUTPUT_VARIABLE commit OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE failed)
if(NOT failed AND commit)
    set(version "${commit}")
    execute_process(COMMAND git diff --quiet HEAD WORKING_DIRECTORY "${SOURCE}" ERROR_QUIET RESULT_VARIABLE changed)
    if(changed)
        string(APPEND version " (changed)")
    endif()
endif()
if(VERSION_CODE)
    # It leaves a file that is already right as it is, and then nothing is compiled again
    file(CONFIGURE OUTPUT "${VERSION_CODE}" @ONLY CONTENT [[#include "common/version.hpp"

const char* b2::version_text() { return "@version@"; }
]])
endif()
