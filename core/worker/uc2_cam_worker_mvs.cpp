// uc2_cam_worker_mvs - camera process of uc2_cam_py for HikRobot cameras, the
// only program that loads the MVS SDK.
//
// Used like uc2_cam_worker (see there and CamWorker.h). `--sdk-path` prints the
// root directory of the SDK it loaded, for diagnostics.

#include "CamWorker.h"
#include "HikCamera.h"
#include "MvsCamera.h"

#include <stdexcept>

namespace {

void requireSdk()
{
    if (!hik::MvsCamera::initSdk())   // logs the SDK's error code
    {
        throw std::runtime_error("HikCamera: MVS SDK initialisation failed");
    }
}

std::shared_ptr<hik::CameraBase> openCamera(const std::string& connectionType, const std::string& serial,
                                            int index, const hik::WorkerVendor::Options& options)
{
    if (!options.empty())
    {
        throw std::invalid_argument("HikCamera: unexpected option '" + options.front().first + "'");
    }
    requireSdk();
    return std::make_shared<hik::HikCamera>(connectionType, serial, index);
}

std::vector<hik::DeviceSummary> listDevices()
{
    requireSdk();
    hik::MvsCamera camera;
    if (camera.enumerateDevices() < 0)
    {
        throw std::runtime_error("HikCamera: searching for cameras failed");
    }
    // The descriptions, without the SDK's own descriptors.
    return std::vector<hik::DeviceSummary>(camera.devices().begin(), camera.devices().end());
}

const hik::WorkerVendor kHikRobot = { "HikRobot", &openCamera, &listDevices, &hik::MvsCamera::finalizeSdk,
                                      &hik::MvsCamera::sdkPath };

} // namespace

int main(int argc, char** argv)
{
    return hik::cameraWorkerMain(argc, argv, &kHikRobot);
}
