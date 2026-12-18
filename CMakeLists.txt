# DreamWorks Shrek SuperSlam (USA) on BozoEngine: the launcher, built from the player's own disc.
#
# The game's executable is recompiled at build time from ${SHREK_DISC_DIR}/SLUS_211.97 (scripts/disc.py extracts it);
# the C++ it makes lives only in the build tree (${CMAKE_BINARY_DIR}/generated) and is never committed.
cmake_minimum_required(VERSION 3.20)
project(ShrekSuperSlamRecomp LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(SHREK_ENGINE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/ps2recomp" CACHE PATH "BozoEngine source tree (the submodule by default)")
set(SHREK_DISC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/disc" CACHE PATH "Folder scripts/disc.py extracted the disc into")
set(SHREK_GENERATED_FILES 64 CACHE STRING "How many C++ files the recompiled executable is split into")
option(SHREK_APP "Build the windowed launcher (BozoEngine's SDL3 layer)" OFF)
set(SHREK_SYMBOLS "${CMAKE_CURRENT_SOURCE_DIR}/port/symbols.txt")

if(NOT EXISTS "${SHREK_ENGINE_DIR}/CMakeLists.txt")
  message(FATAL_ERROR "No BozoEngine at ${SHREK_ENGINE_DIR}: run `git submodule update --init` (or set SHREK_ENGINE_DIR)")
endif()
set(SHREK_ELF "${SHREK_DISC_DIR}/SLUS_211.97")
if(NOT EXISTS "${SHREK_ELF}")
  message(FATAL_ERROR "No ${SHREK_ELF}: run scripts/setup.sh <your disc image> first (the game is not part of this repo)")
endif()

# Line tables for crash stacks and profiling (a PDB beside the executable with clang on Windows); still optimised.
option(SHREK_DEBUG_INFO "Build with line-table debug information" ON)
if(SHREK_DEBUG_INFO)
  add_compile_options(-gline-tables-only)
  add_link_options(-g)
endif()

# Movies: FFmpeg's libavcodec/libavutil for BozoEngine's native libmpeg (required: the game plays movies from its first
# screens). SHREK_FFMPEG_ROOT is a folder with include/, lib/ (avcodec.lib, avutil.lib) and, for a shared build, bin/
# (its DLLs are copied beside the launcher). Not part of this repo: README, "Requirements".
set(SHREK_FFMPEG_ROOT "$ENV{SHREK_FFMPEG_ROOT}" CACHE PATH "FFmpeg folder (include/, lib/, bin/) for movie decoding")
if(NOT SHREK_FFMPEG_ROOT OR NOT EXISTS "${SHREK_FFMPEG_ROOT}/include/libavcodec/avcodec.h")
  message(FATAL_ERROR "No FFmpeg at '${SHREK_FFMPEG_ROOT}': set SHREK_FFMPEG_ROOT (env or -D) to an FFmpeg dev folder")
endif()
set(BOZO_FFMPEG_ROOT "${SHREK_FFMPEG_ROOT}" CACHE PATH "" FORCE)
# The engine's build tools link its libraries: they run with a shared FFmpeg's DLLs on PATH.
set(shrek_tool_env "${CMAKE_COMMAND}" -E env --modify "PATH=path_list_prepend:${SHREK_FFMPEG_ROOT}/bin" --)
set(BOZO_REQUIRE_FFMPEG ON CACHE BOOL "" FORCE)

# The engine, as part of this build: no call-log checkers (they need zlib), no tests.
set(BOZO_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(BOZO_APP ${SHREK_APP} CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
add_subdirectory("${SHREK_ENGINE_DIR}" bozoengine EXCLUDE_FROM_ALL)

# ---- The recompiled executable --------------------------------------------------------------------------------------
set(gen "${CMAKE_BINARY_DIR}/generated")
set(externals "${gen}/externals.txt")
set(overrides "${CMAKE_CURRENT_SOURCE_DIR}/port/overrides.txt")
set(generated_sources "${gen}/shrek/shrek_table.cpp")
math(EXPR last "${SHREK_GENERATED_FILES} - 1")
foreach(i RANGE ${last})
  string(LENGTH "${i}" len)
  if(len EQUAL 1)
    set(n "00${i}")
  elseif(len EQUAL 2)
    set(n "0${i}")
  else()
    set(n "${i}")
  endif()
  list(APPEND generated_sources "${gen}/shrek/shrek_${n}.cpp")
endforeach()

add_custom_command(
  OUTPUT "${externals}"
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${gen}"
  COMMAND ${shrek_tool_env} $<TARGET_FILE:bozo-externals> "${SHREK_ELF}" "${externals}" --overrides "${overrides}" --symbols "${SHREK_SYMBOLS}"
  DEPENDS bozo-externals "${SHREK_ELF}" "${overrides}" "${SHREK_SYMBOLS}"
  COMMENT "Listing the externals of SLUS_211.97"
  VERBATIM)
add_custom_command(
  OUTPUT ${generated_sources} "${gen}/shrek/shrek_functions.h"
  COMMAND ${shrek_tool_env} $<TARGET_FILE:bozo-recomp> "${SHREK_ELF}" "${gen}/shrek" --prefix shrek --externals "${externals}" --symbols "${SHREK_SYMBOLS}" --overrides-take-jumps --files ${SHREK_GENERATED_FILES}
          --no-comments --report "${gen}/report.txt"
  DEPENDS bozo-recomp "${SHREK_ELF}" "${externals}" "${SHREK_SYMBOLS}"
  COMMENT "Recompiling SLUS_211.97"
  VERBATIM)

add_library(shrek_generated STATIC ${generated_sources})
target_include_directories(shrek_generated PUBLIC "${gen}/shrek")
target_link_libraries(shrek_generated PUBLIC bozo_runtime_headers)
target_compile_options(shrek_generated PRIVATE -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable)

# ---- The port and launcher ------------------------------------------------------------------------------------------
# ---- The libsd remote server (SDRDRV.IRX), statically translated (BozoEngine docs/native-irx.md) ---------------------
# Shrek's sound (sDriver, libsdr) calls libsd on the IOP through SDRDRV's RPC. Relocated at SHREK_SDRDRV_BASE in the
# native IOP host's memory (the IOP heap starts above it: src/sound.cpp), translated to C++ with its image as
# shrekSdrdrvImage(); its libsd imports reach BozoEngine's native libsd. Made from the disc like the code above.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(SHREK_SDRDRV_BASE 0x40000)
set(irx "${gen}/irx")
set(sdrdrv_sources "${irx}/sdrdrv_iop.cpp" "${irx}/sdrdrv_image.cpp")
add_custom_command(
  OUTPUT ${sdrdrv_sources}
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${irx}"
  COMMAND Python3::Interpreter -I "${SHREK_ENGINE_DIR}/tools/native_irx/relocate.py" "${SHREK_DISC_DIR}/modules/SDRDRV.IRX"
          ${SHREK_SDRDRV_BASE} "${irx}/sdrdrv"
  COMMAND Python3::Interpreter -I "${SHREK_ENGINE_DIR}/tools/native_irx/recompile.py" "${irx}/sdrdrv.json" --out "${irx}"
          --image shrekSdrdrvImage
  DEPENDS "${SHREK_DISC_DIR}/modules/SDRDRV.IRX" "${SHREK_ENGINE_DIR}/tools/native_irx/relocate.py"
          "${SHREK_ENGINE_DIR}/tools/native_irx/recompile.py"
  COMMENT "Translating SDRDRV.IRX"
  VERBATIM)
add_library(shrek_iop OBJECT ${sdrdrv_sources}) # OBJECT: the module's static Registration must be linked
target_link_libraries(shrek_iop PUBLIC bozo_libs)
target_compile_options(shrek_iop PRIVATE -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable)

add_executable(shrek-recomp src/main.cpp src/port.cpp src/crash.cpp src/gs.cpp src/vu1.cpp src/sound.cpp src/display.cpp)
target_link_libraries(shrek-recomp PRIVATE shrek_generated shrek_iop bozo_host)
target_compile_definitions(shrek-recomp PRIVATE SHREK_SDRDRV_BASE=${SHREK_SDRDRV_BASE})
# SHREK_APP: the window, the PC's controllers and the sound output (BozoEngine's SDL3 layer, downloaded at configure).
if(SHREK_APP)
  target_link_libraries(shrek-recomp PRIVATE bozo_app)
  # The screen before the game (src/launcher.h) and online play (src/netplay.h).
  target_sources(shrek-recomp PRIVATE src/launcher.cpp src/netplay.cpp)
  # What the game is made from, as one hash two PCs compare before they play (scripts/buildid.py). Looked at every build.
  add_custom_target(shrek_build_id
    COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/scripts/buildid.py" "${gen}/id/build_id.h" "${SHREK_ELF}"
            "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_CURRENT_SOURCE_DIR}/port" "${SHREK_ENGINE_DIR}/runtime" "${SHREK_ENGINE_DIR}/tools"
    BYPRODUCTS "${gen}/id/build_id.h"
    VERBATIM)
  add_dependencies(shrek-recomp shrek_build_id)
  target_include_directories(shrek-recomp PRIVATE "${gen}/id")
  if(WIN32)
    target_link_libraries(shrek-recomp PRIVATE ws2_32 iphlpapi)
  endif()
  target_compile_definitions(shrek-recomp PRIVATE SHREK_APP=1)
else()
  target_compile_definitions(shrek-recomp PRIVATE SHREK_APP=0)
endif()
target_compile_definitions(shrek-recomp PRIVATE SHREK_DEFAULT_DISC_DIR="${SHREK_DISC_DIR}" SHREK_SYMBOL_MAP="${SHREK_SYMBOLS}")
# ---- NGL's VU1 microcode, translated to C++ (scripts/vu1gen.py, port/vu1_programs.txt) ------------------------------
# Read from the executable setup extracted; src/vu1.cpp interprets whatever the list does not hold.
set(vu1_inc "${gen}/vu1/vu1_programs.inc")
add_custom_command(
  OUTPUT "${vu1_inc}"
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${gen}/vu1"
  COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/scripts/vu1gen.py" "${SHREK_ELF}"
          "${CMAKE_CURRENT_SOURCE_DIR}/port/vu1_programs.txt" "${vu1_inc}"
  DEPENDS "${SHREK_ELF}" "${CMAKE_CURRENT_SOURCE_DIR}/port/vu1_programs.txt" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/vu1gen.py"
  COMMENT "Translating the VU1 microcode"
  VERBATIM)
set_source_files_properties(src/vu1.cpp PROPERTIES OBJECT_DEPENDS "${vu1_inc}" COMPILE_OPTIONS "-msse4.1;-fconstexpr-steps=20000000")
target_include_directories(shrek-recomp PRIVATE "${gen}/vu1")
target_compile_definitions(shrek-recomp PRIVATE SHREK_VU1_COMPILED=1)
if(WIN32)
  target_compile_definitions(shrek-recomp PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
  target_link_libraries(shrek-recomp PRIVATE dbghelp)
  file(GLOB shrek_ffmpeg_dlls "${SHREK_FFMPEG_ROOT}/bin/*.dll")
  if(shrek_ffmpeg_dlls)
    add_custom_command(TARGET shrek-recomp POST_BUILD
      COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${shrek_ffmpeg_dlls} "$<TARGET_FILE_DIR:shrek-recomp>"
      VERBATIM)
  endif()
endif()
