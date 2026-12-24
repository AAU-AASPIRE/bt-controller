#include "timing.h"

#include <algorithm>
#include <condition_variable>
#include <stdexcept>
#include <thread>

namespace timing
{
    namespace
    {
        class RealTime : public Time
        {
        public:
            std::chrono::system_clock::time_point now() override { return std::chrono::system_clock::now(); }
            std::chrono::steady_clock::time_point steady() override { return std::chrono::steady_clock::now(); }
            void sleepFor(std::chrono::nanoseconds d) override { std::this_thread::sleep_for(d); }
        };

        struct Installed
        {
            std::mutex mutex;
            std::shared_ptr<Time> time = std::make_shared<RealTime>();
        };

        Installed &installed()
        {
            static auto *it = new Installed; // never destroyed: a halted call's thread may outlive main
            return *it;
        }
    }

    void install(std::shared_ptr<Time> time)
    {
        if (!time)
            time = std::make_shared<RealTime>();
        std::lock_guard<std::mutex> lock(installed().mutex);
        if (installed().time->inUse())
            throw std::logic_error("another time is installed while threads still use this one");
        installed().time.swap(time);
    }

    std::shared_ptr<Time> current()
    {
        std::lock_guard<std::mutex> lock(installed().mutex);
        return installed().time;
    }

    struct SimulatedTime::Waiter
    {
        std::condition_variable changed;
        bool woken = false;
    };

    std::chrono::system_clock::time_point SimulatedTime::now()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return now_ += Clock::duration(1);
    }

    std::chrono::steady_clock::time_point SimulatedTime::steady()
    {
        return std::chrono::steady_clock::time_point(
            std::chrono::duration_cast<std::chrono::steady_clock::duration>(now().time_since_epoch()));
    }

    void SimulatedTime::started()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ++working_;
    }

    void SimulatedTime::ended()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        --working_;
        wakeNext();
    }

    bool SimulatedTime::inUse()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return working_ > 0 || !waiting_.empty();
    }

    void SimulatedTime::sleepFor(std::chrono::nanoseconds d)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        if (working_ == 0)
            throw std::logic_error("a thread waits in simulated time without a timing::Working");
        Waiter self;
        const auto until = now_ + std::chrono::ceil<Clock::duration>(std::max(d, std::chrono::nanoseconds(0)));
        waiting_.emplace(std::pair{until, ++waits_}, &self);
        --working_;
        wakeNext();
        self.changed.wait(lock, [&self] { return self.woken; });
    }

    void SimulatedTime::wakeNext()
    {
        if (working_ > 0 || waiting_.empty())
            return;
        const auto next = waiting_.begin();
        now_ = std::max(now_, next->first.first); // the readings since may have passed it by some nanoseconds
        next->second->woken = true;
        ++working_; // counted before it runs, so that time stands still until it does
        next->second->changed.notify_one();
        waiting_.erase(next);
    }
}
