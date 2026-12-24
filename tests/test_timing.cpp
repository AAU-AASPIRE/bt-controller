// The line's time (plan D80): the real clocks by default, and simulated time.

#include <gtest/gtest.h>

#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

#include "timing.h"

using namespace std::chrono_literals;

namespace
{
    const auto START = std::chrono::system_clock::time_point(1800000000s);

    constexpr double READINGS = 1e-3; // s: what reading the clock may add to it, a nanosecond each

    struct Simulated : ::testing::Test
    {
        std::chrono::steady_clock::time_point real = std::chrono::steady_clock::now();
        void SetUp() override { timing::install(std::make_shared<timing::SimulatedTime>(START)); }
        void TearDown() override { timing::install(nullptr); }

        static double passed() { return std::chrono::duration<double>(timing::Clock::now() - START).count(); }
        double reallyPassed() const { return std::chrono::duration<double>(std::chrono::steady_clock::now() - real).count(); }
    };
}

TEST(RealTime, IsTheComputersClocksUnlessAnotherIsInstalled)
{
    const auto before = std::chrono::system_clock::now();
    const auto now = timing::Clock::now();
    EXPECT_GE(now, before);
    EXPECT_LE(now, std::chrono::system_clock::now());
    const auto started = std::chrono::steady_clock::now();
    timing::sleepFor(20ms);
    EXPECT_GE(std::chrono::steady_clock::now() - started, 20ms);
}

TEST_F(Simulated, AnHourPassesAtOnce)
{
    timing::Working working;
    const auto steady = timing::Steady::now();
    timing::sleepFor(1h);
    EXPECT_NEAR(passed(), 3600.0, READINGS);
    EXPECT_NEAR(std::chrono::duration<double>(timing::Steady::now() - steady).count(), 3600.0, READINGS);
    EXPECT_LT(reallyPassed(), 5.0);
}

TEST_F(Simulated, StandsStillWhileAThreadWorks)
{
    timing::Working working;
    std::chrono::system_clock::time_point seen;
    std::thread computes([&seen, busy = timing::Working()]() mutable
                         {
        std::this_thread::sleep_for(50ms); // real: it computes
        seen = timing::Clock::now();
        busy.done(); });
    timing::sleepFor(1s);
    EXPECT_NEAR(std::chrono::duration<double>(seen - START).count(), 0.0, READINGS);
    EXPECT_NEAR(passed(), 1.0, READINGS);
    computes.join();
}

TEST_F(Simulated, WakesThreadsInTheOrderOfTheirTimes)
{
    std::mutex mutex;
    std::vector<std::pair<int, double>> woken;
    std::vector<std::thread> threads;
    {
        timing::Working working; // time stands still until all have begun
        for (const int s : {3, 1, 2})
            threads.emplace_back([&, s, busy = timing::Working()]() mutable
                                 {
                for (int i = 0; i < 2; ++i)
                {
                    timing::sleepFor(std::chrono::seconds(s));
                    std::lock_guard<std::mutex> lock(mutex);
                    woken.emplace_back(s, passed());
                }
                busy.done(); });
    }
    for (auto &thread : threads)
        thread.join();
    ASSERT_EQ(woken.size(), 6u);
    for (std::size_t i = 1; i < woken.size(); ++i)
        EXPECT_LE(woken[i - 1].second, woken[i].second);
    EXPECT_EQ(woken.front().first, 1);
    EXPECT_NEAR(woken.front().second, 1.0, READINGS);
    EXPECT_EQ(woken.back().first, 3);
    EXPECT_NEAR(woken.back().second, 6.0, READINGS);
}

TEST_F(Simulated, GoesOnWithoutAThreadThatIsAway)
{
    timing::Working working;
    std::thread waits([busy = timing::Working()]() mutable
                      {
        timing::sleepFor(5s);
        busy.done(); });
    {
        timing::Away away; // as the loop does while it waits for a command
        waits.join();
    }
    EXPECT_NEAR(passed(), 5.0, READINGS);
}

TEST_F(Simulated, NoTwoReadingsAreTheSame)
{
    const auto first = timing::Clock::now();
    EXPECT_LT(first, timing::Clock::now()); // two records of one moment stay two points in the trace
}

TEST_F(Simulated, IsNotReplacedWhileAThreadUsesIt)
{
    timing::Working working;
    EXPECT_THROW(timing::install(nullptr), std::logic_error);
}

TEST_F(Simulated, RefusesAWaitItCannotKnowOf)
{
    EXPECT_THROW(timing::sleepFor(1s), std::logic_error);
}
