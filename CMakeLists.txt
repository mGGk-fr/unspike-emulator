cmake_minimum_required(VERSION 3.20)
project(unspike CXX RC)

# unspike - user-mode ARM (armhf) Linux runner for Windows: dynarmic for the CPU,
# Linux syscalls translated to Win32. No WSL, no VM.
#
# External sources are NOT vendored in this repo:
#   -DS2_DYNARMIC_DIR=<dynarmic checkout>   (Vita3K/dynarmic, 0BSD): unspike.exe
#   -DS2_DYNARMIC_AZAHAR_DIR=<checkout>     (azahar-emu/dynarmic, 0BSD), optional:
#                                           also builds unspike-azahar.exe, the same
#                                           engine on Azahar's dynarmic (launcher option)
#   -DBoost_INCLUDE_DIR=<boost headers>     (Boost Software License, headers only)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(S2_DYNARMIC_DIR "" CACHE PATH "Path to a dynarmic source checkout")
if(NOT EXISTS "${S2_DYNARMIC_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "Set S2_DYNARMIC_DIR to a dynarmic checkout")
endif()
set(S2_DYNARMIC_AZAHAR_DIR "" CACHE PATH "Optional: Azahar's dynarmic checkout, for unspike-azahar.exe")
# S2_ENGINE_ONLY: only the engine, named S2_EXE_NAME, labelled S2_JIT_NAME in its log
# (the sub-build that makes unspike-azahar.exe, below)
option(S2_ENGINE_ONLY "Build only the engine executable" OFF)
set(S2_EXE_NAME "unspike" CACHE STRING "The engine executable's name")
set(S2_JIT_NAME "vita3k" CACHE STRING "Which dynarmic the engine is built with")

set(DYNARMIC_TESTS OFF CACHE BOOL "" FORCE)
set(DYNARMIC_USE_BUNDLED_EXTERNALS ON CACHE BOOL "" FORCE)
set(DYNARMIC_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
set(DYNARMIC_FRONTENDS "A32" CACHE STRING "" FORCE)
add_subdirectory(${S2_DYNARMIC_DIR} dynarmic EXCLUDE_FROM_ALL)

add_executable(unspike
    engine/main.cpp
    engine/memory.cpp
    engine/vfs.cpp
    engine/lowerfs.cpp
    engine/proc.cpp
    engine/timer.cpp
    engine/loader.cpp
    engine/cpu.cpp
    engine/syscall.cpp
    engine/util.cpp
    engine/display.cpp engine/input.cpp
    engine/video.cpp
    engine/audio.cpp
    engine/perf.cpp
    engine/unspike.rc
)
target_include_directories(unspike PRIVATE engine)
set(S2_FFMPEG_DIR "" CACHE PATH "LGPL FFmpeg prefix: include/ and static lib/ (avcodec, avformat, avutil, swscale)")
if(NOT S2_FFMPEG_DIR)
    message(FATAL_ERROR "Set S2_FFMPEG_DIR to an LGPL FFmpeg build (static avcodec, avformat, avutil, swscale)")
endif()
target_include_directories(unspike PRIVATE "${S2_FFMPEG_DIR}/include")
target_link_libraries(unspike PRIVATE dynarmic Synchronization dbghelp onecore d3d11 dxgi shlwapi shell32 propsys ole32 windowscodecs bcrypt
    "${S2_FFMPEG_DIR}/lib/libavformat.a"
    "${S2_FFMPEG_DIR}/lib/libavcodec.a"
    "${S2_FFMPEG_DIR}/lib/libswscale.a"
    "${S2_FFMPEG_DIR}/lib/libswresample.a"
    "${S2_FFMPEG_DIR}/lib/libavutil.a")
set_target_properties(unspike PROPERTIES OUTPUT_NAME ${S2_EXE_NAME})
target_compile_definitions(unspike PRIVATE S2_JIT_NAME="${S2_JIT_NAME}")
if(MSVC)
    target_compile_options(unspike PRIVATE /W3 /EHsc /permissive- /utf-8)
    target_compile_definitions(unspike PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
endif()
if(S2_ENGINE_ONLY)
    return()
endif()

# unspike-azahar.exe - the same engine on Azahar's dynarmic. Both forks define the
# same namespace and the same CMake targets, so it is a separate build of this
# project (in unspike-azahar/), its exe copied next to unspike.exe.
add_custom_target(unspike-azahar)
if(S2_DYNARMIC_AZAHAR_DIR)
    if(NOT EXISTS "${S2_DYNARMIC_AZAHAR_DIR}/CMakeLists.txt")
        message(FATAL_ERROR "S2_DYNARMIC_AZAHAR_DIR is not a dynarmic checkout")
    endif()
    # Azahar's fork lacks VADDHN/VRADDHN, which the games use (Godzilla stops on it)
    file(STRINGS "${S2_DYNARMIC_AZAHAR_DIR}/src/dynarmic/frontend/A32/decoder/asimd.inc" s2_vaddhn REGEX "^INST.asimd_VADDHN,")
    if(NOT s2_vaddhn)
        message(WARNING "${S2_DYNARMIC_AZAHAR_DIR} has no VADDHN: apply "
                "patches/dynarmic-azahar/0001-simd-Implement-VADDHN-VRADDHN.patch (git apply), see README.md")
    endif()
    set(s2_azahar_files <BINARY_DIR>/unspike-azahar.exe)
    if(CMAKE_BUILD_TYPE MATCHES "Debug|RelWithDebInfo")  # its symbols, for the host exception reports
        list(APPEND s2_azahar_files <BINARY_DIR>/unspike-azahar.pdb)
    endif()
    include(ExternalProject)
    ExternalProject_Add(unspike-azahar-build
        SOURCE_DIR ${CMAKE_SOURCE_DIR}
        BINARY_DIR ${CMAKE_BINARY_DIR}/unspike-azahar
        CMAKE_ARGS -DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}
                   -DS2_ENGINE_ONLY=ON -DS2_EXE_NAME=unspike-azahar -DS2_JIT_NAME=azahar
                   -DS2_DYNARMIC_DIR=${S2_DYNARMIC_AZAHAR_DIR}
                   -DBoost_INCLUDE_DIR=${Boost_INCLUDE_DIR}
                   -DS2_FFMPEG_DIR=${S2_FFMPEG_DIR}
        BUILD_COMMAND ${CMAKE_COMMAND} --build <BINARY_DIR> --target unspike
        INSTALL_COMMAND ${CMAKE_COMMAND} -E copy_if_different ${s2_azahar_files} ${CMAKE_BINARY_DIR}
        BUILD_ALWAYS ON
        EXCLUDE_FROM_ALL ON)
    add_dependencies(unspike-azahar unspike-azahar-build)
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
s2_embed(compat/wizard.ini kWizardIni wizard_ini.h)  # the Add game wizard's links
# the Visual Pinball connector: the table maps (from spike2-vpx, MIT; the list is
# engine/vpx/maps_list.h, written by tools/import-vpx-maps.py) and the table's system script.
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
# each map's patch revision: a prepared table older than its map's is listed as to update
s2_embed(compat/vpx/revisions.ini kRevisionsIni revisions_ini.h)

# the table patcher (Visual Pinball .vpx files), used by the launcher and the tool below
add_library(unspike-vpxpatch STATIC engine/vpx/vpxfile.cpp engine/vpx/patch_godzilla.cpp engine/vpx/patch_shadow.cpp engine/vpx/patch_beatles.cpp engine/vpx/patch_metallica.cpp engine/vpx/patch_turtles.cpp engine/vpx/patch_star_wars.cpp engine/vpx/inflate.cpp engine/vpx/vpxmerge.cpp
            engine/vpx/patch_table.cpp)
target_include_directories(unspike-vpxpatch PRIVATE engine ${CMAKE_BINARY_DIR}/generated)

add_executable(unspike-launcher WIN32 launcher/launcher.cpp launcher/rom_import.cpp engine/unspike.rc)
target_include_directories(unspike-launcher PRIVATE ${CMAKE_BINARY_DIR}/generated engine)
target_link_libraries(unspike-launcher PRIVATE unspike-vpxpatch comctl32 comdlg32 shell32 ole32)

# unspike-vpx.dll - the Visual Pinball connector: the COM object UnSpike.Controller
# a table script drives as it would drive VPinMAME.Controller
add_library(unspike-vpx SHARED engine/vpx/controller.cpp engine/vpx/controller.def engine/version.rc)
target_include_directories(unspike-vpx PRIVATE engine ${CMAKE_BINARY_DIR}/generated)
target_link_libraries(unspike-vpx PRIVATE ole32 oleaut32 advapi32 version)

# register-vpx.exe - register / update / uninstall UnSpike.Controller (HKCU);
# register_vpx.rc embeds requireAdministrator (UAC) + Common Controls v6
add_executable(register-vpx WIN32 engine/vpx/register_vpx.cpp engine/unspike.rc engine/version.rc
               engine/vpx/register_vpx.rc)
target_include_directories(register-vpx PRIVATE engine)
target_link_libraries(register-vpx PRIVATE comctl32 version advapi32 shell32)
# Use only the RT_MANIFEST from register_vpx.rc (requireAdministrator); do not
# let the linker/mt invent a second asInvoker manifest on top.
if(MSVC)
    target_link_options(register-vpx PRIVATE "/MANIFEST:NO")
endif()

# unspike-dof.exe - the DOF host unspike-vpx.dll starts (Config > DOF): VPX 10.9's
# libdof or DirectOutput's COM object, in a process of its own
add_executable(unspike-dof engine/dof/dofhost.cpp engine/version.rc)
target_link_libraries(unspike-dof PRIVATE ole32 oleaut32)

# unspike-vpxtool - the patcher from a console (verify / script / patch), for development
add_executable(unspike-vpxtool engine/vpx/vpxtool.cpp)
target_include_directories(unspike-vpxtool PRIVATE engine ${CMAKE_BINARY_DIR}/generated)
target_link_libraries(unspike-vpxtool PRIVATE unspike-vpxpatch ole32)

if(MSVC)
    foreach(t unspike-launcher unspike-vpxpatch unspike-vpx register-vpx unspike-vpxtool unspike-dof)
        target_compile_options(${t} PRIVATE /W3 /EHsc /permissive- /utf-8)
        target_compile_definitions(${t} PRIVATE NOMINMAX UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
    endforeach()
endif()
