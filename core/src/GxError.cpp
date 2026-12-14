#include "GxError.h"

#include <cstddef>

#include "GxIAPI.h"

namespace hik {

std::string gxErrorString(int code)
{
    switch (code)
    {
    case GX_STATUS_SUCCESS:           return "success";
    case GX_STATUS_ERROR:             return "unspecified internal error";
    case GX_STATUS_NOT_FOUND_TL:      return "GenTL producer (.cti) not found";
    case GX_STATUS_NOT_FOUND_DEVICE:  return "device not found";
    case GX_STATUS_OFFLINE:           return "device is offline";
    case GX_STATUS_INVALID_PARAMETER: return "invalid parameter";
    case GX_STATUS_INVALID_HANDLE:    return "invalid handle";
    case GX_STATUS_INVALID_CALL:      return "call not allowed in this state";
    case GX_STATUS_INVALID_ACCESS:    return "no access (not writable now, or opened in another mode)";
    case GX_STATUS_NEED_MORE_BUFFER:  return "buffer too small";
    case GX_STATUS_ERROR_TYPE:        return "feature is of another type";
    case GX_STATUS_OUT_OF_RANGE:      return "value out of range";
    case GX_STATUS_NOT_IMPLEMENTED:   return "not supported by the device";
    case GX_STATUS_NOT_INIT_API:      return "SDK not initialised";
    case GX_STATUS_TIMEOUT:           return "timeout";
    // GenTL standard, GC_ERROR; only the ones a user can meet.
    case -1001: return "transport layer error";
    case -1004: return "device in use";
    case -1005: return "access denied";
    case -1010: return "transport layer input/output error";
    case -1011: return "transport layer timeout";
    case -1020: return "out of transport layer resources";
    case -1021: return "out of memory";
    case -1022: return "transport layer busy";
    default:    return "unmapped error";
    }
}

std::string gxErrorLabel(int code)
{
    std::string label = gxErrorString(code) + " (" + std::to_string(code) + ")";
    GX_STATUS last       = GX_STATUS_SUCCESS;
    char      text[1024] = "";
    size_t    size       = sizeof(text);
    if (GXGetLastError(&last, text, &size) == GX_STATUS_SUCCESS && last == code && text[0] != '\0')
    {
        text[sizeof(text) - 1] = '\0';
        label += ": ";
        label += text;
    }
    return label;
}

} // namespace hik
