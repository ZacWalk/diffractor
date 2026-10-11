# This file is part of the Diffractor photo and video organizer
# Copyright 2026  Zac Walker
#
# Purpose: The build of Diffractor, for every platform, and the only description of it. Diffractor is C17
# (dd's docs/c.md) on libdesktop's C API; the Visual Studio projects that remain useful for debugging and profiling
# are generated from here on demand.
#
# The source list is deliberately explicit rather than a glob, so that what is built is reviewable
# and a file cannot join the build by being dropped in a folder.
#
# Drive this through dd rather than by hand. On Windows x64 dd configures it with a preset from
# CMakePresets.json and builds it:
#
#   .\dd.ps1 debug           configure and build Debug, exe\diffractor64-d.exe
#   .\dd.ps1 test            build both configurations and run the tests registered at the end
#   .\dd.ps1 run             build Release and run it
#
# tools/dd.py builds what dd does not: the 32-bit and Store binaries, and Linux.

cmake_minimum_required(VERSION 3.22)

# Selecting the MSVC runtime by property rather than by editing flag strings needs this policy.
cmake_policy(SET CMP0091 NEW)

# C17 is Diffractor's language; C++ is enabled for the codecs libfiles and the vendored libraries build.
project(diffractor C CXX)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# The architecture being built FOR. CMAKE_SYSTEM_PROCESSOR answers for the host on Windows, so it
# cannot decide whether nasm applies or whether the 32-bit SSE2 switch is meaningful: a Win32 build
# on an x64 machine and an ARM64 build both read as AMD64. The generator platform is the answer for
# a Visual Studio generator; MSVC sets the compiler architecture id for Ninja.
if (MSVC AND CMAKE_VS_PLATFORM_NAME)
    set(_diffractor_arch "${CMAKE_VS_PLATFORM_NAME}")
elseif (MSVC AND CMAKE_CXX_COMPILER_ARCHITECTURE_ID)
    set(_diffractor_arch "${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}")
else ()
    set(_diffractor_arch "${CMAKE_SYSTEM_PROCESSOR}")
endif ()

string(TOLOWER "${_diffractor_arch}" _diffractor_arch)

if (_diffractor_arch MATCHES "^(x64|amd64|x86_64)$")
    set(DIFFRACTOR_TARGET_ARCH x64)
elseif (_diffractor_arch MATCHES "^(win32|x86|i[3-6]86)$")
    set(DIFFRACTOR_TARGET_ARCH x86)
elseif (_diffractor_arch MATCHES "^(arm64|aarch64)$")
    set(DIFFRACTOR_TARGET_ARCH arm64)
else ()
    set(DIFFRACTOR_TARGET_ARCH "${_diffractor_arch}")
endif ()

# The Store configuration. In app.vcxproj it is a third configuration whose every setting matches
# Release except one define, so it is an option over Release here rather than a configuration type
# that would have to restate all of them. WINSTORE disables application-owned updates.
option(DIFFRACTOR_WINSTORE "Build the Microsoft Store variant" OFF)
option(DIFFRACTOR_SANITIZE "Instrument C and C++ with AddressSanitizer (and UBSan on GCC, fatal in Diffractor's own code)" OFF)
option(DD_SIBLINGS "Build a dependency from the sibling checkout its declaration names, where one exists" ON)

if (NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug)
endif ()

list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dependencies.cmake")
include(DiffractorCompilerPolicy)
include(DiffractorDependency)
# dd's C settings for Diffractor's own code: C17, UTF-8, and its warnings, as errors unless DD_WERROR is off.
include(dd-c)

# FFmpeg's Windows build assembles its x86 SIMD with nasm, and libfiles' libjpeg-turbo, dav1d and libaom
# take the assembler enabled here. enable_language() only takes effect at directory scope, and the
# recipes are included from inside a function, so it happens here. Windows seldom has nasm on the
# path, so there the release cmake/dd-dependencies.json pins - libfiles' pin - is fetched.
#
# A build tree configured while tools/ carried a copy cached its path, and find_program does not
# look again for a cached result, even a missing one; nor does enable_language() look again for a
# compiler it recorded in the tree, so a recorded one that has gone is forgotten as well.
if (NASM_EXECUTABLE AND NOT EXISTS "${NASM_EXECUTABLE}")
    unset(NASM_EXECUTABLE CACHE)
endif ()

set(_nasm_recorded "${CMAKE_BINARY_DIR}/CMakeFiles/${CMAKE_VERSION}/CMakeASM_NASMCompiler.cmake")

if (EXISTS "${_nasm_recorded}")
    file(STRINGS "${_nasm_recorded}" _nasm_recorded_compiler REGEX "^set\\(CMAKE_ASM_NASM_COMPILER \"")

    if (_nasm_recorded_compiler MATCHES "\"([^\"]+)\"" AND NOT EXISTS "${CMAKE_MATCH_1}")
        file(REMOVE "${_nasm_recorded}")
    endif ()
endif ()

find_program(NASM_EXECUTABLE
        NAMES nasm
        DOC "The nasm assembler")

if (NOT NASM_EXECUTABLE AND CMAKE_HOST_WIN32 AND DIFFRACTOR_TARGET_ARCH MATCHES "^(x64|x86)$")
    include(DiffractorFetch)
    diffractor_fetch(nasm)
    set(NASM_EXECUTABLE "${nasm_SOURCE_DIR}/nasm.exe" CACHE FILEPATH "The nasm assembler" FORCE)
endif ()

if (NASM_EXECUTABLE AND DIFFRACTOR_TARGET_ARCH MATCHES "^(x64|x86)$")
    set(CMAKE_ASM_NASM_COMPILER "${NASM_EXECUTABLE}")
    enable_language(ASM_NASM)

    if (WIN32 AND DIFFRACTOR_TARGET_ARCH STREQUAL "x64")
        set(CMAKE_ASM_NASM_OBJECT_FORMAT win64)
    elseif (WIN32)
        set(CMAKE_ASM_NASM_OBJECT_FORMAT win32)
    elseif (DIFFRACTOR_TARGET_ARCH STREQUAL "x64")
        set(CMAKE_ASM_NASM_OBJECT_FORMAT elf64)
    else ()
        set(CMAKE_ASM_NASM_OBJECT_FORMAT elf32)
    endif ()
else ()
    message(STATUS "nasm not used for ${DIFFRACTOR_TARGET_ARCH}: the libraries that assemble their SIMD will not build")
endif ()

find_program(CCACHE_PROGRAM ccache)
if (CCACHE_PROGRAM AND NOT MSVC)
    set(CMAKE_C_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
    set(CMAKE_CXX_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
endif ()

# ---------------------------------------------------------------------------------------------
# Dependencies
#
# System packages are a bring-up convenience, not the shipped configuration: turn each off with
# -DDIFFRACTOR_SYSTEM_<NAME>=OFF once the vendored copy has a CMakeLists.txt. Everything here is
# OPTIONAL while the translation units that need it are still out of the build, so a missing
# package is reported rather than fatal.
# ---------------------------------------------------------------------------------------------

# Shared with ImageWalker and fetched rather than vendored: see cmake/DiffractorLibfiles.cmake. First,
# because it brings the zlib and libjpeg-turbo the libraries below link, and the DNG SDK's XMP backend
# links libfiles itself, and a dependency can only be stated on a target that already exists.
include(DiffractorLibfiles)

# zlib-ng, libpng, libwebp, libjpeg-turbo, libheif with libde265, dav1d and libaom, libjxl with Highway, Brotli
# and skcms, and LibRaw with Adobe's DNG SDK, come with libfiles, which fetches each release archive at its pinned SHA-256 -
# skcms, which has none, at its pinned commit - and builds it with the recipe this tree's vendored
# copy used: codec recipes live in libfiles. Named like the vendored libraries, so the link list and the codecs
# reach them the same way. The system packages are no substitute: the vendored zlib was zlib-ng, not
# zlib, and libfiles and the tests use the 12- and 16-bit APIs libjpeg-turbo added in 3.0, where
# Ubuntu 24.04 ships 2.1.5. dav1d is declared here, before FFmpeg, because FFmpeg's configure registers
# its libdav1d decoder only when it can already see the library.
add_library(diffractor::zlib ALIAS libfiles-zlib)
add_library(diffractor::png ALIAS libfiles-png)
add_library(diffractor::webp ALIAS libfiles-webp)
add_library(diffractor::jpeg ALIAS libfiles-jpeg)
add_library(diffractor::de265 ALIAS libfiles-de265)
add_library(diffractor::dav1d ALIAS libfiles-dav1d)
add_library(diffractor::aom ALIAS libfiles-aom)
add_library(diffractor::jxl ALIAS libfiles-jxl)
add_library(diffractor::highway ALIAS libfiles-highway)
add_library(diffractor::brotli ALIAS libfiles-brotli)
add_library(diffractor::skcms ALIAS libfiles-skcms)
add_library(diffractor::raw ALIAS libfiles-raw)
add_library(diffractor::dng ALIAS libfiles-dng)

# Every module below was imported from a .vcxproj, so each began life carrying only that project's
# Windows configuration. All of them now build under GCC too; what that took per library lives in
# cmake/vendored/<name>.local.cmake.
diffractor_dependency(sqlite PKG_CONFIG sqlite3 VENDORED_MODULE vendored/sqlite OPTIONAL)
diffractor_dependency(archive PKG_CONFIG libarchive VENDORED_MODULE vendored/archive OPTIONAL)

# The media libraries are libfiles' optional shared targets, also used by ImageWalker 3.0.
foreach(dependency IN ITEMS ffmpeg openmpt bzip2 lzma)
    if(NOT TARGET libfiles::${dependency})
        message(FATAL_ERROR "libfiles must provide its shared media targets (LIBFILES_MEDIA=ON): ${dependency}")
    endif()
endforeach()

# The foundation, OS services and desktop UI Diffractor is written in, fetched from libdesktop: see
# cmake/DiffractorLibdesktop.cmake.
include(DiffractorLibdesktop)

# The Commodore 64 emulator that plays SID tunes and runs disks, tapes, cartridges and programs, fetched from
# lib64: see cmake/DiffractorLib64.cmake.
include(DiffractorLib64)

# Codecs and utilities that gate a translation unit of their own.

# libheif decodes HEVC through FFmpeg, its FFmpeg decoder plugin built here from libfiles' libheif -
# libfiles does not take on FFmpeg - with the headers the vendored libheif compiled it with, and
# registered with libheif before the first decode (files_heif.cpp). diffractor::heif is libfiles'
# libheif, and diffractor::heif_ffmpeg that plugin.
include(DiffractorHeif)
diffractor_dependency(minizip VENDORED_MODULE vendored/minizip OPTIONAL)

# Face search: libmug finds faces and makes each a vector, both networks' weights compiled in, in C on its own kernels:
# see cmake/DiffractorLibmug.cmake. Not OPTIONAL: it needs nothing else, so every configuration can find faces.
include(DiffractorLibmug)

diffractor_report_dependencies()
# ---------------------------------------------------------------------------------------------
# Sources
# ---------------------------------------------------------------------------------------------

# Diffractor's own C, the same on every system. Code that is one system's alone sits in the fenced
# platform_<system>_*.c files below; nothing else has an #if.
set(DIFFRACTOR_SOURCES
        src/app.c
        src/app_command_line.c
        src/app_command_status.c
        src/app_commands.c
        src/app_crash_report.c
        src/app_dialogs.c
    src/app_info_bubble.c
        src/app_dup_report.c
        src/app_gen_docs.c
        src/app_import_batch.c
        src/app_match.c
        src/app_mcp.c
        src/app_mcp_faces.c
        src/app_mcp_tools.c
        src/app_mcp_ui.c
        src/app_movie_batch.c
        src/app_perf.c
        src/app_record.c
        src/app_resources.c
        src/app_search.c
        src/app_settings.c
        src/app_sidebar.c
        src/app_text.c
        src/app_text_english.c
        src/app_toolbar.c
        src/app_tutorial.c
        src/app_util.c
        src/app_validate_po.c
        src/app_version.c
        src/app_workers.c
        src/av_deinterlace.c
        src/av_format.c
        src/av_format_convert.c
        src/av_movie_writer.c
        src/av_pcm.c
        src/av_player.c
        src/av_sid.c
        src/av_subtitle.c
        src/av_tracker.c
        src/av_visualizer.c
        src/crypto.c
        src/crypto_md5.c
        src/crypto_sha.c
        src/df_base.c
        src/files.c
        src/files_c64.c
        src/files_heif.c
        src/files_jxl.c
        src/files_raw.c
        src/files_update.c
        src/media_edit.c
        src/metadata.c
        src/model.c
        src/model_bulk_change.c
        src/model_dates.c
        src/model_db.c
        src/model_db_faces.c
        src/model_db_pack.c
        src/model_display.c
        src/model_document.c
        src/model_explore.c
        src/model_faces.c
        src/model_faces_book.c
        src/model_faces_groups.c
        src/model_faces_search.c
        src/model_index.c
        src/model_index_duplicates.c
        src/model_index_scan.c
        src/model_index_summary.c
        src/model_items.c
        src/model_location.c
        src/model_locations.c
        src/model_movie.c
        src/model_postings.c
        src/model_property.c
        src/model_related.c
        src/model_search.c
        src/model_search_index.c
        src/model_selection.c
        src/model_tags.c
        src/model_tile_cache.c
        src/model_tokenizer.c
        src/model_visits.c
        src/model_zoom.c
        src/platform_media_shell.c
        src/render_globe.c
        src/ui_c64.c
        src/ui_controllers.c
        src/ui_controls.c
        src/ui_dialog.c
        src/ui_document.c
        src/ui_elements.c
        src/ui_globe.c
        src/ui_map_common.c
        src/ui_music.c
        src/ui_panorama.c
        src/ui_plasma.c
        src/ui_sid.c
        src/ui_tracker.c
        src/ui_view.c
        src/util_crash_files_db.c
        src/util_interfaces.c
        src/util_kdtree.c
        src/util_spell.c
        src/util_text.c
        src/util_top.c
        src/util_zip.c
        src/view_batch.c
        src/view_edit.c
        src/view_explore.c
        src/view_faces.c
        src/view_faces_actions.c
        src/view_import.c
        src/view_items.c
        src/view_list.c
        src/view_locate.c
        src/view_map.c
        src/view_media.c
        src/view_movie.c
        src/view_movie_audio.c
        src/view_options.c
        src/view_rename.c
        src/view_selector.c
        src/view_sync.c
        src/view_tag_review.c
        src/view_tags.c
)

# The test program's own code: the suite, its fixtures and its runner, in tests/ (docs/testing.md). None of it is
# part of the application, which the test program links whole.
set(DIFFRACTOR_TEST_SOURCES
        tests/test_app.c
        tests/test_app_2.c
        tests/test_app_3.c
        tests/test_av.c
        tests/test_av_2.c
        tests/test_faces.c
        tests/test_faces_2.c
        tests/test_files.c
        tests/test_files_2.c
        tests/test_fixtures.c
        tests/test_index.c
        tests/test_index_2.c
        tests/test_leaks.c
        tests/test_locations.c
        tests/test_main.c
        tests/test_media_edit.c
        tests/test_metadata.c
        tests/test_movie.c
        tests/test_render.c
        tests/test_runner.c
        tests/test_search.c
        tests/test_text.c
        tests/test_util.c
        tests/test_view.c
        tests/test_view_2.c
        tests/test_view_3.c
)

# What a build is for is chosen by the files it compiles rather than by defines (app_version.h): the Store and the
# packages that update themselves - a Linux build, a Flatpak - leave out the application's own updates, and a Debug
# build its debug-only commands.
if (DIFFRACTOR_WINSTORE)
    set(_diffractor_build_kind src/app_build_store.c)
elseif (NOT WIN32)
    set(_diffractor_build_kind src/app_build_package.c)
else ()
    set(_diffractor_build_kind src/app_build_desktop.c)
endif ()
list(APPEND DIFFRACTOR_SOURCES
        ${_diffractor_build_kind}
        "$<IF:$<CONFIG:Debug>,${PROJECT_SOURCE_DIR}/src/app_build_debug.c,${PROJECT_SOURCE_DIR}/src/app_build_release.c>")

if (WIN32)
    set(DIFFRACTOR_PLATFORM_SOURCES
            src/platform_win_av.c
            src/platform_win_media_shell.c
            src/platform_win_movie_writer.c
            src/platform_win_portable_devices.c
            src/platform_win_record.c
    )
    set(DIFFRACTOR_TEST_PLATFORM_SOURCES
            tests/test_platform_win.c
            tests/test_runner_win.c
    )
elseif (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(DIFFRACTOR_PLATFORM_SOURCES
            src/platform_linux_app.c
            src/platform_linux_media_shell.c
            src/platform_linux_mtp.c
            src/platform_linux_mtp_libmtp.c
    )
    set(DIFFRACTOR_TEST_PLATFORM_SOURCES
            tests/test_platform_linux.c
            tests/test_platform_linux_mtp.c
            tests/test_runner_linux.c
    )
else ()
    message(FATAL_ERROR "Diffractor builds on Windows and Linux.")
endif ()

# The application's own assets are registered with libdesktop before main runs and read by name.
set(_diffractor_embed_inputs
        "${PROJECT_SOURCE_DIR}/src/Res/create_tables.sql"
        "${PROJECT_SOURCE_DIR}/src/Res/map-hires.png"
        "${PROJECT_SOURCE_DIR}/src/Res/FluentSystemIcons-Resizable.ttf"
        "${PROJECT_SOURCE_DIR}/src/Res/app-icon.bmp")
set(_diffractor_embed_names sql map_png icon_font app-icon.bmp)
file(MAKE_DIRECTORY "${PROJECT_BINARY_DIR}/generated")
set(_diffractor_embedded "${PROJECT_BINARY_DIR}/generated/diffractor_resources.c")
add_custom_command(
        OUTPUT "${_diffractor_embedded}"
        COMMAND "${CMAKE_COMMAND}"
                "-DOUTPUT=${_diffractor_embedded}"
                "-DINPUTS=${_diffractor_embed_inputs}"
                "-DNAMES=${_diffractor_embed_names}"
                -P "${LIBDESKTOP_CMAKE_DIR}/embed_resources.cmake"
        DEPENDS ${_diffractor_embed_inputs} "${LIBDESKTOP_CMAKE_DIR}/embed_resources.cmake"
        COMMENT "Embedding Diffractor resources"
        VERBATIM)

# The face tests run the detector over libfacedetection's own sample photographs, read from the archive libmug
# fetched, so that this repository keeps no photograph of a person. Where that archive is, is written into a
# generated file rather than a define.
FetchContent_GetProperties(facedetection SOURCE_DIR _facedetection_source_dir)
set(_diffractor_test_paths "${PROJECT_BINARY_DIR}/generated/test_paths.c")
file(CONFIGURE OUTPUT "${_diffractor_test_paths}" CONTENT [=[
// Generated by CMakeLists.txt. Do not edit.

#include "test_fixtures.h"

dd_string df_test_facedetection_folder(dd_slice_u8 out)
{
	static const char folder[] = "@_facedetection_source_dir@";
	const size_t len = sizeof folder - 1;
	if (out.len < len)
	{
		return dd_string_make(NULL, 0);
	}
	memcpy(out.p, folder, len);
	return dd_string_make(out.p, len);
}
]=] @ONLY)

# The application's code, compiled once for the two programs linked from it: Diffractor, whose entry point is
# src/main.c, and its test program, whose entry point and suite are tests/'s. The embedded resources and the
# resource script are each program's own.
add_library(diffractor_code OBJECT ${DIFFRACTOR_SOURCES} ${DIFFRACTOR_PLATFORM_SOURCES})
add_executable(diffractor src/main.c "${_diffractor_embedded}")
add_executable(diffractor_tests
        ${DIFFRACTOR_TEST_SOURCES}
        ${DIFFRACTOR_TEST_PLATFORM_SOURCES}
        "${_diffractor_embedded}"
        "${_diffractor_test_paths}"
)
set(_diffractor_targets diffractor_code diffractor diffractor_tests)
set(_diffractor_programs diffractor diffractor_tests)

foreach (_target IN LISTS _diffractor_targets)
    dd_c_target(${_target})
    if (DIFFRACTOR_SANITIZE AND NOT MSVC)
        # The sanitizers' red zones enlarge every frame; the ordinary builds enforce dd's limit.
        target_compile_options(${_target} PRIVATE -Wno-frame-larger-than)
    endif ()
    target_include_directories(${_target} PRIVATE src include)
endforeach ()
target_include_directories(diffractor_tests PRIVATE tests)
target_link_libraries(diffractor PRIVATE diffractor_code)
target_link_libraries(diffractor_tests PRIVATE diffractor_code)

if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set_property(SOURCE src/platform_linux_media_shell.c tests/test_platform_linux.c tests/test_runner_linux.c
            APPEND PROPERTY COMPILE_DEFINITIONS _POSIX_C_SOURCE=200809L)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(LIBMTP REQUIRED IMPORTED_TARGET GLOBAL libmtp)
    foreach (_target IN LISTS _diffractor_targets)
        target_link_libraries(${_target} PRIVATE PkgConfig::LIBMTP)
    endforeach ()
    include(DiffractorLinuxInstall)
endif ()

# The resource script carries Diffractor's icon, manifest and version. Libdesktop's assets are embedded in its
# libraries.
if (WIN32)
    # The .rc embeds these by name, and the generator only tracks the .rc itself: editing one of them
    # otherwise leaves the compiled resource stale and the binary silently running the old copy.
    file(GLOB _rc_embedded_resources CONFIGURE_DEPENDS
            "${PROJECT_SOURCE_DIR}/src/Res/*.ico"
            "${PROJECT_SOURCE_DIR}/src/platform_win.manifest")

    set_source_files_properties("${PROJECT_SOURCE_DIR}/src/platform_win_res.rc"
            PROPERTIES OBJECT_DEPENDS "${_rc_embedded_resources}")

    # The test program runs under the same manifest - its code page, its DPI awareness - as the application.
    foreach (_target IN LISTS _diffractor_programs)
        target_sources(${_target} PRIVATE src/platform_win_res.rc)
    endforeach ()
endif ()

# Every resolved dependency is named here rather than relying on one library to pull in another.
# These are static archives, and the support libraries have no translation unit of their own that
# would otherwise put them on the line.
set(DIFFRACTOR_LINK_DEPENDENCIES "")

foreach (dep IN ITEMS
        zlib png jpeg sqlite webp archive
        heif heif_ffmpeg jxl raw minizip
        de265 dav1d aom dng
        brotli highway skcms)
    if (TARGET diffractor::${dep})
        list(APPEND DIFFRACTOR_LINK_DEPENDENCIES diffractor::${dep})
    endif ()
endforeach ()

list(APPEND DIFFRACTOR_LINK_DEPENDENCIES libfiles::libfiles libfiles::png
        libfiles::ffmpeg libfiles::openmpt libfiles::bzip2 libfiles::lzma
        libdesktop::ui libdesktop::web libdesktop::platform libdesktop::draw libdesktop::draw_native
        libdesktop::text libdesktop::sys libdesktop::base
        lib64::host lib64::sid lib64::roms lib64::lib64 libmug::libmug)

# The system's own libraries Diffractor's Windows files call: Media Foundation writes movies
# (platform_win_movie_writer.c), Direct3D 11 and DXGI make the video decoder's device on the GPU that draws
# (platform_win_av.c), and the Portable Devices API reads cameras and phones (platform_win_portable_devices.c).
if (WIN32)
    list(APPEND DIFFRACTOR_LINK_DEPENDENCIES mfplat mfreadwrite mfuuid d3d11 dxgi PortableDeviceGuids)
endif ()

if (MSVC OR APPLE)
    # MSVC's link.exe and Apple's ld64 resolve circular archive references without --start-group/--end-group.
    foreach (_target IN LISTS _diffractor_targets)
        target_link_libraries(${_target} PRIVATE ${DIFFRACTOR_LINK_DEPENDENCIES})
    endforeach ()
else ()
    # The application's code takes only the libraries' headers and definitions from these; the programs link them.
    target_link_libraries(diffractor_code PRIVATE ${DIFFRACTOR_LINK_DEPENDENCIES})

    # These archives genuinely reference each other in both directions -- dng calls into jxl, raw
    # into dng and jpeg, heif into jpeg, de265, dav1d and aom -- and GNU ld reads each archive once, in
    # order, so a reference that points backwards along the line goes unresolved. MSVC's linker
    # does not care about order, which is why one flat list was ever enough.
    # FFmpeg's Unix interface supplies its own archive rescan group.
    set(_after_group "")
    if (TARGET libfiles::ffmpeg)
        list(REMOVE_ITEM DIFFRACTOR_LINK_DEPENDENCIES libfiles::ffmpeg)
        set(_after_group libfiles::ffmpeg)
    endif ()
    # libfiles brings in TIFF through an interface target outside the group. Its zlib must follow both.
    if (TARGET libfiles::tiff)
        list(REMOVE_ITEM DIFFRACTOR_LINK_DEPENDENCIES diffractor::zlib)
        list(APPEND _after_group diffractor::zlib)
    endif ()
    list(JOIN DIFFRACTOR_LINK_DEPENDENCIES "," _link_group)
    foreach (_target IN LISTS _diffractor_programs)
        target_link_libraries(${_target} PRIVATE "$<LINK_GROUP:RESCAN,${_link_group}>" ${_after_group})
    endforeach ()
endif ()

find_package(Threads REQUIRED)

foreach (_target IN LISTS _diffractor_targets)
    diffractor_apply_app_policy(${_target})
    target_link_libraries(${_target} PRIVATE Threads::Threads)
endforeach ()

# Fixtures and catalogs are read from the folder holding the running binary, which is the install
# layout on both platforms and exe/ in this tree.
#
# On Windows the binary goes there, under the name the rest of the toolchain expects: dd.ps1,
# tools/diffractor.ps1, installer/diff.nsi, the MSIX staging and the symbol store all name
# diffractor64, diffractor32 or diffractor rather than asking the build what it produced. Elsewhere
# the binary stays in the build directory and the runtime files are linked beside it, because a
# directory symlink on Windows needs a privilege an ordinary build does not have.
if (WIN32)
    if (DIFFRACTOR_TARGET_ARCH STREQUAL "x64")
        set(_diffractor_stem diffractor64)
    elseif (DIFFRACTOR_TARGET_ARCH STREQUAL "x86")
        set(_diffractor_stem diffractor32)
    else ()
        set(_diffractor_stem diffractor-arm64)
    endif ()

    # The Store package ships one binary called diffractor.exe, whatever it was built from.
    if (DIFFRACTOR_WINSTORE AND NOT DIFFRACTOR_TARGET_ARCH STREQUAL "arm64")
        set(_diffractor_stem diffractor)
    endif ()

    set_target_properties(diffractor PROPERTIES
            OUTPUT_NAME "${_diffractor_stem}"
            OUTPUT_NAME_DEBUG "${_diffractor_stem}-d"
            PDB_NAME "${_diffractor_stem}"
            PDB_NAME_DEBUG "${_diffractor_stem}-d")
    # The test program sits beside the application, reading the same fixtures, and is never packaged: the installer,
    # the zip and the Store package name the application's binary alone.
    set_target_properties(diffractor_tests PROPERTIES
            OUTPUT_NAME "${_diffractor_stem}-tests"
            OUTPUT_NAME_DEBUG "${_diffractor_stem}-tests-d"
            PDB_NAME "${_diffractor_stem}-tests"
            PDB_NAME_DEBUG "${_diffractor_stem}-tests-d")
    if (DIFFRACTOR_SANITIZE)
        # Windows fixtures live beside exe/; give this build unique names without overwriting Debug.
        set_target_properties(diffractor PROPERTIES
                OUTPUT_NAME_DEBUG "${_diffractor_stem}-asan-d"
                PDB_NAME_DEBUG "${_diffractor_stem}-asan-d")
        set_target_properties(diffractor_tests PROPERTIES
                OUTPUT_NAME_DEBUG "${_diffractor_stem}-tests-asan-d"
                PDB_NAME_DEBUG "${_diffractor_stem}-tests-asan-d")
    endif ()

    # Stated per configuration as well as once, or a multi-config generator appends Debug/ or
    # Release/ to the directory and nothing downstream finds the binary.
    foreach (_dir_property RUNTIME_OUTPUT_DIRECTORY PDB_OUTPUT_DIRECTORY)
        set_target_properties(${_diffractor_programs} PROPERTIES
                ${_dir_property} "${PROJECT_SOURCE_DIR}/exe"
                ${_dir_property}_DEBUG "${PROJECT_SOURCE_DIR}/exe"
                ${_dir_property}_RELEASE "${PROJECT_SOURCE_DIR}/exe"
                ${_dir_property}_RELWITHDEBINFO "${PROJECT_SOURCE_DIR}/exe"
                ${_dir_property}_MINSIZEREL "${PROJECT_SOURCE_DIR}/exe")
    endforeach ()
else ()
    set_target_properties(diffractor_tests PROPERTIES OUTPUT_NAME diffractor-tests)
    # Linked rather than copied: exe/test alone is around 100 MB, and a copy would go stale the
    # moment a fixture changed. Without this every fixture test fails on a missing file rather than
    # on its subject.
    foreach (_runtime_entry IN ITEMS
            test
            test-formats
            test-generated
            languages
            location-countries.txt
            location-places.txt
            location-states.txt)
        set(_runtime_link "${CMAKE_CURRENT_BINARY_DIR}/${_runtime_entry}")

        if (NOT IS_SYMLINK "${_runtime_link}" AND NOT EXISTS "${_runtime_link}")
            file(CREATE_LINK "${CMAKE_CURRENT_SOURCE_DIR}/exe/${_runtime_entry}" "${_runtime_link}"
                    RESULT _runtime_link_result SYMBOLIC)

            if (NOT _runtime_link_result EQUAL 0)
                message(WARNING "Could not stage exe/${_runtime_entry}: ${_runtime_link_result}")
            endif ()
        endif ()
    endforeach ()
endif ()

# ---------------------------------------------------------------------------------------------
# Tests
#
# What `dd test` runs, through CTest (docs/testing.md). Every check is labelled diffractor
# and headless, since none shows a window; the test program's suite and the translation validator
# are unit as well. The Linux agent check uses an isolated X server so even native popups stay offscreen.
# ---------------------------------------------------------------------------------------------

include(CTest)

function(diffractor_add_check NAME LABELS TIMEOUT)
    add_test(NAME diffractor.${NAME} COMMAND ${ARGN})
    set_tests_properties(diffractor.${NAME} PROPERTIES
            LABELS "${LABELS}"
            TIMEOUT ${TIMEOUT}
            WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
endfunction()

# The suite takes a quarter of an hour in Debug, which is why dd's Debug test preset leaves it out.
if (DIFFRACTOR_SANITIZE)
    set(_suite_timeout 7200)
elseif (CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(_suite_timeout 2400)
else ()
    set(_suite_timeout 900)
endif ()

if (BUILD_TESTING)
    # The vendored dd.h and dd_test.h are dd's own (cmake/dd-h.cmake).
    add_test(NAME diffractor.dd-h COMMAND "${CMAKE_COMMAND}" "-DROOT=${PROJECT_SOURCE_DIR}"
            -P "${PROJECT_SOURCE_DIR}/cmake/dd-h.cmake")
    set_tests_properties(diffractor.dd-h PROPERTIES LABELS "diffractor;headless;unit" TIMEOUT 60)

    # dd's allocation-site test: only the base (df_base.c) and dd_test.h call the C runtime's allocator - and two files
    # that give back what a library allocated with it, as its contract says: libmtp's strings
    # (platform_linux_mtp_libmtp.c) and the buffer libjpeg's jpeg_mem_dest grows (tests/test_files.c).
    add_test(NAME diffractor.alloc-sites COMMAND "${CMAKE_COMMAND}" "-DROOT=${PROJECT_SOURCE_DIR}"
            "-DDIRS=src;include;tests"
            "-DALLOWED=src/df_base.c;tests/dd_test.h;src/platform_linux_mtp_libmtp.c;tests/test_files.c"
            -P "${PROJECT_SOURCE_DIR}/cmake/alloc-sites.cmake")
    set_tests_properties(diffractor.alloc-sites PROPERTIES LABELS "diffractor;headless;unit" TIMEOUT 60
            PASS_REGULAR_EXPRESSION "alloc-sites: [1-9][0-9]* C files checked, none allocates outside the base")

    # libdesktop's check of the session any of its applications serves: started with -mcp, its tools, windows and
    # views listed, a snapshot read and a screenshot decoded, without indexing the user's media.
    set(_agent_collection "${CMAKE_CURRENT_BINARY_DIR}/agent-collection")
    file(MAKE_DIRECTORY "${_agent_collection}")
    libdesktop_add_agent_test(diffractor NAME diffractor.agent
            ARGS "-profile:${CMAKE_CURRENT_BINARY_DIR}/agent-profile" "-collection:${_agent_collection}"
            LABELS diffractor headless TIMEOUT 300)
endif ()

if (BUILD_TESTING AND NOT WIN32)
    diffractor_add_check(unit "diffractor;headless;unit" ${_suite_timeout} "$<TARGET_FILE:diffractor_tests>")
    if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
        set_tests_properties(diffractor.unit PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=offscreen")
        find_program(DIFFRACTOR_XVFB_RUN NAMES xvfb-run)
        find_program(DIFFRACTOR_XAUTH NAMES xauth)
        find_package(Python3 COMPONENTS Interpreter)
        set(_linux_checks diffractor.agent diffractor.unit)
        if (DIFFRACTOR_XVFB_RUN AND DIFFRACTOR_XAUTH AND Python3_Interpreter_FOUND)
            diffractor_add_check(agent-session "diffractor;headless" 900
                    "${DIFFRACTOR_XVFB_RUN}" -a "${Python3_EXECUTABLE}" -B
                    "${PROJECT_SOURCE_DIR}/tools/test_mcp_session.py" "$<TARGET_FILE:diffractor>"
                    "${libdesktop_SOURCE_DIR}/tools")
            set_tests_properties(diffractor.agent-session PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=x11")
            list(APPEND _linux_checks diffractor.agent-session)
        else ()
            message(WARNING "The Linux agent-session check needs xvfb-run, xauth and Python 3; it is not registered")
        endif ()
        if (DIFFRACTOR_SANITIZE)
            set_tests_properties(${_linux_checks} PROPERTIES ENVIRONMENT_MODIFICATION
                    "LSAN_OPTIONS=string_append::suppressions=${PROJECT_SOURCE_DIR}/tools/lsan-linux.supp")
        endif ()
    endif ()
elseif (BUILD_TESTING)
    diffractor_add_check(unit "diffractor;headless;unit" ${_suite_timeout} "$<TARGET_FILE:diffractor_tests>")
    diffractor_add_check(validate-po "diffractor;headless;unit" 120 "$<TARGET_FILE:diffractor>" /validate-po)

    # The repository lint, the release tools' symbol-store handling and the project commands' wiring:
    # none builds or starts the application.
    find_program(DIFFRACTOR_PWSH NAMES pwsh DOC "PowerShell 7, which runs the repository's own checks")

    if (DIFFRACTOR_PWSH)
        set(_pwsh "${DIFFRACTOR_PWSH}" -NoProfile -NonInteractive -File)
        diffractor_add_check(lint "diffractor;headless" 300 ${_pwsh} "${PROJECT_SOURCE_DIR}/tools/lint_repo.ps1")
        diffractor_add_check(release-tools "diffractor;headless" 120
                ${_pwsh} "${PROJECT_SOURCE_DIR}/tools/test_release_tools.ps1")
        diffractor_add_check(headless-cli "diffractor;headless" 120
                ${_pwsh} "${PROJECT_SOURCE_DIR}/tools/test_headless_cli.ps1")
    else ()
        message(WARNING "pwsh was not found, so the lint and the script checks are not registered as tests")
    endif ()

    find_package(Python3 COMPONENTS Interpreter)

    if (Python3_Interpreter_FOUND)
        set(_python "${Python3_EXECUTABLE}" -B)
        diffractor_add_check(translation-checker "diffractor;headless" 120
                ${_python} -m unittest discover -s "${PROJECT_SOURCE_DIR}/tools" -p test_check_translations.py)
        diffractor_add_check(build-backend "diffractor;headless" 120
                ${_python} -m unittest discover -s "${PROJECT_SOURCE_DIR}/tools" -p test_dd_headless.py)
        # The Windows 7 import check's own proof, on canned dumpbin listings; the check itself is run by hand.
        diffractor_add_check(windows7-imports "diffractor;headless" 120
                ${_python} -m unittest discover -s "${PROJECT_SOURCE_DIR}/tools" -p test_check_windows7_imports.py)
        diffractor_add_check(translations "diffractor;headless" 120
                ${_python} "${PROJECT_SOURCE_DIR}/tools/check_translations.py")
        # An agent session driven end to end over its pipes, as an MCP client drives one (docs/mcp.md).
        diffractor_add_check(agent-session "diffractor;headless" 300
                ${_python} "${PROJECT_SOURCE_DIR}/tools/test_mcp_session.py" "$<TARGET_FILE:diffractor>"
                "${libdesktop_SOURCE_DIR}/tools")
        # Only Release links with /guard:cf, and the check reads x64 programs only.
        if (CMAKE_BUILD_TYPE STREQUAL "Release" AND DIFFRACTOR_TARGET_ARCH STREQUAL "x64")
            diffractor_add_check(cfg-targets "diffractor;headless" 120
                    ${_python} "${PROJECT_SOURCE_DIR}/tools/check_cfg_targets.py" "$<TARGET_FILE:diffractor>")
        endif ()
    else ()
        message(WARNING "Python 3 was not found, so the checks written in Python are not registered as tests")
    endif ()

    if (DIFFRACTOR_SANITIZE)
        # Quoted, for the drive's colon would end the option.
        foreach (_check IN ITEMS unit agent agent-session)
            if (TEST diffractor.${_check})
                set_tests_properties(diffractor.${_check} PROPERTIES ENVIRONMENT_MODIFICATION
                        "ASAN_OPTIONS=string_append::suppressions='${PROJECT_SOURCE_DIR}/tools/asan-windows.supp'")
            endif ()
        endforeach ()
    endif ()
endif ()
