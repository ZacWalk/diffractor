# This file is part of the Diffractor photo and video organizer
# Copyright 2026  Zac Walker
#
# Purpose: What a Linux package of Diffractor installs and where, and the launcher a local build writes beside its
# binary. A distribution package and the Flatpak in packaging/flatpak, which installs to /app, share these rules.
#
# Diffractor reads its catalogs, dictionaries and place data from the folder of the running binary
# (platform::known_folder::running_app_folder, from /proc/self/exe), so they install beside it in lib/diffractor, and
# bin/diffractor is a link to it: the kernel answers /proc/self/exe with the link's target.

include_guard(GLOBAL)

# The window's application ID, which Wayland and X11 find the launcher and its icon by: also the launcher's, the
# AppStream metadata's and the icons' file names. src/app.cpp sets the same one, and the Flatpak manifest names it.
set(DIFFRACTOR_APP_ID com.diffractor.Diffractor)
set(_app_dir lib/diffractor)
set(_launcher_template "${CMAKE_CURRENT_SOURCE_DIR}/packaging/linux/${DIFFRACTOR_APP_ID}.desktop.in")

# One launcher, two sets of values. The local build's names its binary and icon by path, so a copy in
# $XDG_DATA_HOME/applications finds them where they are; the installed one names them as a package puts them.
set(DIFFRACTOR_DESKTOP_EXEC "\"$<TARGET_FILE:diffractor>\"")
set(DIFFRACTOR_DESKTOP_ICON "${CMAKE_CURRENT_SOURCE_DIR}/src/Res/app.png")
configure_file("${_launcher_template}" "${CMAKE_CURRENT_BINARY_DIR}/launcher/${DIFFRACTOR_APP_ID}.desktop.in" @ONLY)
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/${DIFFRACTOR_APP_ID}.desktop"
        INPUT "${CMAKE_CURRENT_BINARY_DIR}/launcher/${DIFFRACTOR_APP_ID}.desktop.in")

set(DIFFRACTOR_DESKTOP_EXEC diffractor)
set(DIFFRACTOR_DESKTOP_ICON "${DIFFRACTOR_APP_ID}")
configure_file("${_launcher_template}" "${CMAKE_CURRENT_BINARY_DIR}/install/${DIFFRACTOR_APP_ID}.desktop" @ONLY)

install(TARGETS diffractor RUNTIME DESTINATION ${_app_dir})
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/exe/languages" "${CMAKE_CURRENT_SOURCE_DIR}/exe/dictionaries"
        DESTINATION ${_app_dir})
install(FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/exe/location-countries.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/exe/location-places.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/exe/location-states.txt"
        DESTINATION ${_app_dir})

# Relative, so a staged tree (DESTDIR) and a prefix that is moved afterwards both keep a working link.
install(CODE "
    file(MAKE_DIRECTORY \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/bin\")
    file(CREATE_LINK \"../${_app_dir}/diffractor\" \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/bin/diffractor\" SYMBOLIC)
")

install(FILES "${CMAKE_CURRENT_BINARY_DIR}/install/${DIFFRACTOR_APP_ID}.desktop" DESTINATION share/applications)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/packaging/linux/${DIFFRACTOR_APP_ID}.metainfo.xml"
        DESTINATION share/metainfo)

# tools/generate_icon.py draws these from the same vectors as the Windows icon, and its --check keeps them current;
# the 512 is src/Res/app.png itself.
foreach (_size IN ITEMS 64 128 256)
    install(FILES
            "${CMAKE_CURRENT_SOURCE_DIR}/packaging/linux/icons/hicolor/${_size}x${_size}/apps/${DIFFRACTOR_APP_ID}.png"
            DESTINATION share/icons/hicolor/${_size}x${_size}/apps)
endforeach ()

install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/src/Res/app.png"
        DESTINATION share/icons/hicolor/512x512/apps RENAME ${DIFFRACTOR_APP_ID}.png)

# The licence texts every release package carries beside the binary, under the names tools/diffractor.ps1
# gives them: the binary links LGPL libraries statically, and libaom, the libfacedetection weights and SFace ask
# for theirs (README).
set(_licence_dir share/licenses/${DIFFRACTOR_APP_ID})
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE" DESTINATION ${_licence_dir} RENAME LICENSE.txt)

foreach (_licence IN ITEMS
        LGPL-3.0.txt:COPYING.LGPLv3.txt
        GPL-3.0.txt:COPYING.GPLv3.txt
        LGPL-2.1.txt:COPYING.LGPLv2.1.txt
        libaom-BSD-2-Clause.txt:LICENSE.libaom.txt
        libtiff.txt:LICENSE.libtiff.txt
        X3F.txt:LICENSE.X3F.txt
        AOM-Patent-License-1.0.txt:PATENTS.libaom.txt
        libfacedetection-BSD-3-Clause.txt:LICENSE.libfacedetection.txt
        Apache-2.0.txt:LICENSE.sface.txt)
    string(REPLACE ":" ";" _licence "${_licence}")
    list(GET _licence 0 _licence_file)
    list(GET _licence 1 _licence_name)
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/licences/${_licence_file}" DESTINATION ${_licence_dir}
            RENAME ${_licence_name})
endforeach ()
