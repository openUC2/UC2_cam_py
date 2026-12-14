#ifndef UC2HIK_GXERROR_H
#define UC2HIK_GXERROR_H

#include <string>

namespace hik {

/// Human-readable description of a Galaxy SDK return code. Covers the SDK's own
/// codes and those of the GenTL producers below it (-1001 and down), which the
/// SDK passes on although its header does not list them.
std::string gxErrorString(int code);

/// The same with the code, e.g. "device in use (-1004)", plus what the SDK says
/// about its last error if that is this one. For log messages.
std::string gxErrorLabel(int code);

} // namespace hik

#endif // UC2HIK_GXERROR_H
