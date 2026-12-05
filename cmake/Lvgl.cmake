# cmake/Lvgl.cmake - resolve the LVGL source tree and attach this checkout's lv_conf.h.
#
# In a git worktree, third_party/ is gitignored and absent locally: fall back to the main
# worktree's third_party/lvgl (read-only; object files always land in CMAKE_BINARY_DIR/lvgl).
# Sets HOTARU_LVGL_DIR in the caller's scope.
set(LVGL_DIR "" CACHE PATH "Path to LVGL v8.3.11 source tree (auto-detected when empty)")

function(hotaru_add_lvgl app_dir conf_file)
    set(_lvgl "")
    if(LVGL_DIR)
        set(_lvgl "${LVGL_DIR}")
    elseif(DEFINED ENV{HOTARU_LVGL_DIR} AND NOT "$ENV{HOTARU_LVGL_DIR}" STREQUAL "")
        set(_lvgl "$ENV{HOTARU_LVGL_DIR}")
    elseif(EXISTS "${app_dir}/third_party/lvgl/lvgl.h")
        set(_lvgl "${app_dir}/third_party/lvgl")
    else()
        find_program(_git git)
        if(_git)
            execute_process(
                COMMAND "${_git}" rev-parse --git-common-dir
                WORKING_DIRECTORY "${app_dir}"
                OUTPUT_VARIABLE _common_git
                OUTPUT_STRIP_TRAILING_WHITESPACE
                ERROR_QUIET
                RESULT_VARIABLE _git_rc
            )
            if(_git_rc EQUAL 0 AND NOT "${_common_git}" STREQUAL "")
                if(NOT IS_ABSOLUTE "${_common_git}")
                    get_filename_component(_common_git "${app_dir}/${_common_git}" ABSOLUTE)
                endif()
                get_filename_component(_main_root "${_common_git}" DIRECTORY)
                if(EXISTS "${_main_root}/third_party/lvgl/lvgl.h")
                    set(_lvgl "${_main_root}/third_party/lvgl")
                endif()
            endif()
        endif()
    endif()

    if(NOT _lvgl OR NOT EXISTS "${_lvgl}/lvgl.h")
        message(FATAL_ERROR
            "LVGL not found (checked ${app_dir}/third_party/lvgl and main git worktree). "
            "Run tests/host/run.sh or ./build.sh to fetch it, or pass -DLVGL_DIR=/path/to/lvgl.")
    endif()

    get_filename_component(_lvgl "${_lvgl}" ABSOLUTE)
    get_filename_component(_conf_abs "${conf_file}" ABSOLUTE)

    # A one-line wrapper in the build dir keeps LV_CONF_PATH a bare filename (no `..` traversal
    # out of another worktree's lvgl/, and no preprocessor macro expansion on path segments).
    # Write only on change so repeated cmake configures do not trigger an LVGL rebuild.
    set(_conf_wrapper "${CMAKE_BINARY_DIR}/hotaru_lv_conf.h")
    set(_conf_line "#include \"${_conf_abs}\"\n")
    set(_conf_old "")
    if(EXISTS "${_conf_wrapper}")
        file(READ "${_conf_wrapper}" _conf_old)
    endif()
    if(NOT _conf_old STREQUAL _conf_line)
        file(WRITE "${_conf_wrapper}" "${_conf_line}")
    endif()

    add_subdirectory("${_lvgl}" "${CMAKE_BINARY_DIR}/lvgl" EXCLUDE_FROM_ALL)
    target_include_directories(lvgl PUBLIC "${CMAKE_BINARY_DIR}")
    target_compile_definitions(lvgl PUBLIC LV_CONF_PATH=hotaru_lv_conf.h)

    set(HOTARU_LVGL_DIR "${_lvgl}" PARENT_SCOPE)
endfunction()
