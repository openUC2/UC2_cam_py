// Unit tests for FrameGapLog: counting and logging the frames a device dropped.
// Needs no camera; the time is passed in. FrameGapLog.h and hikLog.h come first:
// Catch2 defines function-like INFO/WARN macros.
#include "FrameGapLog.h"
#include "hikLog.h"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using hik::FrameGapLog;

namespace {

/// Collects the messages while it lives (the tests log on one thread only).
struct LogCapture
{
    std::vector<std::string> warnings;

    LogCapture()
    {
        hik::setLogSink([](hik::LogLevel level, const char* message, void* ctx) {
            if (level == hik::LogLevel::Warning)
            {
                static_cast<LogCapture*>(ctx)->warnings.emplace_back(message);
            }
        }, this);
    }
    ~LogCapture() { hik::setLogSink(nullptr, nullptr); }
};

bool contains(const std::string& text, const std::string& part)
{
    return text.find(part) != std::string::npos;
}

const int64_t kSecond = 1000000000ll;

} // namespace

TEST_CASE("Gaps in the device counter are counted, a restarted counter is not a gap", "[gaps]")
{
    CHECK(hik::framesDroppedBetween(4, 5) == 0);
    CHECK(hik::framesDroppedBetween(4, 9) == 4);
    CHECK(hik::framesDroppedBetween(9, 0) == 0);       // a restarted stream counts from 0
    CHECK(hik::framesDroppedBetween(65535, 1) == 0);   // a 16-bit counter (GigE Vision) wrapped
    CHECK(hik::framesDroppedBetween(7, 7) == 0);
    CHECK(hik::framesDroppedBetween(0, 0xFFFFFFFFu) == 0xFFFFFFFEu);
}

TEST_CASE("FrameGapLog is silent while no frame is lost", "[gaps]")
{
    LogCapture log;
    FrameGapLog gaps("TestCamera");
    for (uint32_t k = 100; k < 120; ++k)   // the first frame need not be number 0
    {
        gaps.note(k, k * kSecond);
    }
    gaps.logSummary();
    CHECK(gaps.lost() == 0);
    CHECK(log.warnings.empty());
}

TEST_CASE("FrameGapLog logs the first loss at once and then every 5 s", "[gaps]")
{
    LogCapture log;
    FrameGapLog gaps("TestCamera");
    gaps.note(0, 0);
    gaps.note(3, 1 * kSecond);   // 1, 2 lost
    REQUIRE(log.warnings.size() == 1);
    CHECK(contains(log.warnings[0], "TestCamera: the camera dropped 2 frame(s) before frame 3"));

    gaps.note(5, 2 * kSecond);   // 4 lost
    gaps.note(9, 3 * kSecond);   // 6, 7, 8 lost
    CHECK(log.warnings.size() == 1);
    CHECK(gaps.lost() == 6);

    gaps.note(11, 6 * kSecond);  // 10 lost, 5 s after the first message
    REQUIRE(log.warnings.size() == 2);
    CHECK(contains(log.warnings[1], "dropped 5 more frame(s) (7 since the start)"));

    gaps.note(13, 7 * kSecond);  // 12 lost, not reported yet
    gaps.logSummary();
    REQUIRE(log.warnings.size() == 3);
    CHECK(contains(log.warnings[2], "dropped 8 frame(s) in this acquisition (1 since the last report)"));
}

TEST_CASE("FrameGapLog: a stream restart keeps the losses, a new acquisition does not", "[gaps]")
{
    LogCapture log;
    FrameGapLog gaps("TestCamera");
    gaps.note(0, 0);
    gaps.note(2, 0);
    CHECK(gaps.lost() == 1);

    gaps.restartSequence();
    gaps.note(50, kSecond);   // the first frame after the restart: no reference, no gap
    CHECK(gaps.lost() == 1);

    gaps.reset();
    CHECK(gaps.lost() == 0);
    gaps.note(7, kSecond);
    gaps.note(9, kSecond);
    CHECK(gaps.lost() == 1);
    REQUIRE(log.warnings.size() == 2);   // the first loss of each acquisition is logged at once
    CHECK(contains(log.warnings[1], "before frame 9"));
}
