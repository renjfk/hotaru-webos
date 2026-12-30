set(CURL_INCLUDE_DIR "${HOTARU_DEPS}/include")
set(CURL_LIBRARY "${HOTARU_DEPS}/lib/libcurl.a")
file(STRINGS "${CURL_INCLUDE_DIR}/curl/curlver.h" version REGEX "^#define LIBCURL_VERSION ")
string(REGEX MATCH "[0-9]+\\.[0-9]+\\.[0-9]+" CURL_VERSION "${version}")
# Query the generated script, never the build host's curl or a target executable.
execute_process(COMMAND sh "${HOTARU_DEPS}/bin/curl-config" --protocols
                OUTPUT_VARIABLE protocols COMMAND_ERROR_IS_FATAL ANY)
string(TOUPPER "${protocols}" protocols)
string(REGEX MATCHALL "[A-Z0-9]+" protocols "${protocols}")
foreach(component IN LISTS CURL_FIND_COMPONENTS)
    if(component IN_LIST protocols)
        set(CURL_${component}_FOUND TRUE)
    endif()
endforeach()
include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(CURL REQUIRED_VARS CURL_LIBRARY CURL_INCLUDE_DIR
                                VERSION_VAR CURL_VERSION HANDLE_COMPONENTS)
add_library(CURL::libcurl STATIC IMPORTED)
set_target_properties(CURL::libcurl PROPERTIES IMPORTED_LOCATION "${CURL_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${CURL_INCLUDE_DIR}" INTERFACE_LINK_LIBRARIES "OpenSSL::SSL")
