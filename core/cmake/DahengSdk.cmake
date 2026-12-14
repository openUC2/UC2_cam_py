# ---------------------------------------------------------------------------
# Locate the Daheng Galaxy SDK - optional, like the MVS SDK of HikRobot.
# It ships with the project in External/daheng/Galaxy/<x86_64|aarch64> (filled
# by `uv run fetch_daheng`, see External/daheng/README.md). An installation made
# by Daheng's own installer is deliberately not searched for: only
# -DDAHENG_ROOT=/path overrides the bundle.
#
#   HIK_DAHENG  AUTO  use the SDK if it is there and fits, else build without it
#                     (default; also when -DDAHENG_ROOT points somewhere unusable)
#               ON    the SDK is required: missing or unfit is an error
#               OFF   build without it, do not even look
#
# DAHENG_ROOT holds inc/ and lib/x86_64 or lib/armv8, as in Daheng's package.
# The bundle has one such tree per architecture, because the two packages are of
# different versions: their headers differ, also in the layout of structures.
#
# Result: HIK_HAVE_DAHENG (ON/OFF) and, for the parent project, the cache
# entries HIKCAMTEST_DAHENG_* and HIK_DAHENG_MISSING_REASON ("" with the SDK).
# With it: the imported target hik_galaxy_sdk and DAHENG_LIB_DIR.
# ---------------------------------------------------------------------------
include_guard(GLOBAL)

set(HIK_DAHENG "AUTO" CACHE STRING "Daheng Galaxy SDK: AUTO (use it if found and fitting), ON (required) or OFF (without)")
set_property(CACHE HIK_DAHENG PROPERTY STRINGS AUTO ON OFF)
string(TOUPPER "${HIK_DAHENG}" _daheng_mode)
if(NOT _daheng_mode MATCHES "^(AUTO|ON|OFF)$")
    message(FATAL_ERROR "HIK_DAHENG must be AUTO, ON or OFF, got '${HIK_DAHENG}'")
endif()

# `uv run fetch_daheng` adds Galaxy/ later on: the next build then re-configures
# by itself and picks the SDK up.
get_filename_component(_daheng_external "${CMAKE_CURRENT_LIST_DIR}/../../External/daheng" ABSOLUTE)
if(IS_DIRECTORY "${_daheng_external}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_daheng_external}")
endif()

set(HIK_HAVE_DAHENG OFF)
set(DAHENG_LIB_SUBDIR "")
set(_daheng_missing "")
if(_daheng_mode STREQUAL "OFF")
    set(_daheng_missing "HIK_DAHENG=OFF")
    message(STATUS "HIK_DAHENG=OFF: building without Daheng support")
else()
    string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" _daheng_cpu)
    if(_daheng_cpu MATCHES "^(x86_64|amd64)$")
        set(_daheng_bundle "x86_64")
        set(DAHENG_LIB_SUBDIR "lib/x86_64")
    elseif(_daheng_cpu MATCHES "^(aarch64|arm64)$")
        set(_daheng_bundle "aarch64")
        set(DAHENG_LIB_SUBDIR "lib/armv8")
    else()
        set(_daheng_bundle "")
        set(_daheng_missing "there are no Galaxy libraries for processor '${CMAKE_SYSTEM_PROCESSOR}' (supported: x86_64, aarch64)")
    endif()

    if(DAHENG_ROOT)
        set(_daheng_source "-DDAHENG_ROOT=${DAHENG_ROOT}")
        set(_daheng_hint
            "Point DAHENG_ROOT at a complete SDK that fits this code (inc/, lib/x86_64 or lib/armv8), or leave "
            "it unset to use External/daheng/Galaxy (`uv run fetch_daheng`, see External/daheng/README.md).")
    else()
        set(DAHENG_ROOT "${_daheng_external}/Galaxy/${_daheng_bundle}")
        set(_daheng_source "bundled")
        set(_daheng_hint
            "Put Daheng's Galaxy Linux packages into External/daheng and run `uv run fetch_daheng` (see "
            "External/daheng/README.md), or point -DDAHENG_ROOT at an SDK tree (inc/, lib/x86_64 or lib/armv8).")
    endif()
    set(DAHENG_INCLUDE_DIR "${DAHENG_ROOT}/inc")
    set(DAHENG_LIB_DIR "${DAHENG_ROOT}/${DAHENG_LIB_SUBDIR}")
    set(DAHENG_LIBRARY "${DAHENG_LIB_DIR}/libgxiapi.so")

    if(NOT _daheng_missing)
        # The GenTL producers (.cti) are loaded by libgxiapi itself at run time, from its own directory.
        foreach(_file IN ITEMS "${DAHENG_INCLUDE_DIR}/GxIAPI.h" "${DAHENG_LIBRARY}" "${DAHENG_LIB_DIR}/GxU3VTL.cti")
            if(NOT EXISTS "${_file}")
                set(_daheng_missing "${_file} is missing")
                break()
            endif()
        endforeach()
    endif()

    if(NOT _daheng_missing)
        include("${CMAKE_CURRENT_LIST_DIR}/DahengProbe.cmake")
        hik_daheng_probe(_daheng_probe_error)
        if(_daheng_probe_error)
            set(_daheng_missing "the SDK in ${DAHENG_ROOT} does not fit this code: ${_daheng_probe_error}")
        endif()
    endif()

    if(_daheng_missing)
        if(_daheng_mode STREQUAL "ON")
            message(FATAL_ERROR "Galaxy SDK (${_daheng_source}) not usable: ${_daheng_missing}.\n" ${_daheng_hint})
        endif()
        # No warning for a project that never had the SDK: most users have no Daheng camera.
        set(_daheng_level STATUS)
        if(NOT _daheng_source STREQUAL "bundled" OR IS_DIRECTORY "${DAHENG_ROOT}")
            set(_daheng_level WARNING)
        endif()
        string(CONCAT _daheng_text "Galaxy SDK (${_daheng_source}) not usable: ${_daheng_missing}.\n"
            "Building WITHOUT Daheng support - the other vendors are not affected.\n"
            ${_daheng_hint} " Then build again (re-install the Python package).")
        message(${_daheng_level} "${_daheng_text}")
    else()
        set(HIK_HAVE_DAHENG ON)
        set(DAHENG_VERSION "unknown")
        if(EXISTS "${DAHENG_ROOT}/VERSION")
            file(STRINGS "${DAHENG_ROOT}/VERSION" _daheng_line REGEX "^sdk=")
            string(REPLACE "sdk=" "" DAHENG_VERSION "${_daheng_line}")
        endif()
        message(STATUS "Using Galaxy SDK ${DAHENG_VERSION} (${_daheng_source}): ${DAHENG_ROOT}")

        # An imported target, for one reason: libgxiapi.so has no SONAME, so linking it
        # by its path would write that path into the program. IMPORTED_NO_SONAME makes
        # CMake link it as -L<dir> -lgxiapi; the program finds it through its rpath.
        add_library(hik_galaxy_sdk SHARED IMPORTED)
        set_target_properties(hik_galaxy_sdk PROPERTIES
            IMPORTED_LOCATION "${DAHENG_LIBRARY}"
            IMPORTED_NO_SONAME ON
            INTERFACE_INCLUDE_DIRECTORIES "${DAHENG_INCLUDE_DIR}")
    endif()
endif()

# Published for the parent project (what the Python package installs and reports);
# emptied without the SDK, so no path of an earlier configure survives in the cache.
if(HIK_HAVE_DAHENG)
    set(HIKCAMTEST_DAHENG_ROOT       "${DAHENG_ROOT}"       CACHE INTERNAL "Galaxy SDK root")
    set(HIKCAMTEST_DAHENG_LIB_DIR    "${DAHENG_LIB_DIR}"    CACHE INTERNAL "Galaxy runtime library dir")
    set(HIKCAMTEST_DAHENG_LIB_SUBDIR "${DAHENG_LIB_SUBDIR}" CACHE INTERNAL "Galaxy library sub-directory (lib/x86_64 | lib/armv8)")
else()
    set(HIKCAMTEST_DAHENG_ROOT       "" CACHE INTERNAL "Galaxy SDK root")
    set(HIKCAMTEST_DAHENG_LIB_DIR    "" CACHE INTERNAL "Galaxy runtime library dir")
    set(HIKCAMTEST_DAHENG_LIB_SUBDIR "" CACHE INTERNAL "Galaxy library sub-directory (lib/x86_64 | lib/armv8)")
endif()
set(HIK_HAVE_DAHENG ${HIK_HAVE_DAHENG} CACHE INTERNAL "Built with the Daheng Galaxy SDK")

# Why there is no SDK, for the message of the Python package: one line, without
# the characters a C string literal or a CMake list would trip on.
string(REPLACE "\n" " " _daheng_reason "${_daheng_missing}")
string(REPLACE "\\" "/" _daheng_reason "${_daheng_reason}")
string(REPLACE "\"" "'" _daheng_reason "${_daheng_reason}")
string(REPLACE ";" "," _daheng_reason "${_daheng_reason}")
string(LENGTH "${_daheng_reason}" _daheng_reason_len)
if(_daheng_reason_len GREATER 400)
    string(SUBSTRING "${_daheng_reason}" 0 400 _daheng_reason)
    string(APPEND _daheng_reason "...")
endif()
set(HIK_DAHENG_MISSING_REASON "${_daheng_reason}" CACHE INTERNAL "Why the build has no Galaxy SDK (empty: it has one)")
