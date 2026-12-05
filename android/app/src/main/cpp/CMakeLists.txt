cmake_minimum_required(VERSION 3.22.1)
project(alphagba_native LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# mGBA 核心编译选项：编译为 Android 可加载的 libmgba.so 动态库，关闭桌面端与冗余依赖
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
if(NOT EXISTS "${MGBA_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "mGBA source not found at ${MGBA_DIR}. Run scripts/fetch_mgba.sh or let CI clone mgba-emu/mgba.")
endif()

set(LIBMGBA_ONLY ON)
add_subdirectory("${MGBA_DIR}" mgba_build EXCLUDE_FROM_ALL)

# 清除 VERSION / SOVERSION，生成无版本号后缀的 libmgba.so，确保 Android APK 打包与动态加载正常
if(TARGET mgba)
    set_target_properties(mgba PROPERTIES
        VERSION ""
        SOVERSION ""
        NO_SONAME ON
    )
endif()

add_library(alphagba_native SHARED
    alphagba_core.cpp
)

target_include_directories(alphagba_native PRIVATE
    "${MGBA_DIR}/include"
    "${CMAKE_CURRENT_BINARY_DIR}/mgba_build/include"
)

target_compile_options(alphagba_native PRIVATE
    -O3
    -ffast-math
    -fvisibility=hidden
)

target_link_libraries(alphagba_native PRIVATE
    mgba
    android
    aaudio
    log
    z
)
