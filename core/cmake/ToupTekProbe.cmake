# ---------------------------------------------------------------------------
# Does the Toupcam SDK found by ToupTekSdk.cmake fit this code?
#
#   hik_touptek_probe(<out>)   sets <out> to "" if it does, else to the first error
#
# Works like DahengProbe.cmake: compile the sources that use the SDK, then link a
# tiny program against libtoupcam. The result is cached under a signature of SDK,
# sources and compiler, so an unchanged tree is not probed again.
#
# Expects TOUPTEK_ROOT, TOUPTEK_INCLUDE_DIR, TOUPTEK_LIB_DIR and TOUPTEK_LIBRARY.
# ---------------------------------------------------------------------------
include_guard(GLOBAL)

get_filename_component(_HIK_TOUPTEK_PROBE_CORE "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(_HIK_TOUPTEK_PROBE_FILE "${CMAKE_CURRENT_LIST_FILE}")

function(hik_touptek_probe out)
    set(core "${_HIK_TOUPTEK_PROBE_CORE}")
    set(sources src/ToupcamDevice.cpp src/ToupcamError.cpp src/ToupTekCamera.cpp)
    set(headers include/ToupcamDevice.h include/ToupcamError.h include/ToupTekCamera.h include/DeviceSummary.h)

    # Signature: which SDK, which code, which compiler - and this check itself.
    file(TIMESTAMP "${TOUPTEK_INCLUDE_DIR}/toupcam.h" header_time "%s")
    file(TIMESTAMP "${TOUPTEK_LIBRARY}" lib_time "%s")
    set(sig "${TOUPTEK_ROOT}|${header_time}|${lib_time}")
    string(APPEND sig "|${CMAKE_CXX_COMPILER}|${CMAKE_CXX_COMPILER_VERSION}|${CMAKE_CXX_FLAGS}")
    foreach(f IN LISTS sources headers)
        file(SHA1 "${core}/${f}" hash)
        string(APPEND sig "|${hash}")
    endforeach()
    file(SHA1 "${_HIK_TOUPTEK_PROBE_FILE}" hash)
    string(APPEND sig "|${hash}")
    string(SHA1 sig "${sig}")
    if(DEFINED HIK_TOUPTEK_PROBE_SIGNATURE AND HIK_TOUPTEK_PROBE_SIGNATURE STREQUAL sig)
        set(${out} "${HIK_TOUPTEK_PROBE_ERROR}" PARENT_SCOPE)
        return()
    endif()

    message(STATUS "Checking that the Toupcam SDK in ${TOUPTEK_ROOT} fits this code")
    set(bin "${CMAKE_CURRENT_BINARY_DIR}/touptek_probe")
    set(error "")

    # 1. Compile the SDK users.
    list(TRANSFORM sources PREPEND "${core}/")
    set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
    try_compile(_hik_touptek_compiles "${bin}/compile"
        SOURCES ${sources}
        CMAKE_FLAGS "-DINCLUDE_DIRECTORIES=${core}/include;${TOUPTEK_INCLUDE_DIR}"
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        OUTPUT_VARIABLE log)
    set(ok ${_hik_touptek_compiles})
    unset(_hik_touptek_compiles CACHE)

    # 2. Link against the library (a library of another architecture fails here).
    if(ok)
        file(WRITE "${bin}/link_probe.cpp"
            "#include \"toupcam.h\"\n"
            "int main()\n"
            "{\n"
            "    return Toupcam_Version() != nullptr ? 0 : 1;\n"
            "}\n")
        set(CMAKE_TRY_COMPILE_TARGET_TYPE EXECUTABLE)
        try_compile(_hik_touptek_links "${bin}/link"
            SOURCES "${bin}/link_probe.cpp"
            CMAKE_FLAGS "-DINCLUDE_DIRECTORIES=${TOUPTEK_INCLUDE_DIR}"
            LINK_LIBRARIES "${TOUPTEK_LIBRARY}"
            CXX_STANDARD 17
            OUTPUT_VARIABLE log)
        set(ok ${_hik_touptek_links})
        unset(_hik_touptek_links CACHE)
    endif()

    if(NOT ok)
        # The first line that names the problem: a compiler diagnostic (some
        # locales translate "error:"), or a linker complaint.
        string(REPLACE "\n" ";" lines "${log}")
        foreach(line IN LISTS lines)
            if(line MATCHES "[Ee]rror:|Fehler:|undefined reference|cannot find|incompatible|file format not recognized")
                string(STRIP "${line}" error)
                break()
            endif()
        endforeach()
        if(NOT error)
            set(error "the probe build failed (see CMakeFiles/CMakeConfigureLog.yaml)")
        endif()
    endif()

    set(HIK_TOUPTEK_PROBE_SIGNATURE "${sig}" CACHE INTERNAL "Inputs of the last Toupcam SDK check")
    set(HIK_TOUPTEK_PROBE_ERROR "${error}" CACHE INTERNAL "Result of the last Toupcam SDK check")
    set(${out} "${error}" PARENT_SCOPE)
endfunction()
