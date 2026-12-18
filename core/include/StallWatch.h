#ifndef UC2HIK_STALLWATCH_H
#define UC2HIK_STALLWATCH_H

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>

/// @file StallWatch.h
/// @brief Notices a camera that stopped delivering frames and no longer answers,
///        for SDKs that do not report a broken connection themselves.
///
/// Daheng's Galaxy SDK 2.4 for ARM never calls its offline callback: an
/// unplugged camera just stops sending, and the acquisition would wait for ever.
/// The watch asks the camera only after a quiet period without frames, so a long
/// exposure or a low frame rate costs one question per quiet period, nothing more.

namespace hik {

/// One thread per acquisition that asks the camera whether it is still there
/// once no frame came for a while.
///
/// - After @c quietNs without a frame it calls the probe.
/// - If the probe answers, the next question comes a quiet period later at the
///   earliest.
/// - If it fails kFailures times in a row, without a frame in between, the
///   watch calls the loss handler once and ends.
class StallWatch
{
public:
    /// @return true if the camera still answers. Runs on the watch's thread.
    using Probe = std::function<bool()>;
    /// Called once, on the watch's thread, when the camera is gone.
    using OnLost = std::function<void()>;

    static constexpr int64_t kQuietNs  = 1000000000ll;   ///< no frame for this long: ask the camera
    static constexpr int64_t kCheckNs  = 250000000ll;    ///< how often the thread looks
    static constexpr int     kFailures = 2;              ///< failed questions in a row that mean "lost"

    /// @param quietNs see kQuietNs; tests pass shorter times
    /// @param checkNs see kCheckNs
    explicit StallWatch(int64_t quietNs = kQuietNs, int64_t checkNs = kCheckNs);
    /// Calls stop().
    ~StallWatch();

    StallWatch(const StallWatch&)            = delete;
    StallWatch& operator=(const StallWatch&) = delete;

    /// Start watching; the quiet period counts from here. A watch that still
    /// runs is stopped first.
    void start(Probe probe, OnLost lost);
    /// A frame arrived. One atomic store; called on the delivery thread.
    void frame();
    /// Stop watching. Waits for a question or a loss handler that is under
    /// way; none starts after this returns. Must not be called from the probe
    /// or the loss handler.
    void stop();

private:
    void run();

    const int64_t           m_quietNs;
    const int64_t           m_checkNs;
    std::atomic<int64_t>    m_lastNs{ 0 };   ///< steady clock of the last frame, or of start()
    std::mutex              m_mtx;
    std::condition_variable m_cv;
    bool                    m_stop = false;   ///< guarded by m_mtx
    Probe                   m_probe;
    OnLost                  m_lost;
    std::thread             m_thread;
};

} // namespace hik

#endif // UC2HIK_STALLWATCH_H
