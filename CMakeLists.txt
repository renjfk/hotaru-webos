cmake_minimum_required(VERSION 3.24)
include(cmake/AppVersion.cmake)
project(hotaru VERSION ${HOTARU_VERSION} LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(hotaru "${CMAKE_SOURCE_DIR}")
set(WEBOS_SYSROOT "" CACHE PATH "webOS SDK sysroot")
set(HOTARU_DEPS "" CACHE PATH "Static dependencies from scripts/core-deps.sh")
if(NOT CMAKE_CROSSCOMPILING OR NOT EXISTS "${WEBOS_SYSROOT}/lib/libc.so.6")
    message(FATAL_ERROR "Use ./build.sh for the TV, or configure sim/ for a desktop build")
endif()
set(SDL2_INCLUDE_DIRS "${WEBOS_SYSROOT}/usr/include/SDL2")
set(SDL2_LIBRARIES "${WEBOS_SYSROOT}/usr/lib/libSDL2.so")
option(BUILD_TESTING "Build the Core bridge tests" OFF)
include(CTest)
add_subdirectory(cmake/core)

# every .c under src/ is part of the app: a new module needs no CMake change
file(GLOB_RECURSE HOTARU_SOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/*.c")
add_executable(hotaru ${HOTARU_SOURCES})
target_compile_options(hotaru PRIVATE -Wall -Wextra)
target_compile_definitions(hotaru PRIVATE HOTARU_VERSION="${HOTARU_VERSION}")
target_include_directories(hotaru SYSTEM PRIVATE ${SDL2_INCLUDE_DIRS})
target_link_libraries(hotaru PRIVATE ${SDL2_LIBRARIES})

include(cmake/Lvgl.cmake)
hotaru_add_lvgl("${CMAKE_SOURCE_DIR}" "${CMAKE_SOURCE_DIR}/src/lv_conf.h")
target_include_directories(lvgl SYSTEM PRIVATE ${SDL2_INCLUDE_DIRS})
target_link_libraries(lvgl PRIVATE ${SDL2_LIBRARIES})

target_link_libraries(hotaru PRIVATE lvgl)

target_compile_definitions(hotaru PRIVATE HOTARU_HAVE_CORE=1)
target_include_directories(hotaru SYSTEM PRIVATE "${HOTARU_DEPS}/include")
target_link_libraries(hotaru PRIVATE hotaru-core "${HOTARU_DEPS}/lib/libopus.a"
                      "${HOTARU_DEPS}/lib/libjson-c.a" "${HOTARU_DEPS}/lib/libcurl.a")
target_link_options(hotaru PRIVATE "LINKER:--gc-sections,-z,relro,-z,now,-s,--allow-shlib-undefined")
add_custom_command(TARGET hotaru POST_BUILD
    COMMAND "${CMAKE_COMMAND}" "-DREADELF=${CMAKE_READELF}"
        "-DBINARY=$<TARGET_FILE:hotaru>" "-DWEBOS_SYSROOT=${WEBOS_SYSROOT}"
        -P "${CMAKE_SOURCE_DIR}/cmake/core/check-webos.cmake"
    VERBATIM)

if(CMAKE_CROSSCOMPILING)
    # NDL DirectMedia: the TV's hardware video/audio pipeline. Headers + lib ship in the SDK
    # sysroot (usr/include/libndl-media, lib/libNDL_directmedia); media/ndl.c opens the lib at
    # runtime and resolves the API it has (v2, else the v1 calls), so a webOS 4 TV streams
    # H.264 SDR through it. Only the headers are needed at build time.
    find_path(NDL_INCLUDE_DIR NAMES NDL_directmedia_v2.h PATHS "${WEBOS_SYSROOT}/usr/include/libndl-media" NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
    if(NDL_INCLUDE_DIR)
        message(STATUS "NDL DirectMedia headers: ${NDL_INCLUDE_DIR}")
        target_compile_definitions(hotaru PRIVATE HOTARU_HAVE_NDL=1)
        target_include_directories(hotaru SYSTEM PRIVATE "${NDL_INCLUDE_DIR}")
        target_link_libraries(hotaru PRIVATE ${CMAKE_DL_LIBS})
    else()
        message(FATAL_ERROR "NDL DirectMedia headers not found")
    endif()

    install(TARGETS hotaru RUNTIME DESTINATION .)
    install(FILES appinfo.json assets/icon.png assets/largeIcon.png DESTINATION .)
    install(DIRECTORY assets/devices DESTINATION assets)   # device art, read next to the binary (ui/art.c)
    # the app's license, the bundled components' notices and their license texts, which their licenses
    # require next to a binary
    install(FILES LICENSE THIRD_PARTY_NOTICES.md DESTINATION .)
    install(FILES LICENSES/lodepng.txt LICENSES/qrcodegen.txt LICENSES/OFL-1.1.txt DESTINATION licenses)
    install(FILES "${HOTARU_LVGL_DIR}/LICENCE.txt" DESTINATION licenses RENAME lvgl.txt)
    install(FILES "${HOTARU_DEPS}/licenses/opus.txt" "${HOTARU_DEPS}/licenses/json-c.txt" DESTINATION licenses)
    set(CPACK_GENERATOR "External")
    set(CPACK_EXTERNAL_PACKAGE_SCRIPT "${CMAKE_SOURCE_DIR}/cmake/AresPackage.cmake")
    set(CPACK_EXTERNAL_ENABLE_STAGING TRUE)
    set(CPACK_MONOLITHIC_INSTALL TRUE)
    set(CPACK_PACKAGE_DIRECTORY "${CMAKE_SOURCE_DIR}/dist")
    include(CPack)

    add_custom_target(hotaru-package COMMAND cpack)
endif()
