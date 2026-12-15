#include "ToupcamError.h"

#include <cstdint>
#include <cstdio>

namespace hik {

std::string toupcamErrorString(int hr)
{
    switch (static_cast<uint32_t>(hr))
    {
    case 0x00000000u: return "success";
    case 0x00000001u: return "success, nothing to change";
    case 0x8000ffffu: return "unexpected, e.g. not allowed while the camera is running";
    case 0x80004001u: return "not supported by this camera";
    case 0x8007000eu: return "out of memory";
    case 0x80070057u: return "invalid argument";
    case 0x80004002u: return "interface not supported";
    case 0x80004003u: return "invalid pointer";
    case 0x80004005u: return "generic failure";
    case 0x80070005u: return "access denied";
    case 0x8001010eu: return "not allowed in a callback of the SDK";
    case 0x8007001fu: return "device not functioning (disconnected?)";
    case 0x800700aau: return "busy";
    case 0x8000000au: return "pending, data not yet available";
    case 0x8001011fu: return "timeout";
    case 0x80072743u: return "network unreachable";
    case 0x800704c7u: return "cancelled";
    default:          return hr >= 0 ? "success" : "unmapped error";
    }
}

std::string toupcamErrorLabel(int hr)
{
    char code[16];
    std::snprintf(code, sizeof(code), "0x%08x", static_cast<unsigned>(hr));
    return toupcamErrorString(hr) + " (" + code + ")";
}

} // namespace hik
