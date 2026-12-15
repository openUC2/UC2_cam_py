// uc2_cam_worker_touptek - camera process of uc2_cam_py for ToupTek cameras, the
// only program that loads the Toupcam SDK.
//
// Used like uc2_cam_worker (see there and CamWorker.h). `--sdk-path` prints the
// root directory of the SDK it loaded, for diagnostics.

#include "CamWorker.h"
#include "ToupTekCamera.h"
#include "ToupcamDevice.h"

namespace {

std::shared_ptr<hik::CameraBase> openCamera(const std::string& connectionType, const std::string& serial,
                                            int index, const hik::WorkerVendor::Options& options)
{
    return std::make_shared<hik::ToupTekCamera>(connectionType, serial, index,
                                                hik::ToupTekCamera::parseOptions(options));
}

std::vector<hik::DeviceSummary> listDevices()
{
    return hik::ToupTekCamera::find();
}

const hik::WorkerVendor kToupTek = { "ToupTek", &openCamera, &listDevices, &hik::ToupcamSdk::shutdown,
                                     &hik::ToupcamSdk::path };

} // namespace

int main(int argc, char** argv)
{
    return hik::cameraWorkerMain(argc, argv, &kToupTek);
}
