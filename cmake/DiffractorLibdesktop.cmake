# This file is part of the Diffractor photo and video organizer
# Copyright 2026  Zac Walker
#
# Purpose: Bring in libdesktop's core, platform, render and UI libraries - the foundation (core::), the
# OS services (platform::), the drawing contexts (render::) and the desktop UI (ui::) Diffractor is written
# in, with the syntax highlighters the panel's document colours text with - at its pinned commit. A sibling
# checkout at ../libdesktop is used instead when one exists, so a libdesktop change can be built and tested
# here before it is committed there - but then this tree builds whatever that checkout holds, not the pin.
# CI and a fresh clone always build the pin.

include_guard(GLOBAL)
include(FetchContent)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dependencies.cmake")

# RapidJSON comes with libdesktop, which pins its archive. Trees configured while a copy of it was
# vendored here still name that copy, which is gone.
if (FETCHCONTENT_SOURCE_DIR_RAPIDJSON STREQUAL "${PROJECT_SOURCE_DIR}/third-party/rapidjson")
    unset(FETCHCONTENT_SOURCE_DIR_RAPIDJSON CACHE)
endif ()

# A Store build builds libdesktop's platform library for the Store package too, which defines WINSTORE.
set(LIBDESKTOP_STORE_PACKAGE ${DIFFRACTOR_WINSTORE})

# On Linux, share libfiles' static libjpeg-turbo with libdesktop's image loader instead of dlopen'ing
# a system libjpeg.so.* (which varies in SONAME and package name across Ubuntu and Debian/LMDE).
if (UNIX AND NOT APPLE)
    set(LIBDESKTOP_JPEG_TARGET "libfiles::jpeg" CACHE STRING
            "Static libjpeg target supplied to libdesktop-platform" FORCE)
endif ()

dd_dependency_arguments("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dd-dependencies.json" libdesktop _libdesktop_args)
FetchContent_Declare(libdesktop
        ${_libdesktop_args}
        EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(libdesktop)
