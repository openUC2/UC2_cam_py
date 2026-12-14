// Unit tests for the Galaxy SDK's error-code -> text helpers. No camera needed.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "GxError.h"
#include "GxIAPI.h"

using Catch::Matchers::StartsWith;

TEST_CASE("gxErrorString maps known codes", "[error][daheng]")
{
    CHECK(hik::gxErrorString(GX_STATUS_SUCCESS) == "success");
    CHECK(hik::gxErrorString(GX_STATUS_OFFLINE) == "device is offline");
    CHECK(hik::gxErrorString(-1004) == "device in use");   // GenTL, not in the SDK's header
    CHECK(hik::gxErrorString(12345678) == "unmapped error");
}

TEST_CASE("gxErrorLabel appends the code", "[error][daheng]")
{
    CHECK_THAT(hik::gxErrorLabel(GX_STATUS_TIMEOUT), StartsWith("timeout (-14)"));
    CHECK_THAT(hik::gxErrorLabel(-1004), StartsWith("device in use (-1004)"));
}
