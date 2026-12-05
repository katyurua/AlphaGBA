cmake_minimum_required(VERSION 3.22.1)
project(alphagba_native LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 1. mGBA 核心编译选项
set(BUILD_SHARED ON CACHE BOOL "" FORCE)
set(BUILD_STATIC OFF CACHE BOOL "" FORCE)
set(BUILD_QT OFF CACHE BOOL "" FORCE)
set(BUILD_SDL OFF CACHE BOOL "" FORCE)
set(BUILD_LIBRETRO OFF CACHE BOOL "" FORCE)
set(BUILD_PERF OFF CACHE BOOL "" FORCE)
set(BUILD_TEST OFF CACHE BOOL "" FORCE)
set(BUILD_SUITE OFF CACHE BOOL "" FORCE)
set(BUILD_CINEMA OFF CACHE BOOL "" FORCE)
set(BUILD_PYTHON OFF CACHE BOOL "" FORCE)
set(BUILD_GL OFF CACHE BOOL "" FORCE)
set(BUILD_GLES2 OFF CACHE BOOL "" FORCE)
set(BUILD_GLES3 OFF CACHE BOOL "" FORCE)

set(M_CORE_GBA ON CACHE BOOL "" FORCE)
set(M_CORE_GB ON CACHE BOOL "" FORCE)

set(USE_ZLIB ON CACHE BOOL "" FORCE)
set(USE_MINIZIP ON CACHE BOOL "" FORCE)
set(USE_PNG OFF CACHE BOOL "" FORCE)
set(USE_LIBZIP OFF CACHE BOOL "" FORCE)
set(USE_SQLITE3 OFF CACHE BOOL "" FORCE)
set(USE_ELF OFF CACHE BOOL "" FORCE)
set(USE_FFMPEG OFF CACHE BOOL "" FORCE)
set(USE_EDITLINE OFF CACHE BOOL "" FORCE)
set(USE_DISCORD_RPC OFF CACHE BOOL "" FORCE)
set(USE_LUA OFF CACHE BOOL "" FORCE)
set(USE_GDB_STUB OFF CACHE BOOL "" FORCE)

set(MGBA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/mgba")
set(XZ_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/xz")
set(LIBARCHIVE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/libarchive")

if(NOT EXISTS "${MGBA_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "mGBA source not found at ${MGBA_DIR}. Run scripts/fetch_mgba.sh.")
endif()
if(NOT EXISTS "${XZ_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "xz (liblzma) source not found at ${XZ_DIR}. Run scripts/fetch_mgba.sh.")
endif()
if(NOT EXISTS "${LIBARCHIVE_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "libarchive source not found at ${LIBARCHIVE_DIR}. Run scripts/fetch_mgba.sh.")
endif()

set(LIBMGBA_ONLY ON)
add_subdirectory("${MGBA_DIR}" mgba_build EXCLUDE_FROM_ALL)

# 2. XZ Utils (liblzma) 静态库，为 libarchive 提供 .7z LZMA/LZMA2 解压支持
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(XZ_TOOL_XZ OFF CACHE BOOL "" FORCE)
set(XZ_TOOL_XZDEC OFF CACHE BOOL "" FORCE)
set(XZ_TOOL_LZMADEC OFF CACHE BOOL "" FORCE)
set(XZ_TOOL_LZMAINFO OFF CACHE BOOL "" FORCE)
add_subdirectory("${XZ_DIR}" xz_build EXCLUDE_FROM_ALL)

# 3. libarchive 静态库（支持 zip / 7z / rar / rar5）
set(LIBLZMA_FOUND TRUE CACHE BOOL "" FORCE)
set(LIBLZMA_INCLUDE_DIR "${XZ_DIR}/src/liblzma/api" CACHE PATH "" FORCE)
set(LIBLZMA_INCLUDE_DIRS "${XZ_DIR}/src/liblzma/api" CACHE PATH "" FORCE)
set(LIBLZMA_LIBRARIES liblzma CACHE STRING "" FORCE)
set(LIBLZMA_HAS_AUTO_DECODER TRUE CACHE BOOL "" FORCE)
set(LIBLZMA_HAS_EASY_ENCODER TRUE CACHE BOOL "" FORCE)
set(LIBLZMA_HAS_LZMA_PRESET TRUE CACHE BOOL "" FORCE)

set(ENABLE_ZLIB ON CACHE BOOL "" FORCE)
set(ENABLE_LZMA ON CACHE BOOL "" FORCE)
set(ENABLE_BZip2 OFF CACHE BOOL "" FORCE)
set(ENABLE_ZSTD OFF CACHE BOOL "" FORCE)
set(ENABLE_LZ4 OFF CACHE BOOL "" FORCE)
set(ENABLE_LZO OFF CACHE BOOL "" FORCE)
set(ENABLE_LIBXML2 OFF CACHE BOOL "" FORCE)
set(ENABLE_EXPAT OFF CACHE BOOL "" FORCE)
set(ENABLE_OPENSSL OFF CACHE BOOL "" FORCE)
set(ENABLE_NETTLE OFF CACHE BOOL "" FORCE)
set(ENABLE_CNG OFF CACHE BOOL "" FORCE)
set(ENABLE_ICONV OFF CACHE BOOL "" FORCE)
set(ENABLE_TAR OFF CACHE BOOL "" FORCE)
set(ENABLE_CPIO OFF CACHE BOOL "" FORCE)
set(ENABLE_CAT OFF CACHE BOOL "" FORCE)
set(ENABLE_UNZIP OFF CACHE BOOL "" FORCE)
set(ENABLE_TEST OFF CACHE BOOL "" FORCE)
set(ENABLE_WERROR OFF CACHE BOOL "" FORCE)
add_subdirectory("${LIBARCHIVE_DIR}" libarchive_build EXCLUDE_FROM_ALL)

if(TARGET archive_static)
    target_include_directories(archive_static PRIVATE "${XZ_DIR}/src/liblzma/api")
    target_compile_definitions(archive_static PRIVATE HAVE_LIBLZMA=1 HAVE_LZMA_H=1)
    target_link_libraries(archive_static PRIVATE liblzma)
endif()

add_library(alphagba_native SHARED
    alphagba_core.cpp
)

target_include_directories(alphagba_native PRIVATE
    "${MGBA_DIR}/include"
    "${CMAKE_CURRENT_BINARY_DIR}/mgba_build/include"
    "${LIBARCHIVE_DIR}/libarchive"
)

target_compile_definitions(alphagba_native PRIVATE
    LIBARCHIVE_STATIC
)

target_compile_options(alphagba_native PRIVATE
    -O3
    -ffast-math
    -fvisibility=hidden
)

target_link_libraries(alphagba_native PRIVATE
    mgba
    archive_static
    liblzma
    android
    OpenSLES
    log
    z
)
