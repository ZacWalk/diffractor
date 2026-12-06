# This file is part of the Diffractor photo and video organizer
# Copyright 2026  Zac Walker
#
# Purpose: Bring in lib64, the Commodore 64 emulator that plays SID tunes and runs disks, tapes,
# cartridges and programs, at its pinned commit. A sibling checkout at ../lib64 is used instead when
# one exists, so a lib64 change can be built and tested here before it is committed there - but then
# this tree builds whatever that checkout holds, not the pin. CI and a fresh clone always build the pin.

include_guard(GLOBAL)
include(FetchContent)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dependencies.cmake")

# Brought in as a subproject, lib64 builds its emulator core and, over the libdesktop brought in before it, its host
# library - the live machine and SID tune rendering Diffractor shares with other hosts. Its app and its suites are its
# own project's.
dd_dependency_arguments("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dd-dependencies.json" lib64 _lib64_args)
FetchContent_Declare(lib64 ${_lib64_args})
FetchContent_MakeAvailable(lib64)
