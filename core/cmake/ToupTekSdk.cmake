# ---------------------------------------------------------------------------
# Locate the ToupTek Toupcam SDK - optional, like the SDKs of HikRobot and Daheng.
# It ships with the project in External/touptek/Toupcam (filled by
# `uv run fetch_touptek`, see External/touptek/README.md). An SDK somewhere else
# is used only when -DTOUPTEK_ROOT=/path names it.
#
#   HIK_TOUPTEK  AUTO  use the SDK if it is there and fits, else build without it
#                      (default; also when -DTOUPTEK_ROOT points somewhere unusable)
#                ON    the SDK is required: missing or unfit is an error
#                OFF   build without it, do not even look
#
# TOUPTEK_ROOT holds inc/ and linux/x64 or linux/arm64/glibc, as in ToupTek's
# package (toupcamsdk.zip unpacked works as it is).
#
# Result: HIK_HAVE_TOUPTEK (ON/OFF) and, for the parent project, the cache
# entries HIKCAMTEST_TOUPTEK_* and HIK_TOUPTEK_MISSING_REASON ("" with the SDK).
# With it: the imported target hik_toupcam_sdk and TOUPTEK_LIB_DIR.
# ---------------------------------------------------------------------------
include_guard(GLOBAL)

set(HIK_TOUPTEK "AUTO" CACHE STRING "ToupTek Toupcam SDK: AUTO (use it if found and fitting), ON (required) or OFF (without)")
set_property(CACHE HIK_TOUPTEK PROPERTY STRINGS AUTO ON OFF)
string(TOUPPER "${HIK_TOUPTEK}" _touptek_mode)
if(NOT _touptek_mode MATCHES "^(AUTO|ON|OFF)$")
    message(FATAL_ERROR "HIK_TOUPTEK must be AUTO, ON or OFF, got '${HIK_TOUPTEK}'")
endif()

# `uv run fetch_touptek` adds Toupcam/ later on: the next build then re-configures
# by itself and picks the SDK up.
get_filename_component(_touptek_external "${CMAKE_CURRENT_LIST_DIR}/../../External/touptek" ABSOLUTE)
if(IS_DIRECTORY "${_touptek_external}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_touptek_external}")
endif()

set(HIK_HAVE_TOUPTEK OFF)
set(TOUPTEK_LIB_SUBDIR "")
set(_touptek_missing "")
if(_touptek_mode STREQUAL "OFF")
    set(_touptek_missing "HIK_TOUPTEK=OFF")
    message(STATUS "HIK_TOUPTEK=OFF: building without ToupTek support")
else()
    string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" _touptek_cpu)
    if(_touptek_cpu MATCHES "^(x86_64|amd64)$")
        set(TOUPTEK_LIB_SUBDIR "linux/x64")
    elseif(_touptek_cpu MATCHES "^(aarch64|arm64)$")
        set(TOUPTEK_LIB_SUBDIR "linux/arm64/glibc")
    else()
        set(_touptek_missing "this project uses no Toupcam library for processor '${CMAKE_SYSTEM_PROCESSOR}' (supported: x86_64, aarch64)")
    endif()

    if(TOUPTEK_ROOT)
        set(_touptek_source "-DTOUPTEK_ROOT=${TOUPTEK_ROOT}")
        set(_touptek_hint
            "Point TOUPTEK_ROOT at a complete SDK that fits this code (inc/, linux/x64 or linux/arm64/glibc), or "
            "leave it unset to use External/touptek/Toupcam (`uv run fetch_touptek`, see External/touptek/README.md).")
    else()
        set(TOUPTEK_ROOT "${_touptek_external}/Toupcam")
        set(_touptek_source "bundled")
        set(_touptek_hint
            "Put ToupTek's SDK package (toupcamsdk.zip) into External/touptek and run `uv run fetch_touptek` (see "
            "External/touptek/README.md), or point -DTOUPTEK_ROOT at an SDK tree (inc/, linux/x64 or linux/arm64/glibc).")
    endif()
    set(TOUPTEK_INCLUDE_DIR "${TOUPTEK_ROOT}/inc")
    set(TOUPTEK_LIB_DIR "${TOUPTEK_ROOT}/${TOUPTEK_LIB_SUBDIR}")
    set(TOUPTEK_LIBRARY "${TOUPTEK_LIB_DIR}/libtoupcam.so")

    if(NOT _touptek_missing)
        foreach(_file IN ITEMS "${TOUPTEK_INCLUDE_DIR}/toupcam.h" "${TOUPTEK_LIBRARY}")
            if(NOT EXISTS "${_file}")
                set(_touptek_missing "${_file} is missing")
                break()
            endif()
        endforeach()
    endif()

    if(NOT _touptek_missing)
        include("${CMAKE_CURRENT_LIST_DIR}/ToupTekProbe.cmake")
        hik_touptek_probe(_touptek_probe_error)
        if(_touptek_probe_error)
            set(_touptek_missing "the SDK in ${TOUPTEK_ROOT} does not fit this code: ${_touptek_probe_error}")
        endif()
    endif()

    if(_touptek_missing)
        if(_touptek_mode STREQUAL "ON")
            message(FATAL_ERROR "Toupcam SDK (${_touptek_source}) not usable: ${_touptek_missing}.\n" ${_touptek_hint})
        endif()
        # No warning for a project that never had the SDK: most users have no ToupTek camera.
        set(_touptek_level STATUS)
        if(NOT _touptek_source STREQUAL "bundled" OR IS_DIRECTORY "${TOUPTEK_ROOT}")
            set(_touptek_level WARNING)
        endif()
        string(CONCAT _touptek_text "Toupcam SDK (${_touptek_source}) not usable: ${_touptek_missing}.\n"
            "Building WITHOUT ToupTek support - the other vendors are not affected.\n"
            ${_touptek_hint} " Then build again (re-install the Python package).")
        message(${_touptek_level} "${_touptek_text}")
    else()
        set(HIK_HAVE_TOUPTEK ON)
        set(TOUPTEK_VERSION "unknown")
        if(EXISTS "${TOUPTEK_ROOT}/VERSION")
            file(STRINGS "${TOUPTEK_ROOT}/VERSION" _touptek_line REGEX "^sdk=")
            string(REPLACE "sdk=" "" TOUPTEK_VERSION "${_touptek_line}")
        else()
            file(STRINGS "${TOUPTEK_INCLUDE_DIR}/toupcam.h" _touptek_line REGEX "Version: [0-9.]+" LIMIT_COUNT 1)
            string(REGEX MATCH "[0-9][0-9.]+" TOUPTEK_VERSION "${_touptek_line}")
        endif()
        message(STATUS "Using Toupcam SDK ${TOUPTEK_VERSION} (${_touptek_source}): ${TOUPTEK_ROOT}")

        # libtoupcam.so has a SONAME, so the programs record that name only, not this path.
        add_library(hik_toupcam_sdk SHARED IMPORTED)
        set_target_properties(hik_toupcam_sdk PROPERTIES
            IMPORTED_LOCATION "${TOUPTEK_LIBRARY}"
            INTERFACE_INCLUDE_DIRECTORIES "${TOUPTEK_INCLUDE_DIR}")
    endif()
endif()

# Published for the parent project (what the Python package installs and reports);
# emptied without the SDK, so no path of an earlier configure survives in the cache.
if(HIK_HAVE_TOUPTEK)
    set(HIKCAMTEST_TOUPTEK_ROOT       "${TOUPTEK_ROOT}"       CACHE INTERNAL "Toupcam SDK root")
    set(HIKCAMTEST_TOUPTEK_LIB_DIR    "${TOUPTEK_LIB_DIR}"    CACHE INTERNAL "Toupcam runtime library dir")
    set(HIKCAMTEST_TOUPTEK_LIB_SUBDIR "${TOUPTEK_LIB_SUBDIR}" CACHE INTERNAL "Toupcam library sub-directory (linux/x64 | linux/arm64/glibc)")
else()
    set(HIKCAMTEST_TOUPTEK_ROOT       "" CACHE INTERNAL "Toupcam SDK root")
    set(HIKCAMTEST_TOUPTEK_LIB_DIR    "" CACHE INTERNAL "Toupcam runtime library dir")
    set(HIKCAMTEST_TOUPTEK_LIB_SUBDIR "" CACHE INTERNAL "Toupcam library sub-directory (linux/x64 | linux/arm64/glibc)")
endif()
set(HIK_HAVE_TOUPTEK ${HIK_HAVE_TOUPTEK} CACHE INTERNAL "Built with the ToupTek Toupcam SDK")

# Why there is no SDK, for the message of the Python package: one line, without
# the characters a C string literal or a CMake list would trip on.
string(REPLACE "\n" " " _touptek_reason "${_touptek_missing}")
string(REPLACE "\\" "/" _touptek_reason "${_touptek_reason}")
string(REPLACE "\"" "'" _touptek_reason "${_touptek_reason}")
string(REPLACE ";" "," _touptek_reason "${_touptek_reason}")
string(LENGTH "${_touptek_reason}" _touptek_reason_len)
if(_touptek_reason_len GREATER 400)
    string(SUBSTRING "${_touptek_reason}" 0 400 _touptek_reason)
    string(APPEND _touptek_reason "...")
endif()
set(HIK_TOUPTEK_MISSING_REASON "${_touptek_reason}" CACHE INTERNAL "Why the build has no Toupcam SDK (empty: it has one)")
