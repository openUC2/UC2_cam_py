#ifndef UC2HIK_TOUPCAMERROR_H
#define UC2HIK_TOUPCAMERROR_H

#include <string>

namespace hik {

/// Human-readable description of a return code of the Toupcam SDK. The codes are
/// Windows HRESULTs (E_ACCESSDENIED, ...); on Linux the SDK's header defines
/// their names only on request, so they are listed here by value.
std::string toupcamErrorString(int hr);

/// The same with the code, e.g. "access denied (0x80070005)". For log messages.
std::string toupcamErrorLabel(int hr);

} // namespace hik

#endif // UC2HIK_TOUPCAMERROR_H
