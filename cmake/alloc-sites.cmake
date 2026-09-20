# Fails when a C source outside the base calls the C runtime's allocator, or passes it on as a function (dd's
# docs/build.md, "The checks"). The same script is in every repository with C. Run it in script mode:
#
#   cmake -DROOT=<repository> "-DDIRS=src;include" "-DALLOWED=src/xx_base.c" "-DEXCLUDE=src/vendored" -P alloc-sites.cmake
#
# DIRS     directories, relative to ROOT, searched recursively for .c and .h files
# ALLOWED  files, relative to ROOT, that may allocate: the base, and fenced files CMake lists with their reasons
# EXCLUDE  directories, relative to ROOT, not searched (optional)

cmake_minimum_required(VERSION 3.20)

if(NOT DEFINED ROOT OR NOT DEFINED DIRS)
	message(FATAL_ERROR "alloc-sites: ROOT and DIRS are required")
endif()

set(names "malloc|calloc|realloc|free|aligned_alloc|_aligned_malloc|_aligned_free|_aligned_realloc|strdup|_strdup")
# A call: the name, not part of a longer identifier or a member (`.free(`, `->free(`), then an opening parenthesis.
set(call_pattern "(^|[^A-Za-z0-9_.>])(${names})[ \t\r\n]*\\(")
# A function value: the name standing alone after `=`, `(` or `,` and before `,`, `;`, `)` or `}`.
set(value_pattern "[=(,][ \t\r\n]*(${names})[ \t\r\n]*[,;)}]")

foreach(allowed IN LISTS ALLOWED)
	if(NOT EXISTS "${ROOT}/${allowed}")
		message(SEND_ERROR "alloc-sites: ${allowed} is listed as allowed but does not exist")
	endif()
endforeach()

set(checked 0)
set(failures "")
foreach(dir IN LISTS DIRS)
	file(GLOB_RECURSE files RELATIVE "${ROOT}" "${ROOT}/${dir}/*.c" "${ROOT}/${dir}/*.h")
	foreach(file IN LISTS files)
		set(skip FALSE)
		foreach(excluded IN LISTS EXCLUDE)
			string(FIND "${file}" "${excluded}/" at)
			if(at EQUAL 0)
				set(skip TRUE)
			endif()
		endforeach()
		if(skip OR file IN_LIST ALLOWED)
			continue()
		endif()
		math(EXPR checked "${checked} + 1")
		file(READ "${ROOT}/${file}" text)
		# Comments may name the allocator; only code counts.
		string(REGEX REPLACE "/\\*([^*]|\\*+[^*/])*\\*+/" " " text "${text}")
		string(REGEX REPLACE "//[^\n]*" "" text "${text}")
		string(REGEX MATCH "${call_pattern}" call "${text}")
		string(REGEX MATCH "${value_pattern}" value "${text}")
		if(call OR value)
			file(STRINGS "${ROOT}/${file}" lines REGEX "(^|[^A-Za-z0-9_.>])(${names})[^A-Za-z0-9_]")
			list(JOIN lines "\n    " shown)
			string(APPEND failures "  ${file}\n    ${shown}\n")
		endif()
	endforeach()
endforeach()

if(failures)
	message(FATAL_ERROR "alloc-sites: the C runtime's allocator is used outside the base (dd's docs/build.md, \"The "
		"checks\"). Allocate from the base's arenas and blocks, or list a fenced file with its reason:\n${failures}")
endif()
message(STATUS "alloc-sites: ${checked} C files checked, none allocates outside the base")
