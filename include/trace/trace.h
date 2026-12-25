#pragma once

#include "state/state_store.h"
#include "timing.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <variant>
#include <vector>

/// The execution trace (plan D48, 4.15; spec 17.10): what the controller ran, as spans in the TSDB. A task (a unit,
/// or a session's job such as a changeover) is the trace; each graph node, each phase of a leaf's call cycle and each
/// condition check is a span in it, a false check with its evidence. Recording never blocks control: points go to a
/// queue a thread of its own writes; a write that fails is retried, and what cannot be written is a gap in history.
namespace trace
{
    using Clock = timing::Clock; // the line's time (D80)
    using Field = std::variant<std::string, double, long long, bool>;

    /// One InfluxDB point.
    struct Point
    {
        std::string measurement;
        std::map<std::string, std::string> tags; // an empty value is left out
        std::map<std::string, Field> fields;
        Clock::time_point time;
    };

    /// The point in InfluxDB's line protocol, nanosecond precision, without the newline.
    std::string lineProtocol(const Point &point);

    class Sink
    {
    public:
        virtual ~Sink() = default;
        /// Never blocks on the network and never throws. bucket: where it goes, empty for the sink's own.
        virtual void write(Point point, const std::string &bucket) = 0;
        void write(Point point) { write(std::move(point), {}); }
        /// What the sink did, for /health.
        virtual nlohmann::json status() const { return nlohmann::json::object(); }
    };

    /// Keeps the points (tests).
    class MemorySink : public Sink
    {
    public:
        using Sink::write;
        void write(Point point, const std::string &bucket) override;
        std::vector<Point> points() const;
        /// The bucket of each point, empty for the sink's own.
        std::vector<std::string> buckets() const;

    private:
        mutable std::mutex mutex_;
        std::vector<Point> points_;
        std::vector<std::string> buckets_;
    };

    struct InfluxOptions
    {
        std::string url;    // http://influxdb:8086
        std::string org;
        std::string bucket; // execution
        std::string token;
        std::chrono::milliseconds flush_interval{1000};
        std::size_t batch = 500;          // points per request
        std::size_t max_queue = 100000;   // beyond it the oldest points are dropped
        int max_attempts = 5;             // per batch, with a growing pause between them
        std::chrono::milliseconds retry_pause{500};
        std::chrono::milliseconds timeout{5000};
    };

    /// Writes to InfluxDB 2 (/api/v2/write) in batches, on a thread of its own.
    class InfluxSink : public Sink
    {
    public:
        explicit InfluxSink(InfluxOptions options);
        /// Writes what is queued, waiting at most the timeout of one attempt per batch.
        ~InfluxSink() override;
        InfluxSink(const InfluxSink &) = delete;
        InfluxSink &operator=(const InfluxSink &) = delete;

        using Sink::write;
        void write(Point point, const std::string &bucket) override;
        nlohmann::json status() const override;
        /// Block until the queue is empty or the deadline passes; true if it emptied.
        bool flush(std::chrono::milliseconds deadline);

    private:
        InfluxOptions options_;
        mutable std::mutex mutex_;
        std::condition_variable wake_, drained_;
        std::deque<std::pair<Point, std::string>> queue_; // each point with its bucket
        bool stopping_ = false;
        bool busy_ = false;
        std::size_t written_ = 0, dropped_ = 0, failed_batches_ = 0;
        std::string last_error_;
        std::thread thread_;

        void run();
        bool send(const std::string &body, const std::string &bucket);
    };

    /// Where one record kind's rows go, as an Order AAS declares it (spec 17.10): its LinkedSegment's InfluxDb2Target.
    struct Series
    {
        std::string bucket;                      // empty: the sink's
        std::string measurement;                 // empty: the record's own (exec_node)
        std::map<std::string, std::string> tags; // fixed tags: batch, the order's AAS id
    };

    /// The series an Order AAS's Variables submodel declares in its Log (spec 17.10, aas-model's execution_trace), by the
    /// record's measurement (exec_task, exec_node, exec_step, exec_check, exec_solve, exec_planned). Only where the rows
    /// go is read: the columns are the spec's. A series not declared, or not readable, is left out. Never throws.
    std::map<std::string, Series> declaredSeries(const nlohmann::json &variables);

    /// The tags every point of a run carries.
    struct RunInfo
    {
        std::string process;    // the Process AAS id
        std::string run;        // the run's id
        std::string task_kind;  // ISA-95's operation type: production, maintenance, quality, inventory
        std::string controller; // the writer, bt:<id>
        std::string batch;      // the Batch AAS id, when the run names one
        std::map<std::string, Series> series; // where the order declares its rows go, by record measurement
    };

    /// What the instances of a run share: the sink and the run's tags.
    class Tracer
    {
    public:
        explicit Tracer(std::shared_ptr<Sink> sink = nullptr) : sink_(std::move(sink)) {}
        bool enabled() const { return sink_ != nullptr; }
        void setRun(RunInfo run);
        RunInfo run() const;
        /// A point with the run's tags added; dropped when there is no sink.
        void write(Point point) const;
        /// The sink's status, with the series the run's order declares.
        nlohmann::json status() const;

    private:
        std::shared_ptr<Sink> sink_;
        mutable std::mutex mutex_;
        RunInfo run_;
    };

    /// A phase of a leaf's call cycle as it ran: pre, start-effects, call, invoke, reply, end-effects, await, post,
    /// cond-wait (spec 17.10).
    struct PhaseRecord
    {
        std::string phase;
        Clock::time_point start, end;
    };

    /// One evaluation episode of a condition: its first evaluation to its result, or a wait to its end.
    struct CheckRecord
    {
        std::string kind;  // Pre, Invariant, Post, Guard, Until, Await, Condition
        std::string query; // as evaluated, its subjects bound
        bool result = false;
        long long polls = 1;
        Clock::time_point start, end;
        nlohmann::json evidence; // on false: what the store held of the check's subjects, with provenance
        std::string error;       // the store could not answer
    };

    /// Evidence for a false check (spec 17.10): every IRI bound in the check, with each state variable the store
    /// holds of it and the provenance record of that variable (writer, source, time). Read when the check is
    /// evaluated, since the store keeps no history (D3). Never throws: a store that cannot answer gives {"error"}.
    nlohmann::json collectEvidence(state::StateStore &store, const std::string &state_graph,
                                   const state::Bindings &bindings, std::size_t limit = 100);

    /// One task's trace (an instance of the tree): its own span, the graph node it is in, and its phases and checks.
    /// Used from the thread that ticks the tree.
    class TaskTrace
    {
    public:
        /// task: the task's IRI (D50), the trace id; unit: the unit it makes, if any (a field of its span)
        TaskTrace(const Tracer &tracer, std::string task, std::string unit = {});

        const std::string &task() const { return task_; }
        const std::string &spanId() const { return span_id_; }

        void begin(Clock::time_point when = Clock::now());
        /// result: succeeded, failed, halted (and later quarantined, goal not reached)
        void end(const std::string &result, Clock::time_point when = Clock::now());
        /// The same, with fields of the task's span: why it failed (error, error_node: a node that threw).
        void end(const std::string &result, std::map<std::string, Field> fields, Clock::time_point when = Clock::now());

        struct NodeInfo
        {
            std::string node;       // the graph node's id (or the tree node's name)
            std::string capability; // short name, a tag
            std::string resource;
            std::string role;
        };
        /// A node's span begun; its id names it in the calls below. Several nodes of one task may be open at once: the
        /// graph's parallel branches (a module released while the next one works).
        std::string beginNode(NodeInfo info, Clock::time_point when = Clock::now());
        /// status: succeeded, failed, halted, skipped
        void endNode(const std::string &span, const std::string &status, Clock::time_point when = Clock::now());
        bool inNode() const { return !nodes_.empty(); }
        /// The last node of the task that failed: where it failed, for its deviation (D66). Its fields as on its span
        /// (capability_path, call_status, error, message, invocation), the last check in it that did not hold.
        struct Failure
        {
            NodeInfo node;
            std::map<std::string, std::string> fields;
            std::string check;
        };
        const std::optional<Failure> &failure() const { return failure_; }
        /// What an open node waits for, for as long as it does: the trace has a wait once it is over, this while it lasts.
        struct Waiting
        {
            enum class For
            {
                Turn,     // the task's turn at `resource` by the schedule
                Condition // the store to show what `query` asks
            };
            For what = For::Condition;
            Clock::time_point since;
            std::string resource, task;        // a turn's: where, and the task whose turn it is there ("": none)
            std::string check, query;          // a condition's: its kind, and as evaluated, its subjects bound
            std::vector<std::string> subjects; // their IRIs: what the store holds of them is the evidence
        };
        void waits(const std::string &span, Waiting waiting);
        void waitsNoMore(const std::string &span);
        /// The task's nodes so far, ended and open, in the order they began: what a rescheduling keeps of it (D67).
        struct NodeRun
        {
            NodeInfo node;
            Clock::time_point start;
            std::optional<Clock::time_point> end;
            std::string status, outcome; // "" while it runs; what its call answered
            std::optional<Waiting> waiting;
        };
        std::vector<NodeRun> runs() const;
        /// A field of the node's span, written at its end (outcome, error, invocation, capability).
        void nodeField(const std::string &span, const std::string &key, Field value);
        /// The capability's short name as the node's tag, when the Step did not give one.
        void nodeCapability(const std::string &span, const std::string &capability);
        /// A phase or check of the node `span` (empty or not open: of the task itself).
        void phase(const std::string &span, const PhaseRecord &record, std::map<std::string, Field> fields = {});
        void check(const std::string &span, const CheckRecord &record);

        /// The same, of the one node open (tests, and code that runs one node at a time); none or several open: the
        /// task's own.
        void endNode(const std::string &status, Clock::time_point when = Clock::now()) { endNode(only(), status, when); }
        void nodeField(const std::string &key, Field value) { nodeField(only(), key, std::move(value)); }
        void nodeCapability(const std::string &capability) { nodeCapability(only(), capability); }
        void phase(const PhaseRecord &record, std::map<std::string, Field> fields = {}) { phase(only(), record, std::move(fields)); }
        void check(const CheckRecord &record) { check(only(), record); }

        /// Where the current node's span is, to record what comes after it has ended: a halted call's late answer.
        struct NodeSpan
        {
            std::map<std::string, std::string> tags;
            std::string span_id, parent_id;
            Clock::time_point start;
        };
        std::optional<NodeSpan> nodeSpan(const std::string &span) const;
        std::optional<NodeSpan> nodeSpan() const { return nodeSpan(only()); }
        /// A node's span, ended, completed by what came after (its point again, same series and time: the fields are
        /// added), and the phases and checks of it under the span. Only the tracer: from any thread.
        static void late(const Tracer &tracer, const NodeSpan &span, std::map<std::string, Field> fields,
                         const std::vector<PhaseRecord> &phases, const std::vector<CheckRecord> &checks);

    private:
        const Tracer &tracer_;
        std::string task_, unit_, span_id_;
        Clock::time_point start_;
        struct OpenNode
        {
            NodeInfo info;
            std::string span_id;
            Clock::time_point start;
            std::map<std::string, Field> fields;
            std::string failed_check; // the kind of the last check in it that did not hold
            std::optional<Waiting> waiting;
        };
        std::map<std::string, OpenNode> nodes_; // by span id
        std::optional<Failure> failure_;
        std::vector<NodeRun> ended_;

        std::string only() const { return nodes_.size() == 1 ? nodes_.begin()->first : std::string(); }
        const OpenNode *open(const std::string &span) const;
        std::string parent(const std::string &span) const { return open(span) ? span : span_id_; }
        std::map<std::string, std::string> nodeTags(const std::string &span) const;
    };

    /// The last segment of an idShort path or IRI: "Filling" of ".../OfferedCapabilities/Filling".
    std::string shortName(const std::string &path);
}
