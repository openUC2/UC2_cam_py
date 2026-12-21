#ifndef UC2HIK_TEST_GALAXY_SDK_H
#define UC2HIK_TEST_GALAXY_SDK_H

// For the tests that start Daheng's SDK.

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <system_error>

#include "GxDevice.h"

namespace testgx {

/// Whether this machine has a USB bus at all, with or without a device on it.
inline bool hasUsbBus()
{
    std::error_code                           ec;
    const std::filesystem::directory_iterator bus("/dev/bus/usb", ec);
    return !ec && bus != std::filesystem::directory_iterator();
}

/// Start the Galaxy SDK, or SKIP where it cannot start: without a USB bus, as in
/// the virtual machines of GitHub Actions, GXInitLib fails with -1. With a bus a
/// failure is one: the test goes on and reports it.
inline void startSdkOrSkip()
{
    if (!hik::GxSdk::init() && !hasUsbBus())
    {
        SKIP("Daheng's SDK does not start on a machine without a USB bus");
    }
}

} // namespace testgx

#endif // UC2HIK_TEST_GALAXY_SDK_H
