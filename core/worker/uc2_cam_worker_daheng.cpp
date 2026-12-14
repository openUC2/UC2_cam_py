// uc2_cam_worker_daheng - camera process of uc2_cam_py for Daheng cameras, the
// only program that loads the Galaxy SDK.
//
// Used like uc2_cam_worker (see there and CamWorker.h). `--sdk-path` prints the
// root directory of the SDK it loaded, for diagnostics.

#include "CamWorker.h"
#include "DahengCamera.h"
#include "GxDevice.h"

namespace {

std::shared_ptr<hik::CameraBase> openCamera(const std::string& connectionType, const std::string& serial,
                                            int index, const hik::WorkerVendor::Options& options)
{
    return std::make_shared<hik::DahengCamera>(connectionType, serial, index,
                                               hik::DahengCamera::parseOptions(options));
}

std::vector<hik::DeviceSummary> listDevices()
{
    return hik::DahengCamera::find();
}

const hik::WorkerVendor kDaheng = { "Daheng", &openCamera, &listDevices, &hik::GxSdk::shutdown,
                                    &hik::GxSdk::path };

} // namespace

int main(int argc, char** argv)
{
    return hik::cameraWorkerMain(argc, argv, &kDaheng);
}
