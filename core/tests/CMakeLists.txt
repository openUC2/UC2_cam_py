# ---------------------------------------------------------------------------
# C++ unit tests, built with Catch2 v3: hikcam_core_tests for everything without
# a camera SDK, hikcam_mvs_tests for the MVS SDK's side, hikcam_daheng_tests for
# the Galaxy SDK's and hikcam_touptek_tests for the Toupcam SDK's (each only in a
# build with it).
#
# Enabled from the parent via -DHIK_BUILD_TESTS=ON. Catch2 is fetched at
# configure time (needs network once, then it is cached in the build tree).
# The unit tier needs no camera; add -DHIK_ENABLE_HARDWARE_TESTS=ON to also
# build the tests that open and grab from a physically connected device.
# ---------------------------------------------------------------------------
include(FetchContent)
FetchContent_Declare(
    Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG        v3.5.2
    GIT_SHALLOW    TRUE)
FetchContent_MakeAvailable(Catch2)

# Provide catch_discover_tests().
list(APPEND CMAKE_MODULE_PATH "${catch2_SOURCE_DIR}/extras")
include(Catch)

# No-camera unit tests (always built when HIK_BUILD_TESTS is ON).
set(HIK_TEST_SOURCES
    test_imagewindow.cpp
    test_log.cpp
    test_camera_helpers.cpp
    test_framegaplog.cpp
    test_stallwatch.cpp
    test_simcamera.cpp
    test_polar_mosaic.cpp
    test_ringbuffer.cpp
    test_ringbuffer_stream.cpp
    test_ringbuffer_mt.cpp
    test_ringbuffer_shm.cpp
    test_camipc.cpp
    test_worker.cpp
    test_image_convert.cpp)

# The V4L2 layer (USB webcams): only in a build with it.
if(HIK_HAVE_V4L2)
    list(APPEND HIK_TEST_SOURCES test_v4l2.cpp)
endif()

# Camera-dependent integration tests (opt-in).
if(HIK_ENABLE_HARDWARE_TESTS AND HIK_HAVE_V4L2)
    list(APPEND HIK_TEST_SOURCES test_v4l2_hw.cpp)   # SKIPs without a USB webcam
endif()

add_executable(hikcam_core_tests ${HIK_TEST_SOURCES})
target_link_libraries(hikcam_core_tests PRIVATE
    ${HIK_CAM_CORE_TARGET_NAME}
    Catch2::Catch2WithMain)
# test_image_convert.cpp tests the kernel sets of convertToRgba() one by one
# (ImageConvertKernels.h, internal to the library).
target_include_directories(hikcam_core_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../src")

# test_worker.cpp starts the real camera process, a stand-in that reports
# the wrong software version (fake_worker.cpp), one whose camera gets
# "unplugged" (unplug_worker.cpp) and one whose camera never finishes closing
# (hang_worker.cpp).
add_executable(uc2_cam_fake_worker fake_worker.cpp)
target_link_libraries(uc2_cam_fake_worker PRIVATE ${HIK_CAM_CORE_TARGET_NAME})
add_executable(uc2_cam_unplug_worker unplug_worker.cpp)
target_link_libraries(uc2_cam_unplug_worker PRIVATE ${HIK_CAM_CORE_TARGET_NAME})
add_executable(uc2_cam_hang_worker hang_worker.cpp)
target_link_libraries(uc2_cam_hang_worker PRIVATE ${HIK_CAM_CORE_TARGET_NAME})

add_dependencies(hikcam_core_tests uc2_cam_worker uc2_cam_fake_worker uc2_cam_unplug_worker uc2_cam_hang_worker)
target_compile_definitions(hikcam_core_tests PRIVATE
    UC2_CAM_WORKER_PATH="$<TARGET_FILE:uc2_cam_worker>"
    UC2_CAM_FAKE_WORKER_PATH="$<TARGET_FILE:uc2_cam_fake_worker>"
    UC2_CAM_UNPLUG_WORKER_PATH="$<TARGET_FILE:uc2_cam_unplug_worker>"
    UC2_CAM_HANG_WORKER_PATH="$<TARGET_FILE:uc2_cam_hang_worker>")

# Everything that uses the MVS SDK, in this process or in uc2_cam_worker_mvs.
if(HIK_HAVE_MVS)
    set(HIK_MVS_TEST_SOURCES
        test_mvserror.cpp
        test_mvs_pixelformats.cpp
        test_sdk_smoke.cpp
        test_roi_align.cpp
        test_worker_mvs.cpp)
    if(HIK_ENABLE_HARDWARE_TESTS)
        list(APPEND HIK_MVS_TEST_SOURCES test_capture_hw.cpp)   # SKIPs without a camera
    endif()
    add_executable(hikcam_mvs_tests ${HIK_MVS_TEST_SOURCES})
    target_link_libraries(hikcam_mvs_tests PRIVATE hikcam_mvs Catch2::Catch2WithMain)
    set_target_properties(hikcam_mvs_tests PROPERTIES BUILD_RPATH "${MVS_LIB_DIR}")
    add_dependencies(hikcam_mvs_tests uc2_cam_worker_mvs)
    target_compile_definitions(hikcam_mvs_tests PRIVATE
        UC2_CAM_WORKER_MVS_PATH="$<TARGET_FILE:uc2_cam_worker_mvs>")
endif()

# The same for the Galaxy SDK and uc2_cam_worker_daheng.
if(HIK_HAVE_DAHENG)
    set(HIK_DAHENG_TEST_SOURCES
        test_gxerror.cpp
        test_worker_daheng.cpp)
    if(HIK_ENABLE_HARDWARE_TESTS)
        list(APPEND HIK_DAHENG_TEST_SOURCES test_daheng_hw.cpp)   # SKIPs without a camera
    endif()
    add_executable(hikcam_daheng_tests ${HIK_DAHENG_TEST_SOURCES})
    target_link_libraries(hikcam_daheng_tests PRIVATE hikcam_daheng Catch2::Catch2WithMain)
    set_target_properties(hikcam_daheng_tests PROPERTIES BUILD_RPATH "${DAHENG_LIB_DIR}")
    add_dependencies(hikcam_daheng_tests uc2_cam_worker_daheng)
    target_compile_definitions(hikcam_daheng_tests PRIVATE
        UC2_CAM_WORKER_DAHENG_PATH="$<TARGET_FILE:uc2_cam_worker_daheng>")
endif()

# The same for the Toupcam SDK and uc2_cam_worker_touptek. Without a camera and
# without a stand-in for the SDK: the real library, its model table included.
if(HIK_HAVE_TOUPTEK)
    set(HIK_TOUPTEK_TEST_SOURCES test_touptek.cpp)
    if(HIK_ENABLE_HARDWARE_TESTS)
        list(APPEND HIK_TOUPTEK_TEST_SOURCES test_touptek_hw.cpp)   # SKIPs without a camera
    endif()
    add_executable(hikcam_touptek_tests ${HIK_TOUPTEK_TEST_SOURCES})
    target_link_libraries(hikcam_touptek_tests PRIVATE hikcam_touptek Catch2::Catch2WithMain)
    set_target_properties(hikcam_touptek_tests PROPERTIES BUILD_RPATH "${TOUPTEK_LIB_DIR}")
    add_dependencies(hikcam_touptek_tests uc2_cam_worker_touptek)
    target_compile_definitions(hikcam_touptek_tests PRIVATE
        UC2_CAM_WORKER_TOUPTEK_PATH="$<TARGET_FILE:uc2_cam_worker_touptek>")
endif()

# Register each Catch2 TEST_CASE with CTest so `ctest` lists them individually.
#
# SKIP_RETURN_CODE 4: Catch2 exits with 4 when every test case in the run was
# skipped. The [hardware] tests do exactly that when no camera is connected
# (SKIP("no HikRobot/MVS camera connected") in test_capture_hw.cpp). Without
# this property CTest reads the non-zero exit code as a failure and the suite
# goes red on any machine without a camera attached.
catch_discover_tests(hikcam_core_tests
    PROPERTIES SKIP_RETURN_CODE 4)
if(HIK_HAVE_MVS)
    catch_discover_tests(hikcam_mvs_tests
        PROPERTIES SKIP_RETURN_CODE 4)
endif()
if(HIK_HAVE_DAHENG)
    # The Galaxy SDK cannot run under ThreadSanitizer: GXCloseLib() waits for a
    # thread of the SDK with pthread_kill(thread, 0) until that returns ESRCH.
    # glibc keeps that answer for programs linked before 2.34 only; TSan's
    # interceptor calls today's version, which returns 0, so the wait never ends.
    set(_daheng_test_spec "")
    if("thread" IN_LIST HIK_SANITIZERS)
        message(STATUS "HIK: ThreadSanitizer -> no tests that load the Galaxy SDK")
        set(_daheng_test_spec TEST_SPEC "~[sdk]~[hardware]")
    endif()
    catch_discover_tests(hikcam_daheng_tests ${_daheng_test_spec}
        PROPERTIES SKIP_RETURN_CODE 4)
endif()
if(HIK_HAVE_TOUPTEK)
    catch_discover_tests(hikcam_touptek_tests
        PROPERTIES SKIP_RETURN_CODE 4)
endif()
