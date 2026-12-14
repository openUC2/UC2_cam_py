#ifndef UC2HIK_FRAMEGAPLOG_H
#define UC2HIK_FRAMEGAPLOG_H

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

/// @file FrameGapLog.h
/// @brief Counts and logs the frames a device dropped, from the gaps in its
///        frame counter.
///
/// Such frames never reach the host: they are in no ring, in no file and in
/// none of their counters, and the ring's own sequence goes on without a gap.
/// Under FullPolicy::Wait this is where frames are lost when the disk or a held
/// image holds the camera back.

namespace hik {

/// Frames dropped between two delivered frames with the device counters @p last
/// and @p next: next - last - 1, or 0 if next does not follow last (a restarted
/// stream or a counter that wrapped counts from the start again).
uint64_t framesDroppedBetween(uint32_t last, uint32_t next);

/// Loss counter of one device stream. The first loss is logged (WARNING) at
/// once, further ones are summarised at most every 5 s, the total in
/// logSummary(). The time is passed in, so tests need not wait.
class FrameGapLog
{
public:
    static const int64_t kIntervalNs = 5000000000ll;

    /// @param source prefix of the log messages, e.g. "V4l2Camera"
    explicit FrameGapLog(std::string source);

    /// A new acquisition: no losses yet, no frame seen yet.
    void reset();
    /// The device stream was restarted within the acquisition: its counter
    /// starts again, the losses so far stay.
    void restartSequence();
    /// The device delivered the frame with the counter @p sequence at @p nowNs
    /// (monotonic ns).
    void note(uint32_t sequence, int64_t nowNs);
    /// Log the total of the acquisition, if anything was lost.
    void logSummary();

    /// @return frames lost since the last reset().
    uint64_t lost() const { return m_lost.load(); }

private:
    const std::string     m_source;
    std::mutex            m_mtx;   ///< note() runs on the delivery thread, the rest on the control thread
    std::atomic<uint64_t> m_lost{ 0 };
    uint64_t              m_unlogged  = 0;
    int64_t               m_lastLogNs = 0;
    uint32_t              m_lastSeq   = 0;
    bool                  m_haveSeq   = false;
    bool                  m_logged    = false;
};

} // namespace hik

#endif // UC2HIK_FRAMEGAPLOG_H
