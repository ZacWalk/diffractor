# The C target settings of dd/docs/c.md and dd/docs/build.md, the same in every repository: C17 with extensions off,
# UTF-8 sources, the warnings that find bugs, as errors unless DD_WERROR is off, and full links. dd/sync.ps1 copies it
# out with dd.h. Include it, then:
#
#   dd_c_target(target)        # a first-party C library, tool, test or application
#
# Third-party code keeps its own settings and is never passed here; system and third-party headers included with <...>
# are compiled as external, at their own level.

include_guard(GLOBAL)

option(DD_WERROR "Treat dd's warnings (dd/docs/c.md) as errors in first-party C targets" ON)

function(dd_c_target target)
	set_target_properties(${target} PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
	if(MSVC)
		target_compile_options(${target} PRIVATE
			/utf-8 /W4
			/w44242 /w44255 /w44061 /w44062 /w44668 /w44296
			/external:anglebrackets /external:W0)
		# Never incremental, which Debug is by default: a corrupt incremental link faults at start in no module.
		target_link_options(${target} PRIVATE /INCREMENTAL:NO)
		if(DD_WERROR)
			target_compile_options(${target} PRIVATE /WX)
		endif()
	else()
		target_compile_options(${target} PRIVATE
			-Wall -Wextra -Wpedantic
			-Wconversion -Wsign-conversion
			-Wwrite-strings -Wcast-qual
			-Wswitch-enum -Wshadow -Wformat=2 -Wundef -Wtype-limits -Wdouble-promotion -Wnull-dereference -Wvla
			-Wimplicit-fallthrough -Wframe-larger-than=16384
			$<$<COMPILE_LANGUAGE:C>:-Wstrict-prototypes -Wmissing-prototypes -Wold-style-definition -Wenum-conversion>)
		if(DD_WERROR)
			target_compile_options(${target} PRIVATE -Werror)
		endif()
	endif()
endfunction()
