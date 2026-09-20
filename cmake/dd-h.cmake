# Fails when this repository's copies of dd's shared files differ from the dd checkout beside it: dd.h, dd_test.h,
# dd-h.cmake and dd-c.cmake (dd's docs/dd-h.md). Line endings are not compared. The same script is in every
# repository; dd/sync.ps1 copies all four out. Run it in script mode:
#
#   cmake -DROOT=<repository> -P dd-h.cmake
#
# DD  the dd checkout (optional; default ROOT/../dd). Without one - a lone clone, CI - each copy is only checked to be
#     present and to carry its version guard.

cmake_minimum_required(VERSION 3.20)

if(NOT DEFINED ROOT)
	message(FATAL_ERROR "dd-h: ROOT is required")
endif()
if(NOT DEFINED DD)
	set(DD "${ROOT}/../dd")
endif()

set(failures "")
set(compared 0)
foreach(pair IN ITEMS "include/dd.h|dd.h|true" "tests/dd_test.h|dd_test.h|true"
                     "cmake/dd-h.cmake|cmake/dd-h.cmake|false" "cmake/dd-c.cmake|cmake/dd-c.cmake|false")
	string(REPLACE "|" ";" pair "${pair}")
	list(GET pair 0 copy)
	list(GET pair 1 master)
	list(GET pair 2 guarded)
	if(NOT EXISTS "${ROOT}/${copy}")
		string(APPEND failures "  ${copy} is missing\n")
		continue()
	endif()
	file(READ "${ROOT}/${copy}" copy_text)
	string(REPLACE "\r" "" copy_text "${copy_text}")
	if(guarded AND NOT copy_text MATCHES "#define DD(_TEST)?_H [0-9]+")
		string(APPEND failures "  ${copy} has no version guard\n")
		continue()
	endif()
	if(EXISTS "${DD}/${master}")
		file(READ "${DD}/${master}" master_text)
		string(REPLACE "\r" "" master_text "${master_text}")
		if(NOT copy_text STREQUAL master_text)
			string(APPEND failures "  ${copy} differs from ${DD}/${master}\n")
		endif()
		math(EXPR compared "${compared} + 1")
	endif()
endforeach()

if(failures)
	message(FATAL_ERROR "dd-h: the shared definitions are out of step (dd's docs/dd-h.md). Change "
		"the master in dd first, then copy it out with dd/sync.ps1:\n${failures}")
endif()
if(compared EQUAL 0)
	message(STATUS "dd-h: no dd checkout at ${DD}; the copies are present and guarded")
else()
	message(STATUS "dd-h: ${compared} shared files match ${DD}")
endif()
