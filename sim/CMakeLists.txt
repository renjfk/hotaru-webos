# LG webOS TV simulator (macOS or Linux): builds the real app (main.c + display.c
# included) against SDL2 + LVGL and runs it in a window. See sim/run.sh.
#
# Needs SDL2 (`brew install sdl2`, or `dnf install SDL2-devel`) and LVGL in third_party/
# (./build.sh fetches it).
# gamepad.c is compiled against tests/host/shim so no /dev/input is required;
# INPUT_DIR points at a nonexistent dir, so the app runs on the keyboard (the TV remote) alone.
cmake_minimum_required(VERSION 3.16)
project(hotaru-sim C)
set(CMAKE_C_STANDARD 11)
get_filename_component(APP "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
include(${APP}/cmake/AppVersion.cmake)

find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL2 REQUIRED sdl2)

include(${APP}/cmake/Lvgl.cmake)
hotaru_add_lvgl("${APP}" "${APP}/src/lv_conf.h")
target_include_directories(lvgl SYSTEM PRIVATE ${SDL2_INCLUDE_DIRS})
target_link_libraries(lvgl PRIVATE ${SDL2_LINK_LIBRARIES})

file(GLOB_RECURSE SRC CONFIGURE_DEPENDS ${APP}/src/*.c)
add_executable(hotaru-sim ${SRC})
target_compile_definitions(hotaru-sim PRIVATE HOTARU_SIM INPUT_DIR="${CMAKE_BINARY_DIR}/devinput"
                                              HOTARU_ASSETS_DIR="${APP}/assets"
                                              HOTARU_VERSION="${HOTARU_VERSION}")
target_include_directories(hotaru-sim PRIVATE ${APP}/tests/host/shim ${SDL2_INCLUDE_DIRS})
target_compile_options(hotaru-sim PRIVATE -Wall -Wextra)
target_link_libraries(hotaru-sim PRIVATE lvgl ${SDL2_LINK_LIBRARIES})
# libm is part of libSystem on macOS; glibc keeps it apart
find_library(MATH_LIB m)
if(MATH_LIB)
    target_link_libraries(hotaru-sim PRIVATE ${MATH_LIB})
endif()

option(HOTARU_NATIVE_CORE "Connect to real consoles using chiaki-ng Core" OFF)
if(HOTARU_NATIVE_CORE)
    enable_language(CXX)
    set(hotaru "${APP}")
    include(CTest)
    pkg_check_modules(MEDIA REQUIRED IMPORTED_TARGET opus json-c libcurl)
    add_subdirectory("${APP}/cmake/core" core)
    target_compile_definitions(hotaru-sim PRIVATE HOTARU_HAVE_CORE=1)
    target_link_libraries(hotaru-sim PRIVATE hotaru-core PkgConfig::MEDIA)
endif()
