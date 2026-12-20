# This file is part of the Diffractor photo and video organizer
# Copyright 2026  Zac Walker
#
# Purpose: Bring in a third-party library from its release archive, pinned by SHA-256 in
# cmake/dd-dependencies.json in dd's form - the pin, and nothing of the library vendored here. The
# archive is fetched once per build tree and not configured: Diffractor's own recipe in
# cmake/vendored/ builds it, from <name>_SOURCE_DIR.

include_guard(GLOBAL)
include(FetchContent)
include("${CMAKE_CURRENT_LIST_DIR}/dependencies.cmake")

function(diffractor_fetch NAME)
    dd_dependency_arguments("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/dd-dependencies.json" "${NAME}" _fetch_args)

    # The recipes build the archive's sources themselves; upstream's own CMakeLists, where there is
    # one, is never configured.
    FetchContent_Declare(${NAME}
            ${_fetch_args}
            SOURCE_SUBDIR no-cmake-project)
    FetchContent_MakeAvailable(${NAME})
    set(${NAME}_SOURCE_DIR "${${NAME}_SOURCE_DIR}" PARENT_SCOPE)
endfunction()
