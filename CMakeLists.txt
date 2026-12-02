cmake_minimum_required(VERSION 3.20)
project(unspike CXX RC)

# unspike - user-mode ARM (armhf) Linux runner for Windows: dynarmic for the CPU,
# Linux syscalls translated to Win32. No WSL, no VM.
#
# External sources are NOT vendored in this repo:
#   -DS2_DYNARMIC_DIR=<dynarmic checkout>   (Vita3K/dynarmic, 0BSD)
#   -DBoost_INCLUDE_DIR=<boost headers>     (Boost Software License, headers only)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(S2_DYNARMIC_DIR "" CACHE PATH "Path to a dynarmic source checkout")
if(NOT EXISTS "${S2_DYNARMIC_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "Set S2_DYNARMIC_DIR to a dynarmic checkout")
endif()

set(DYNARMIC_TESTS OFF CACHE BOOL "" FORCE)
set(DYNARMIC_USE_BUNDLED_EXTERNALS ON CACHE BOOL "" FORCE)
set(DYNARMIC_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
set(DYNARMIC_FRONTENDS "A32" CACHE STRING "" FORCE)
add_subdirectory(${S2_DYNARMIC_DIR} dynarmic EXCLUDE_FROM_ALL)

add_executable(unspike
    src/main.cpp
    src/memory.cpp
    src/vfs.cpp
    src/lowerfs.cpp
    src/proc.cpp
    src/timer.cpp
    src/loader.cpp
    src/cpu.cpp
    src/syscall.cpp
    src/util.cpp
    src/display.cpp src/input.cpp
    src/video.cpp
    src/audio.cpp
    src/unspike.rc
)
target_include_directories(unspike PRIVATE src)
target_link_libraries(unspike PRIVATE dynarmic Synchronization dbghelp onecore mfplat mfreadwrite mfuuid shlwapi propsys ole32 windowscodecs)
if(MSVC)
    target_compile_options(unspike PRIVATE /W3 /EHsc /permissive- /utf-8)
    target_compile_definitions(unspike PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
endif()

# unspike-launcher - a small window to launch unspike and watch it (no command line needed)
# Data files are compiled in, not shipped: each becomes a byte array in a
# generated header (compat/roms.ini, the card images UnSpike knows, is
# kCompatIni in generated/compat_ini.h). Editing one re-runs this step at the
# next build.
function(s2_embed src var header)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/${src})
    file(READ ${CMAKE_SOURCE_DIR}/${src} hex HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," hex "${hex}")
    file(WRITE ${CMAKE_BINARY_DIR}/generated/${header}
         "// generated from ${src} by CMakeLists.txt - do not edit\n#pragma once\n"
         "static const unsigned char ${var}[] = {${hex}};\n")
endfunction()
s2_embed(compat/roms.ini kCompatIni compat_ini.h)
# the Visual Pinball connector: the table maps (from spike2-vpx, MIT; the list is
# src/vpx/maps_list.h, written by tools/import-vpx-maps.py) and the table's system script.
# Every map becomes kMap_<stem> in generated/maps_embed.h.
file(GLOB S2_VPX_MAPS RELATIVE ${CMAKE_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/compat/vpx/*.json)
set(S2_MAPS_EMBED "// generated from compat/vpx/*.json by CMakeLists.txt - do not edit\n#pragma once\n")
foreach(m ${S2_VPX_MAPS})
    get_filename_component(stem ${m} NAME)
    string(REGEX REPLACE "\\..*$" "" stem ${stem})
    s2_embed(${m} kMap_${stem} map_${stem}.h)
    string(APPEND S2_MAPS_EMBED "#include \"map_${stem}.h\"\n")
endforeach()
file(WRITE ${CMAKE_BINARY_DIR}/generated/maps_embed.h "${S2_MAPS_EMBED}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/compat/vpx)
s2_embed(compat/vpx/UnSpike.vbs kUnSpikeVbs unspike_vbs.h)

# the table patcher (Visual Pinball .vpx files), used by the launcher and the tool below
add_library(unspike-vpxpatch STATIC src/vpx/vpxfile.cpp src/vpx/patch_godzilla.cpp src/vpx/patch_shadow.cpp src/vpx/patch_beatles.cpp src/vpx/patch_metallica.cpp src/vpx/patch_turtles.cpp
            src/vpx/patch_table.cpp)
target_include_directories(unspike-vpxpatch PRIVATE ${CMAKE_BINARY_DIR}/generated)

add_executable(unspike-launcher WIN32 src/gui/launcher.cpp src/unspike.rc)
target_include_directories(unspike-launcher PRIVATE ${CMAKE_BINARY_DIR}/generated)
target_link_libraries(unspike-launcher PRIVATE unspike-vpxpatch comctl32 comdlg32 shell32 ole32)

# unspike-vpx.dll - the Visual Pinball connector: the COM object UnSpike.Controller
# a table script drives as it would drive VPinMAME.Controller
add_library(unspike-vpx SHARED src/vpx/controller.cpp src/vpx/controller.def src/version.rc)
target_include_directories(unspike-vpx PRIVATE src ${CMAKE_BINARY_DIR}/generated)
target_link_libraries(unspike-vpx PRIVATE ole32 oleaut32 advapi32)

# register-vpx.exe - register / update / uninstall UnSpike.Controller (HKCU);
# register_vpx.rc embeds requireAdministrator (UAC) + Common Controls v6
add_executable(register-vpx WIN32 src/vpx/register_vpx.cpp src/unspike.rc src/version.rc
               src/vpx/register_vpx.rc)
target_include_directories(register-vpx PRIVATE src)
target_link_libraries(register-vpx PRIVATE comctl32 version advapi32 shell32)
# Use only the RT_MANIFEST from register_vpx.rc (requireAdministrator); do not
# let the linker/mt invent a second asInvoker manifest on top.
if(MSVC)
    target_link_options(register-vpx PRIVATE "/MANIFEST:NO")
endif()

# unspike-vpxtool - the patcher from a console (verify / script / patch), for development
add_executable(unspike-vpxtool src/vpx/vpxtool.cpp)
target_include_directories(unspike-vpxtool PRIVATE ${CMAKE_BINARY_DIR}/generated)
target_link_libraries(unspike-vpxtool PRIVATE unspike-vpxpatch ole32)

if(MSVC)
    foreach(t unspike-launcher unspike-vpxpatch unspike-vpx register-vpx unspike-vpxtool)
        target_compile_options(${t} PRIVATE /W3 /EHsc /permissive- /utf-8)
        target_compile_definitions(${t} PRIVATE NOMINMAX UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
    endforeach()
endif()
