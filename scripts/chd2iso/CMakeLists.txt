# chd2iso: a .chd disc image's data track as a 2048-byte .iso. Built and run by scripts/extract.sh, only when the player's
# disc image is a .chd. libchdr (BSD-3-Clause, https://github.com/rtissera/libchdr) is downloaded at configure, pinned to
# one commit by its hash, unless FETCHCONTENT_SOURCE_DIR_LIBCHDR names a source tree of it.
cmake_minimum_required(VERSION 3.20)
project(chd2iso LANGUAGES C)

include(FetchContent)
set(BUILD_SHARED_LIBS OFF)
set(WITH_SYSTEM_ZLIB OFF CACHE BOOL "" FORCE)
set(WITH_SYSTEM_ZSTD OFF CACHE BOOL "" FORCE)
set(CHDR_WANT_TESTS OFF CACHE BOOL "" FORCE)
set(CHDR_VERIFY_BLOCK_CRC ON CACHE BOOL "" FORCE)
FetchContent_Declare(libchdr
  URL https://github.com/rtissera/libchdr/archive/6cde5348eb118da3baf94f75a69577a005a484fd.tar.gz
  URL_HASH SHA256=a222b1f1c842f988c2aad51e5f56ba94a423ed87ccab71f1abdb757caa7444f5)
FetchContent_MakeAvailable(libchdr)

add_executable(chd2iso chd2iso.c)
target_link_libraries(chd2iso PRIVATE chdr-static)
if(WIN32)
  target_compile_definitions(chd2iso PRIVATE _CRT_SECURE_NO_WARNINGS)
  target_link_libraries(chd2iso PRIVATE shell32)
endif()
