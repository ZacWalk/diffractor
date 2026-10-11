# This file is part of the Diffractor photo and video organizer
# Copyright 2026  Zac Walker
#
# Purpose: The compiler and linker policy for every target, application and vendored alike. It is
# stated once here rather than per target so that "are the flags right" is one file to review.
#
# The MSVC half began as a transcription of src/app.vcxproj, annotated with the project setting
# each flag came from. That project is deleted, so this file is now the only record of it: nothing
# here is guesswork, anything that could not be traced to a setting was left out rather than
# invented, and what was traced and deliberately dropped is in tools/build-divergence.txt.

include_guard(GLOBAL)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 17)

if (MSVC)
    # RuntimeLibrary: MultiThreaded / MultiThreadedDebug. CMake defaults to the DLL runtime, which
    # would change what the shipped binary depends on without changing anything a test observes.
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

    # Guarded by language like the switches below. nasm sees these too otherwise, and libjpeg's
    # jsimdext.inc reads WIN32 as "this is a 32-bit build" and decorates every SIMD symbol with a
    # leading underscore that nothing then resolves.
    add_compile_definitions($<$<COMPILE_LANGUAGE:C,CXX>:WIN32> $<$<COMPILE_LANGUAGE:C,CXX>:_WINDOWS>)

    # Guarded by language throughout: these are cl.exe switches, and nasm assembles some of the
    # vendored SIMD. An assembler handed /bigobj does not warn, it fails.
    add_compile_options(
            $<$<COMPILE_LANGUAGE:C,CXX>:/bigobj>     # AdditionalOptions
            $<$<COMPILE_LANGUAGE:C,CXX>:/utf-8>      # source and execution charset, not a warning switch
            $<$<COMPILE_LANGUAGE:C,CXX>:/FS>         # required for /MP to share one PDB writer
            $<$<COMPILE_LANGUAGE:C,CXX>:/GF>         # StringPooling
            $<$<COMPILE_LANGUAGE:C,CXX>:/Gy>         # FunctionLevelLinking
            $<$<COMPILE_LANGUAGE:C,CXX>:/Oi>         # IntrinsicFunctions
            $<$<COMPILE_LANGUAGE:C,CXX>:/GS>         # BufferSecurityCheck, on in both configurations
            $<$<COMPILE_LANGUAGE:C,CXX>:/MP>         # MultiProcessorCompilation
            $<$<COMPILE_LANGUAGE:C,CXX>:/Zi>         # DebugInformationFormat, in Release too
            $<$<COMPILE_LANGUAGE:CXX>:/EHsc>         # ExceptionHandling Sync
            $<$<COMPILE_LANGUAGE:CXX>:/GR>           # RuntimeTypeInfo
            $<$<COMPILE_LANGUAGE:C,CXX>:/fp:precise> # preserve floating-point semantics
                $<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:/O2>
    )

    # WholeProgramOptimization, except in a 32-bit build by a compiler before 19.52. 19.51's x86 link-time code
    # generation dropped every store FFmpeg's av_buffer_alloc makes to the reference it returns, so the first video,
    # sound or HEIF decode wrote through an uninitialised pointer - while its x64 build, and 19.52's x86 build of the
    # same source, passed every test.
    set(DIFFRACTOR_WHOLE_PROGRAM ON)
    if (DIFFRACTOR_TARGET_ARCH STREQUAL "x86" AND CMAKE_C_COMPILER_VERSION VERSION_LESS 19.52)
        set(DIFFRACTOR_WHOLE_PROGRAM OFF)
        message(STATUS "MSVC ${CMAKE_C_COMPILER_VERSION}: x86 Release built without whole-program optimisation")
    endif ()
    if (DIFFRACTOR_WHOLE_PROGRAM)
        add_compile_options($<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:/GL>)
    endif ()

    # EnableEnhancedInstructionSet StreamingSIMDExtensions2. SSE2 is unconditional on x64, where
    # the switch is rejected rather than ignored, so it is only meaningful for the 32-bit build.
    # Language-guarded like the switches above: nasm reads /arch:SSE2 as a second input file and
    # fails with "more than one input file specified".
    #
    # This is the whole reason platform::has_avx2 exists: the baseline is SSE2 and anything above it
    # is dispatched at run time. Raising it here would pass every test on every machine that runs
    # tests and fault on the machines least able to say why.
    if (DIFFRACTOR_TARGET_ARCH STREQUAL "x86")
        add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/arch:SSE2>)
    endif ()

    # Optimization, InlineFunctionExpansion, BasicRuntimeChecks, ControlFlowGuard. Debug compiles the
    # guard's checks but does not link with /guard:cf, so they are inert there; Release does both.
    set(CMAKE_C_FLAGS_DEBUG "/Od /Ob0 /RTC1 /guard:cf /D_DEBUG")
    set(CMAKE_CXX_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG}")

    # Optimization MaxSpeed, InlineFunctionExpansion AnySuitable, OmitFramePointers,
    # WholeProgramOptimization, SupportJustMyCode false. The project's FavorSizeOrSpeed Size, /Os,
    # is not carried: beside /O2 it made cl favour small code everywhere - the code /O1 makes - and
    # Release favours speed, as every application in the workspace does (tools/build-divergence.txt).
    #
    # Control Flow Guard covers the libraries too: the decoders read files from anywhere, and an indirect
    # call through a corrupted pointer then ends the process. It needs the linker's /guard:cf below, which
    # writes the table of valid targets; without it the compiled checks do nothing.
    set(CMAKE_C_FLAGS_RELEASE "/Ob2 /Oy /JMC- /guard:cf /DNDEBUG")
    set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE}")

    # RelWithDebInfo compiles for speed with full inlining too: CMake's MSVC default downgrades
    # /O2's implied /Ob2 to /Ob1, which limits inlining to functions marked inline. Replace /Ob1
    # with /Ob2 in place (rather than appending, which triggers D9025) for C and C++ at top level
    # before any library is added.
    foreach (_diffractor_lang IN ITEMS C CXX)
        if (DEFINED CMAKE_${_diffractor_lang}_FLAGS_RELWITHDEBINFO)
            string(REGEX REPLACE "(^| )/Ob1( |$)" "\\1/Ob2\\2"
                    CMAKE_${_diffractor_lang}_FLAGS_RELWITHDEBINFO
                    "${CMAKE_${_diffractor_lang}_FLAGS_RELWITHDEBINFO}")
        endif ()

    endforeach ()

    # GenerateDebugInformation is true in both configurations: a release build without symbols
    # cannot be attributed to a cause when it crashes. See docs/crash.md.
    add_link_options(/DEBUG)

    # OptimizeReferences, EnableCOMDATFolding, LinkTimeCodeGeneration. SetChecksum is the /RELEASE
    # flag, and it writes the PE checksum an installer can verify. /guard:cf is the linker's half of
    # Release's ControlFlowGuard.
    #
    # Never /LTCG:incremental beside /guard:cf: it leaves functions a /GL unit takes from an assembled
    # object out of the guard's table, so calling one ends the process. It lost 795 of FFmpeg's, and
    # MPEG-4 video crashed. The cfg-targets test reads the table (docs/testing.md).
    set(_diffractor_ltcg "")
    if (DIFFRACTOR_WHOLE_PROGRAM)
        set(_diffractor_ltcg " /LTCG")
    endif ()
    foreach (kind EXE SHARED MODULE)
        set(CMAKE_${kind}_LINKER_FLAGS_RELEASE "/OPT:REF /OPT:ICF${_diffractor_ltcg} /guard:cf /RELEASE")
    endforeach ()
else ()
    # Guarded by language like the MSVC switches: nasm assembles some of the vendored SIMD, and it
    # reports a warning name it does not know rather than ignoring it.
    add_compile_options(
            $<$<COMPILE_LANGUAGE:C,CXX>:-Wall>
            $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-unknown-pragmas>
            $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-multichar>
    )
    if (CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        # GCC 13 makes this an error by default. Accessors such as ui::surface::orientation()
        # share a name with a type in the enclosing namespace, which is ill-formed by the letter
        # of the standard and accepted by every compiler; renaming them buys nothing.
        add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-Wno-changes-meaning>)
    endif ()

    # A Debug build checks what MSVC's Debug library checks - an index past the end, a clamp whose bounds have
    # crossed - as the Flatpak SDK's flags make the shipped build check it, where such a slip ends the process.
    add_compile_definitions($<$<CONFIG:Debug>:_GLIBCXX_ASSERTIONS>)
endif ()

# ExternalProject builds (notably FFmpeg) have independent compiler flags; these options instrument
# CMake targets and sibling libraries, not those external builds.
if (DIFFRACTOR_SANITIZE)
    if (MSVC)
        foreach (_lang IN ITEMS C CXX)
            string(REGEX REPLACE "/RTC[1csu]+" "" CMAKE_${_lang}_FLAGS_DEBUG "${CMAKE_${_lang}_FLAGS_DEBUG}")
        endforeach ()
        add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/fsanitize=address>)
        add_link_options(/INCREMENTAL:NO)
    elseif (CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        # Libraries report undefined behaviour and carry on: the corrupt-input sweeps reach undefined behaviour in
        # fetched code (LibRaw, libjxl), which is recorded, not fatal. diffractor_apply_app_policy makes the
        # application's own code fatal again, since its flags come after these.
        add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-fsanitize=address,undefined>
                $<$<COMPILE_LANGUAGE:C,CXX>:-fsanitize-recover=undefined>
                $<$<COMPILE_LANGUAGE:C,CXX>:-fno-omit-frame-pointer>)
        add_link_options(-fsanitize=address,undefined)
    elseif (CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-fsanitize=address>
                $<$<COMPILE_LANGUAGE:C,CXX>:-fno-omit-frame-pointer>)
        add_link_options(-fsanitize=address)
    else ()
        message(FATAL_ERROR "DIFFRACTOR_SANITIZE requires MSVC, GCC or Clang")
    endif ()
endif ()

# Diffractor's own code. Its warnings are dd's, set by dd_c_target (cmake/dd-c.cmake); what a build is for - the
# Store, a package that updates itself, Debug - is chosen by the app_build_*.c files CMakeLists.txt compiles.
function(diffractor_apply_app_policy target)
    # Application reports are fatal: a sanitizer run stops at the first undefined behaviour in Diffractor's own code.
    if (DIFFRACTOR_SANITIZE AND CMAKE_C_COMPILER_ID STREQUAL "GNU")
        target_compile_options(${target} PRIVATE $<$<COMPILE_LANGUAGE:C,CXX>:-fno-sanitize-recover=undefined>)
    endif ()

    if (MSVC)
        # A call with no prototype in sight, the wrong number of arguments or an incompatible pointer is an error
        # whatever DD_WERROR says, as other C17 compilers make it: MSVC's C only warns, and a pointer returned
        # through an undeclared function is cut to an int.
        target_compile_options(${target} PRIVATE
            $<$<COMPILE_LANGUAGE:C>:/we4013 /we4020 /we4024 /we4029 /we4047 /we4115 /we4133>)

        # CharacterSet Unicode: the Windows files call the wide entry points.
        target_compile_definitions(${target} PRIVATE UNICODE _UNICODE)

        # SubSystem Windows. The entry point is Diffractor's main in src/main.c, as it is on Linux; the explicit CRT
        # startup option keeps a Windows-subsystem program from looking for WinMain.
        set_target_properties(${target} PROPERTIES WIN32_EXECUTABLE ON)
        target_link_options(${target} PRIVATE /ENTRY:mainCRTStartup)

        # GenerateManifest false. platform_win_res.rc embeds platform_win.manifest itself, and a
        # linker-generated one collides with it rather than being ignored.
        target_link_options(${target} PRIVATE /MANIFEST:NO)
    endif ()

    # The binary links libpng, zlib, bzip2 and Brotli statically, and the FreeType, libcurl and GLib it links
    # dynamically name the same functions. GNU ld exports what a regular object defines and a shared library
    # references, so each of those libraries would bind to Diffractor's copy at run time, and libdecor's GTK plugin,
    # which brings GTK's own libpng into the process, is refused while "png_free" is defined twice. Nothing looks a
    # symbol up in the executable, so no archive exports one.
    if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_link_options(${target} PRIVATE LINKER:--exclude-libs,ALL)
    endif ()
endfunction()

# Vendored code. It is not ours to make warning-clean, and the noise would bury our own.
function(diffractor_apply_vendored_policy target)
    if (MSVC)
        # These libraries are C of an age that predates the secure CRT, and the .vcxproj files all
        # said so themselves.
        target_compile_options(${target} PRIVATE $<$<COMPILE_LANGUAGE:C,CXX>:/W0>)
        target_compile_definitions(${target} PRIVATE
                $<$<COMPILE_LANGUAGE:C,CXX>:_CRT_SECURE_NO_WARNINGS>
                $<$<COMPILE_LANGUAGE:C,CXX>:_CRT_NONSTDC_NO_WARNINGS>)
    else ()
        # Must not reach an assembler: there -w expects an argument and would swallow the next
        # define.
        target_compile_options(${target} PRIVATE
                $<$<COMPILE_LANGUAGE:C>:-w>
                $<$<COMPILE_LANGUAGE:CXX>:-w>)
    endif ()

    set_target_properties(${target} PROPERTIES POSITION_INDEPENDENT_CODE ON)
endfunction()
