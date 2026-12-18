// Unit tests for StallWatch: asking a camera that sends no frames whether it is
// still there. Needs no camera; the probe is a function of the test, the times
// are short (quiet period 100 ms, a look every 10 ms).
#include "StallWatch.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <thread>

using hik::StallWatch;

namespace {

const int64_t kMs     = 1000000ll;
const int64_t kQuiet  = 100 * kMs;
const int64_t kCheck  = 10 * kMs;

void sleepMs(int ms)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

/// Wait up to @p timeoutMs until @p done() holds.
template <typename F>
bool waitFor(F done, int timeoutMs = 3000)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (!done())
    {
        if (std::chrono::steady_clock::now() > end)
        {
            return false;
        }
        sleepMs(2);
    }
    return true;
}

} // namespace

TEST_CASE("StallWatch does not ask while frames keep coming", "[stallwatch]")
{
    std::atomic<int> asked{ 0 }, lost{ 0 };
    StallWatch       watch(kQuiet, kCheck);
    watch.start([&] { ++asked; return true; }, [&] { ++lost; });
    for (int i = 0; i < 40; ++i)   // 400 ms, a frame every 10 ms
    {
        watch.frame();
        sleepMs(10);
    }
    watch.stop();
    CHECK(asked.load() == 0);
    CHECK(lost.load() == 0);
}

TEST_CASE("StallWatch asks once per quiet period while the camera answers", "[stallwatch]")
{
    std::atomic<int> asked{ 0 }, lost{ 0 };
    StallWatch       watch(kQuiet, kCheck);
    watch.start([&] { ++asked; return true; }, [&] { ++lost; });
    sleepMs(550);
    watch.stop();
    CHECK(asked.load() >= 2);
    CHECK(asked.load() <= 5);   // at 100, 200, ... 500 ms at the most
    CHECK(lost.load() == 0);
}

TEST_CASE("StallWatch reports a camera that fails twice in a row, once", "[stallwatch]")
{
    std::atomic<int> asked{ 0 }, lost{ 0 };
    StallWatch       watch(kQuiet, kCheck);
    const auto       begin = std::chrono::steady_clock::now();
    watch.start([&] { ++asked; return false; }, [&] { ++lost; });
    REQUIRE(waitFor([&] { return lost.load() == 1; }));
    const auto took = std::chrono::steady_clock::now() - begin;
    sleepMs(100);   // the thread has ended: nothing more
    CHECK(lost.load() == 1);
    CHECK(asked.load() == StallWatch::kFailures);
    CHECK(took >= std::chrono::milliseconds(100));   // not before the quiet period

    // The same watch serves the next acquisition.
    watch.start([&] { return true; }, [&] { ++lost; });
    sleepMs(150);
    watch.stop();
    CHECK(lost.load() == 1);
}

TEST_CASE("StallWatch forgets a failed question once the camera answers again", "[stallwatch]")
{
    std::atomic<int> asked{ 0 }, lost{ 0 };
    StallWatch       watch(kQuiet, kCheck);
    watch.start([&] { return ++asked != 1; }, [&] { ++lost; });   // only the first question fails
    sleepMs(450);
    watch.stop();
    CHECK(asked.load() >= 3);
    CHECK(lost.load() == 0);
}

TEST_CASE("StallWatch forgets a failed question once a frame comes", "[stallwatch]")
{
    std::atomic<int> asked{ 0 }, lost{ 0 };
    StallWatch       watch(kQuiet, kCheck);
    watch.start([&] {
        ++asked;
        watch.frame();   // the frame arrives while the camera is asked
        return false;
    }, [&] { ++lost; });
    REQUIRE(waitFor([&] { return asked.load() >= 3; }));
    watch.stop();
    CHECK(lost.load() == 0);
}

TEST_CASE("StallWatch::stop waits for a question under way, and nothing is reported", "[stallwatch]")
{
    std::atomic<int>  asked{ 0 }, lost{ 0 };
    std::atomic<bool> inside{ false };
    StallWatch        watch(kQuiet, kCheck);
    watch.start([&] {
        ++asked;
        inside = true;
        sleepMs(150);   // a camera that is slow to answer
        return false;
    }, [&] { ++lost; });
    REQUIRE(waitFor([&] { return inside.load(); }));
    const auto begin = std::chrono::steady_clock::now();
    watch.stop();
    CHECK(std::chrono::steady_clock::now() - begin >= std::chrono::milliseconds(50));
    CHECK(asked.load() == 1);
    CHECK(lost.load() == 0);
}

TEST_CASE("StallWatch can be stopped without being started, and twice", "[stallwatch]")
{
    StallWatch watch(kQuiet, kCheck);
    watch.stop();
    watch.frame();
    watch.stop();
    SUCCEED();
}
