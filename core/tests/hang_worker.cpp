// A camera process whose camera never finishes closing, for test_worker.cpp: a
// simulated camera whose doClose() hangs, the way an SDK may after an unplug.
// The process must end by itself once ipc::kReleaseMs has passed after Close.

#include <chrono>
#include <thread>

#include "CamWorker.h"
#include "SimCamera.h"

namespace {

class HangingCamera : public hik::SimCamera
{
public:
    using hik::SimCamera::SimCamera;
    ~HangingCamera() override { close(); }

protected:
    void doClose() override
    {
        hik::SimCamera::doClose();
        std::this_thread::sleep_for(std::chrono::minutes(10));   // "the SDK hangs"
    }
};

std::shared_ptr<hik::CameraBase> openCamera(const std::string&, const std::string&, int,
                                            const hik::WorkerVendor::Options&)
{
    hik::SimCamera::Options options;
    options.sensorWidth  = 400;
    options.sensorHeight = 200;
    options.frameRate    = 100.0;
    return std::make_shared<HangingCamera>(options);
}

const hik::WorkerVendor kHanging = { "Hanging", &openCamera,
                                     [] { return std::vector<hik::DeviceSummary>(); },
                                     [] {}, [] { return std::string(); } };

} // namespace

int main(int argc, char** argv)
{
    return hik::cameraWorkerMain(argc, argv, &kHanging);
}
