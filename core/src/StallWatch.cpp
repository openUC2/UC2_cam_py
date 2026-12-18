#include "StallWatch.h"

#include <algorithm>
#include <chrono>
#include <utility>

namespace hik {

namespace {

int64_t nowNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

} // namespace

StallWatch::StallWatch(int64_t quietNs, int64_t checkNs)
    : m_quietNs(quietNs), m_checkNs(checkNs)
{
}

StallWatch::~StallWatch()
{
    stop();
}

void StallWatch::start(Probe probe, OnLost lost)
{
    stop();
    m_probe = std::move(probe);
    m_lost  = std::move(lost);
    m_lastNs.store(nowNs(), std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lk(m_mtx);
        m_stop = false;
    }
    m_thread = std::thread([this] { run(); });
}

void StallWatch::frame()
{
    m_lastNs.store(nowNs(), std::memory_order_relaxed);
}

void StallWatch::stop()
{
    {
        std::lock_guard<std::mutex> lk(m_mtx);
        m_stop = true;
    }
    m_cv.notify_all();
    if (m_thread.joinable())
    {
        m_thread.join();
    }
}

void StallWatch::run()
{
    int     failures   = 0;
    int64_t askedNs    = 0;   ///< when the last question began
    int64_t answeredNs = 0;   ///< when it ended, answered or not
    std::unique_lock<std::mutex> lk(m_mtx);
    while (!m_cv.wait_for(lk, std::chrono::nanoseconds(m_checkNs), [this] { return m_stop; }))
    {
        const int64_t last = m_lastNs.load(std::memory_order_relaxed);
        if (failures > 0 && last > askedNs)
        {
            failures = 0;   // a frame came since the failed question began: the camera is there
        }
        // After a failed question the next one follows at the next look.
        const int64_t wait = failures > 0 ? m_checkNs : m_quietNs;
        if (nowNs() - std::max(last, answeredNs) < wait)
        {
            continue;
        }
        askedNs = nowNs();
        lk.unlock();   // stop() must be able to say so while the camera is asked
        const bool answers = m_probe();
        lk.lock();
        answeredNs = nowNs();
        if (answers)
        {
            failures = 0;
            continue;
        }
        if (++failures < kFailures || m_stop)
        {
            continue;
        }
        lk.unlock();
        m_lost();
        return;
    }
}

} // namespace hik
