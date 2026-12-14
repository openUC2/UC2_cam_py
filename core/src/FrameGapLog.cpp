#include "FrameGapLog.h"

#include "hikLog.h"

#include <utility>

namespace hik {

uint64_t framesDroppedBetween(uint32_t last, uint32_t next)
{
    return next > last ? static_cast<uint64_t>(next) - last - 1 : 0;
}

FrameGapLog::FrameGapLog(std::string source)
    : m_source(std::move(source))
{
}

void FrameGapLog::reset()
{
    std::lock_guard<std::mutex> lk(m_mtx);
    m_lost.store(0);
    m_unlogged = 0;
    m_logged   = false;
    m_haveSeq  = false;
}

void FrameGapLog::restartSequence()
{
    std::lock_guard<std::mutex> lk(m_mtx);
    m_haveSeq = false;
}

void FrameGapLog::note(uint32_t sequence, int64_t nowNs)
{
    std::lock_guard<std::mutex> lk(m_mtx);
    const uint64_t gap = m_haveSeq ? framesDroppedBetween(m_lastSeq, sequence) : 0;
    if (gap != 0)
    {
        m_lost.fetch_add(gap);
        m_unlogged += gap;
        if (!m_logged)
        {
            WARN(m_source + ": the camera dropped " + std::to_string(gap) + " frame(s) before frame "
                 + std::to_string(sequence) + ": the host did not take them in time (wait policy, a held "
                 "image, a busy system), or the camera is faster than its connection; further losses are "
                 "summarised every 5 s");
            m_logged    = true;
            m_unlogged  = 0;
            m_lastLogNs = nowNs;
        }
        else if (nowNs - m_lastLogNs >= kIntervalNs)
        {
            WARN(m_source + ": the camera dropped " + std::to_string(m_unlogged) + " more frame(s) ("
                 + std::to_string(m_lost.load()) + " since the start)");
            m_unlogged  = 0;
            m_lastLogNs = nowNs;
        }
    }
    m_lastSeq = sequence;
    m_haveSeq = true;
}

void FrameGapLog::logSummary()
{
    std::lock_guard<std::mutex> lk(m_mtx);
    const uint64_t lost = m_lost.load();
    if (lost != 0)
    {
        WARN(m_source + ": the camera dropped " + std::to_string(lost) + " frame(s) in this acquisition"
             + (m_unlogged != 0 ? " (" + std::to_string(m_unlogged) + " since the last report)"
                                : std::string()));
    }
    m_unlogged = 0;
}

} // namespace hik
