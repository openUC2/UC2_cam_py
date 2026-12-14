// A camera process whose camera is "unplugged" 0.3 s after every start, for
// test_worker.cpp: a simulated camera that reports its own loss from another
// thread, the way the SDKs and V4L2 do. The process itself lives on.

#include <chrono>
#include <thread>

#include "CamWorker.h"
#include "SimCamera.h"

namespace {

class UnpluggedCamera : public hik::SimCamera
{
public:
    using hik::SimCamera::SimCamera;
    ~UnpluggedCamera() override { endThreads(); }

protected:
    bool doStartStream() override
    {
        endThreads();
        if (!hik::SimCamera::doStartStream())
        {
            return false;
        }
        m_thread = std::thread([this] {
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            reportDeviceLost("unplugged (test)");
        });
        return true;
    }

    void doStopStream() override { endThreads(); }

private:
    /// Also before a restart and at the end: after a loss nobody calls doStopStream().
    void endThreads()
    {
        if (m_thread.joinable()) { m_thread.join(); }
        hik::SimCamera::doStopStream();
    }

    std::thread m_thread;
};

std::shared_ptr<hik::CameraBase> openCamera(const std::string&, const std::string&, int,
                                            const hik::WorkerVendor::Options&)
{
    hik::SimCamera::Options options;
    options.sensorWidth  = 400;
    options.sensorHeight = 200;
    return std::make_shared<UnpluggedCamera>(options);
}

const hik::WorkerVendor kUnplugged = { "Unplugged", &openCamera,
                                       [] { return std::vector<hik::DeviceSummary>(); },
                                       [] {}, [] { return std::string(); } };

} // namespace

int main(int argc, char** argv)
{
    return hik::cameraWorkerMain(argc, argv, &kUnplugged);
}
