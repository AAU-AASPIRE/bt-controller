#pragma once

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <utility>

/// The line's time (plan D80): what the controller reads, waits on and records. The real clocks, unless another Time is
/// installed before the controller starts; with SimulatedTime a batch runs as fast as its computing allows. Nothing that
/// concerns the line reads std::chrono's clocks or sleeps on its own. What concerns the computer stays on real time:
/// HTTP timeouts, the trace sink's flushing and retries.
namespace timing
{
    class Time
    {
    public:
        virtual ~Time() = default;
        virtual std::chrono::system_clock::time_point now() = 0;
        virtual std::chrono::steady_clock::time_point steady() = 0; // only goes forward: deadlines, how long something took
        virtual void sleepFor(std::chrono::nanoseconds d) = 0;
        /// A thread starts or stops working (see Working).
        virtual void started() {}
        virtual void ended() {}
        virtual bool inUse() { return false; } // threads work or wait in it
    };

    /// Install the process's time, before any thread that uses it starts; nullptr: the real clocks. std::logic_error where
    /// threads still work or wait in the one installed: they would go on in the other.
    void install(std::shared_ptr<Time> time);
    std::shared_ptr<Time> current();

    /// The line's date and time, as std::chrono::system_clock is used.
    struct Clock
    {
        using duration = std::chrono::system_clock::duration;
        using rep = duration::rep;
        using period = duration::period;
        using time_point = std::chrono::system_clock::time_point;
        static constexpr bool is_steady = false;
        static time_point now() { return current()->now(); }
    };

    /// The line's time that only goes forward, as std::chrono::steady_clock is used.
    struct Steady
    {
        using duration = std::chrono::steady_clock::duration;
        using rep = duration::rep;
        using period = duration::period;
        using time_point = std::chrono::steady_clock::time_point;
        static constexpr bool is_steady = true;
        static time_point now() { return current()->steady(); }
    };

    inline void sleepFor(std::chrono::nanoseconds d) { current()->sleepFor(d); }

    /// While it lives, a thread works: simulated time stands still until every such thread waits in sleepFor or has
    /// ended. Made by the thread that starts another, and moved into it, so that no time passes in between.
    class Working
    {
    public:
        Working() : time_(current()) { time_->started(); }
        ~Working() { done(); }
        Working(Working &&other) noexcept : time_(std::exchange(other.time_, nullptr)) {}
        Working(const Working &) = delete;
        Working &operator=(const Working &) = delete;
        Working &operator=(Working &&) = delete;

        void done()
        {
            if (auto time = std::exchange(time_, nullptr))
                time->ended();
        }

    private:
        std::shared_ptr<Time> time_;
    };

    /// While it lives, the working thread that made it does not hold simulated time: it waits for something outside it.
    class Away
    {
    public:
        Away() : time_(current()) { time_->ended(); }
        ~Away() { time_->started(); }
        Away(const Away &) = delete;
        Away &operator=(const Away &) = delete;

    private:
        std::shared_ptr<Time> time_;
    };

    /// Discrete-event time: it stands still while a thread works, and jumps to the next waiting thread's time when none
    /// does. One thread is woken at a time, those of one moment in the order they began to wait. With no thread waiting
    /// it stands still. Each reading is a nanosecond later than the one before, as no two of a real clock are the same:
    /// two records of one moment would be one point in the trace.
    class SimulatedTime : public Time
    {
    public:
        explicit SimulatedTime(std::chrono::system_clock::time_point start) : now_(start) {}

        std::chrono::system_clock::time_point now() override;
        std::chrono::steady_clock::time_point steady() override;
        /// Only for a thread that works (std::logic_error otherwise: time would not know of it).
        void sleepFor(std::chrono::nanoseconds d) override;
        void started() override;
        void ended() override;
        bool inUse() override;

    private:
        struct Waiter;
        void wakeNext(); // with the mutex held

        std::mutex mutex_;
        std::chrono::system_clock::time_point now_;
        std::size_t working_ = 0;
        std::uint64_t waits_ = 0;
        std::map<std::pair<std::chrono::system_clock::time_point, std::uint64_t>, Waiter *> waiting_;
    };
}
