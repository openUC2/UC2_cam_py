#ifndef UC2HIK_CAMWORKER_H
#define UC2HIK_CAMWORKER_H

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "CameraBase.h"
#include "DeviceSummary.h"

/// @file CamWorker.h
/// @brief The camera process: serves one camera to a RemoteCamera.
///
/// There is one program per camera SDK, each nothing but main() around
/// cameraWorkerMain(): uc2_cam_worker serves the cameras that need no SDK
/// (Simulated, V4L2), uc2_cam_worker_mvs those of HikRobot. An SDK that is
/// missing, crashes or brings its own copies of common libraries therefore only
/// affects its own cameras, never the application or another vendor.
///
/// A camera process opens the camera named in the first request, executes every further
/// request on it one after the other, and runs the acquisition and the disk
/// writer in its own threads. The ring buffer lives in a sealed memfd that is
/// handed to the application with every new session, so the application reads
/// the frames straight from shared memory.
///
/// Lifetime: the process ends after a Close request, on SIGTERM or SIGHUP, and
/// when the application's end of the socket closes -- which the kernel does
/// for it when the application process dies, however it dies. In every case
/// the camera is closed properly first, so a recording file is complete.
/// SIGINT is ignored: Ctrl+C in a terminal reaches the whole process group,
/// and closing the cameras is the application's business.

namespace hik {

/// The vendor behind a camera SDK, as a camera process program hands it to
/// cameraWorkerMain(). Plain functions: the core library knows no SDK.
struct WorkerVendor
{
    using Options = std::vector<std::pair<std::string, std::string>>;

    const char* name;   ///< vendor name of the Open and ListDevices requests, e.g. "HikRobot"

    /// Initialise the SDK if needed and open a camera. Throws
    /// std::invalid_argument, std::out_of_range or std::runtime_error.
    std::shared_ptr<CameraBase> (*open)(const std::string& connectionType, const std::string& serial,
                                        int index, const Options& options);
    /// Initialise the SDK if needed and search for cameras. Throws
    /// std::runtime_error if the search fails; no camera is an empty list.
    std::vector<DeviceSummary> (*list)();
    /// Finalise the SDK; called once at the end, after the camera is gone, also
    /// if open() or list() were never called.
    void (*shutdown)();
    /// Root directory of the SDK this process loaded, for `--sdk-path`.
    std::string (*sdkPath)();
};

/// Serve one camera over the SOCK_SEQPACKET socket @p sock until the
/// application closes it or goes away.
/// @param sdk the only vendor this process serves, or null: Simulated and V4L2.
/// @return the process exit code (0 on an orderly end).
int runCameraWorker(int sock, const WorkerVendor* sdk = nullptr);

/// main() of a camera process program: `--version` prints the version it was
/// built as, `--sdk-path` the SDK it loaded (only with @p sdk); otherwise the
/// socket on file descriptor 3 (or `--fd N`) is checked and served.
/// @param sdk see runCameraWorker().
/// @return the process exit code; 2 for a wrong call.
int cameraWorkerMain(int argc, char** argv, const WorkerVendor* sdk = nullptr);

} // namespace hik

#endif // UC2HIK_CAMWORKER_H
