# This file is part of the Diffractor photo and video organizer
# Copyright 2026  Zac Walker
#
# Purpose: Bring in libmug, which finds faces and makes each a vector for face search (docs/faces.md), at its
# pinned commit. A sibling checkout at ../libmug is used instead when one exists, so a libmug change can be built
# and tested here before it is committed there - but then this tree builds whatever that checkout holds, not the
# pin. CI and a fresh clone always build the pin. libmug fetches libfacedetection's archive, whose weights it
# compiles in, as facedetection, so the face tests read its sample photographs from facedetection_SOURCE_DIR.

include_guard(GLOBAL)
include(FetchContent)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dependencies.cmake")

# Its kernels on the Highway libfiles builds, so the application links one copy. Kept explicit so both the pinned
# commit and the sibling checkout (which also auto-reuses libfiles::highway) resolve to the same target.
set(LIBMUG_HIGHWAY_TARGET libfiles::highway)
dd_dependency_arguments("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dd-dependencies.json" libmug _libmug_args)
FetchContent_Declare(libmug ${_libmug_args})
FetchContent_MakeAvailable(libmug)
