# This file is part of the Diffractor photo and video organizer
# Copyright 2026  Zac Walker
#
# Purpose: Bring in libfiles, the file-format library Diffractor shares with ImageWalker, at its
# pinned commit. A sibling checkout at ../libfiles is used instead when one exists, so a libfiles
# change can be built and tested here before it is committed there - but then this tree builds
# whatever that checkout holds, not the pin. CI and a fresh clone always build the pin.

include_guard(GLOBAL)
include(FetchContent)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dependencies.cmake")

# GIF and TIFF pixel decoding remains FFmpeg's here; native document storage is ImageWalker's.
set(LIBFILES_GIF OFF)
set(LIBFILES_TIFF OFF)
set(LIBFILES_MEDIA ON)
dd_dependency_arguments("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dd-dependencies.json" libfiles _libfiles_args)
FetchContent_Declare(libfiles ${_libfiles_args})
FetchContent_MakeAvailable(libfiles)
