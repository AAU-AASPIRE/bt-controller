// The execution trace (plan D48, 4.15): points in InfluxDB's line protocol, the sink that writes them in batches on
// a thread of its own and retries, and a task's spans with the run's tags and their parents.

#include <gtest/gtest.h>

#include <httplib.h>

#include <atomic>
#include <fstream>
#include <mutex>
#include <thread>

#include "trace/trace.h"

using namespace trace;
using nlohmann::json;

namespace
{
    Clock::time_point at(long long ns) { return Clock::time_point(std::chrono::duration_cast<Clock::duration>(std::chrono::nanoseconds(ns))); }

    std::map<std::string, Field> fieldsOf(const std::vector<Point> &points, const std::string &measurement,
                                          const std::string &status)
    {
        for (const auto &p : points)
            if (p.measurement == measurement && std::get<std::string>(p.fields.at("status")) == status)
                return p.fields;
        return {};
    }
}

TEST(LineProtocol, EscapesTagsFieldsAndTypes)
{
    Point p{"exec_check",
            {{"node", "Fill 1,a=b"}, {"empty", ""}},
            {{"query", std::string("ASK { $u \"x\" \\ }\nnext")}, {"result", false}, {"polls", 3LL}, {"duration_ms", 1.5}},
            at(1700000000123456789LL)};
    EXPECT_EQ(lineProtocol(p),
              R"(exec_check,node=Fill\ 1\,a\=b duration_ms=1.5,polls=3i,query="ASK { $u \"x\" \\ } next",result=false 1700000000123456789)");
}

TEST(LineProtocol, LeavesOutWhatItCannotWrite)
{
    Point p{"m", {}, {{"nan", std::nan("")}, {"ok", true}}, at(1)};
    EXPECT_EQ(lineProtocol(p), "m ok=true 1");
    EXPECT_THROW(lineProtocol(Point{"m", {}, {}, at(1)}), std::invalid_argument);
}

TEST(Task, SpansCarryTheRunsTagsAndTheirParents)
{
    auto sink = std::make_shared<MemorySink>();
    Tracer tracer(sink);
    tracer.setRun({"urn:process", "run-1", "production", "bt:test", "urn:batch"});
    TaskTrace task(tracer, "urn:uuid:u1");
    task.begin(at(1000));
    task.beginNode({"Fill_1", "", "urn:module", "Filler"}, at(2000));
    task.nodeCapability("Filling");
    task.nodeField("outcome", std::string("InTolerance"));
    task.phase({"invoke", at(2100), at(5100)}, {{"invocation", std::string("urn:uuid:c1")}});
    CheckRecord check;
    check.kind = "Pre";
    check.query = "ASK {}";
    check.result = false;
    check.start = check.end = at(2050);
    check.evidence = json::array({{{"subject", "urn:module"}, {"value", "urn:uuid:u0"}}});
    task.check(check);
    task.endNode("succeeded", at(6000));
    task.end("succeeded", at(7000));

    const auto points = sink->points();
    ASSERT_EQ(points.size(), 6u);
    for (const auto &p : points)
    {
        EXPECT_EQ(p.tags.at("process"), "urn:process");
        EXPECT_EQ(p.tags.at("run"), "run-1");
        EXPECT_EQ(p.tags.at("task_kind"), "production");
        EXPECT_EQ(p.tags.at("batch"), "urn:batch");
        EXPECT_EQ(p.tags.at("task"), "urn:uuid:u1");
    }
    const auto task_id = std::get<std::string>(points[0].fields.at("span_id"));
    // a span is written at its start and again at its end, at the same time with the same tags
    EXPECT_EQ(points[1].measurement, "exec_node");
    EXPECT_EQ(points[1].time, at(2000));
    EXPECT_EQ(points[4].measurement, "exec_node");
    EXPECT_EQ(points[4].time, at(2000));
    EXPECT_EQ(points[4].tags.at("capability"), "Filling");
    EXPECT_EQ(points[4].tags.at("role"), "Filler");
    EXPECT_EQ(std::get<std::string>(points[4].fields.at("parent_id")), task_id);
    EXPECT_EQ(std::get<std::string>(points[4].fields.at("outcome")), "InTolerance");
    EXPECT_DOUBLE_EQ(std::get<double>(points[4].fields.at("duration_ms")), 0.004);
    const auto node_id = std::get<std::string>(points[4].fields.at("span_id"));

    EXPECT_EQ(points[2].measurement, "exec_step");
    EXPECT_EQ(points[2].tags.at("phase"), "invoke");
    EXPECT_EQ(points[2].tags.at("node"), "Fill_1");
    EXPECT_EQ(std::get<std::string>(points[2].fields.at("parent_id")), node_id);
    EXPECT_EQ(std::get<std::string>(points[2].fields.at("invocation")), "urn:uuid:c1");

    EXPECT_EQ(points[3].measurement, "exec_check");
    EXPECT_EQ(points[3].tags.at("check"), "Pre");
    EXPECT_EQ(std::get<bool>(points[3].fields.at("result")), false);
    EXPECT_EQ(json::parse(std::get<std::string>(points[3].fields.at("evidence")))[0]["value"], "urn:uuid:u0");

    EXPECT_EQ(fieldsOf(points, "exec_task", "succeeded").count("duration_ms"), 1u);
}

TEST(Task, ANodeLeftOpenEndsWithItsTask)
{
    auto sink = std::make_shared<MemorySink>();
    Tracer tracer(sink);
    TaskTrace task(tracer, "urn:uuid:u1");
    task.begin(at(0));
    task.beginNode({"Fill_1", "", "", ""}, at(1));
    task.end("halted", at(2));
    EXPECT_FALSE(fieldsOf(sink->points(), "exec_node", "halted").empty());
}

TEST(Task, WhyATaskFailedIsOnItsSpanAndOnTheNodeItFailedIn)
{
    auto sink = std::make_shared<MemorySink>();
    Tracer tracer(sink);
    TaskTrace task(tracer, "urn:uuid:u1");
    task.begin(at(0));
    task.beginNode({"Fill_1", "", "", ""}, at(1));
    task.end("failed", {{"error", std::string("no capability Fill")}, {"error_node", std::string("Unit/Resolve")}}, at(2));
    const auto node = fieldsOf(sink->points(), "exec_node", "failed");
    const auto unit = fieldsOf(sink->points(), "exec_task", "failed");
    EXPECT_EQ(std::get<std::string>(node.at("error")), "no capability Fill");
    EXPECT_EQ(std::get<std::string>(unit.at("error_node")), "Unit/Resolve");
}

TEST(Task, WhereATaskFailedIsKeptForItsDeviation)
{
    Tracer tracer; // without a sink too: a deviation is recorded whether or not there is a trace (D66)
    TaskTrace task(tracer, "urn:uuid:u1");
    task.begin(at(0));
    EXPECT_FALSE(task.failure());
    const auto good = task.beginNode({"01 Moving", "MoveToPosition", "urn:shuttle", ""}, at(1));
    const auto bad = task.beginNode({"02 Filling", "Filling", "urn:filling", ""}, at(1));
    task.nodeField(bad, "capability_path", std::string("CapabilityDescription/Filling"));
    task.nodeField(bad, "call_status", std::string("PreconditionFailed"));
    task.nodeField(bad, "message", std::string());
    CheckRecord pre;
    pre.kind = "Pre";
    pre.start = pre.end = at(2);
    task.check(bad, pre);
    task.endNode(bad, "failed", at(2));
    task.endNode(good, "halted", at(2)); // the branch beside it, halted by the failure
    ASSERT_TRUE(task.failure());
    EXPECT_EQ(task.failure()->node.node, "02 Filling");
    EXPECT_EQ(task.failure()->node.resource, "urn:filling");
    EXPECT_EQ(task.failure()->check, "Pre");
    EXPECT_EQ(task.failure()->fields, (std::map<std::string, std::string>{{"capability_path", "CapabilityDescription/Filling"},
                                                                          {"call_status", "PreconditionFailed"}}));
}

TEST(Task, WithoutASinkNothingIsWritten)
{
    Tracer tracer;
    EXPECT_FALSE(tracer.enabled());
    TaskTrace task(tracer, "urn:uuid:u1");
    task.begin();
    task.end("succeeded"); // no throw, nowhere to write
}

TEST(Influx, WritesBatchesAndRetriesAFailedOne)
{
    httplib::Server server;
    std::mutex mutex;
    std::vector<std::string> bodies;
    std::string query, auth;
    std::atomic<int> requests{0};
    server.Post("/api/v2/write", [&](const httplib::Request &req, httplib::Response &res)
                {
        std::lock_guard<std::mutex> lock(mutex);
        if (requests++ == 0)
        {
            res.status = 503; // the first attempt fails: the batch is sent again
            return;
        }
        bodies.push_back(req.body);
        query = req.get_param_value("org") + "|" + req.get_param_value("bucket") + "|" + req.get_param_value("precision");
        auth = req.get_header_value("Authorization");
        res.status = 204; });
    const int port = server.bind_to_any_port("127.0.0.1");
    std::thread thread([&] { server.listen_after_bind(); });
    server.wait_until_ready();

    {
        InfluxOptions options;
        options.url = "http://127.0.0.1:" + std::to_string(port);
        options.org = "ap 2030";
        options.bucket = "execution";
        options.token = "secret";
        options.batch = 2;
        options.flush_interval = std::chrono::milliseconds(20);
        options.retry_pause = std::chrono::milliseconds(5);
        InfluxSink sink(options);
        for (int i = 0; i < 3; ++i)
            sink.write({"exec_step", {{"phase", "invoke"}}, {{"n", static_cast<long long>(i)}}, at(i + 1)});
        ASSERT_TRUE(sink.flush(std::chrono::seconds(5)));
        const auto status = sink.status();
        EXPECT_EQ(status["written"], 3);
        EXPECT_EQ(status["dropped"], 0);
        EXPECT_EQ(status["queued"], 0);
    }
    server.stop();
    thread.join();

    std::lock_guard<std::mutex> lock(mutex);
    ASSERT_EQ(bodies.size(), 2u);
    EXPECT_EQ(bodies[0], "exec_step,phase=invoke n=0i 1\nexec_step,phase=invoke n=1i 2\n");
    EXPECT_EQ(bodies[1], "exec_step,phase=invoke n=2i 3\n");
    EXPECT_EQ(query, "ap 2030|execution|ns");
    EXPECT_EQ(auth, "Token secret");
}

TEST(Influx, APointGoesToItsOwnBucket)
{
    httplib::Server server;
    std::mutex mutex;
    std::vector<std::string> buckets;
    server.Post("/api/v2/write", [&](const httplib::Request &req, httplib::Response &res)
                {
        std::lock_guard<std::mutex> lock(mutex);
        buckets.push_back(req.get_param_value("bucket") + ":" + std::to_string(std::count(req.body.begin(), req.body.end(), '\n')));
        res.status = 204; });
    const int port = server.bind_to_any_port("127.0.0.1");
    std::thread thread([&] { server.listen_after_bind(); });
    server.wait_until_ready();
    {
        InfluxOptions options;
        options.url = "http://127.0.0.1:" + std::to_string(port);
        options.bucket = "execution";
        options.flush_interval = std::chrono::milliseconds(20);
        InfluxSink sink(options);
        const Point a{"exec_node", {}, {{"n", 1LL}}, at(1)};
        sink.write(a);
        sink.write(a, "orders");
        sink.write(a);
        ASSERT_TRUE(sink.flush(std::chrono::seconds(5)));
    }
    server.stop();
    thread.join();
    std::lock_guard<std::mutex> lock(mutex);
    EXPECT_EQ(buckets, (std::vector<std::string>{"execution:1", "orders:1", "execution:1"}));
}

TEST(Influx, ABatchThatCannotBeWrittenIsAGapNotAJam)
{
    InfluxOptions options;
    options.url = "http://127.0.0.1:1"; // nothing listens
    options.max_attempts = 2;
    options.retry_pause = std::chrono::milliseconds(1);
    options.timeout = std::chrono::milliseconds(200);
    options.flush_interval = std::chrono::milliseconds(10);
    InfluxSink sink(options);
    sink.write({"m", {}, {{"ok", true}}, at(1)});
    ASSERT_TRUE(sink.flush(std::chrono::seconds(5)));
    const auto status = sink.status();
    EXPECT_EQ(status["dropped"], 1);
    EXPECT_EQ(status["failed_batches"], 1);
    EXPECT_TRUE(status.contains("last_error"));
}

TEST(Evidence, ReadsTheSubjectsStateWithProvenance)
{
    struct Store : state::StateStore
    {
        std::string query;
        bool ask(const std::string &) override { return false; }
        std::vector<state::Row> select(const std::string &q) override
        {
            query = q;
            return {{{"subject", state::Term::iri("urn:module")},
                     {"property", state::Term::iri("urn:p#OccupiedBy")},
                     {"value", state::Term::iri("urn:uuid:u0")},
                     {"writer", state::Term::literal(std::string("dmp:mapping"))}}};
        }
        void update(const std::string &) override {}
    } store;
    const auto evidence = collectEvidence(store, "urn:state", {{"module", state::Term::iri("urn:module")},
                                                               {"weight", state::Term::literal(2.0)}});
    ASSERT_EQ(evidence.size(), 1u);
    EXPECT_EQ(evidence[0]["value"], "urn:uuid:u0");
    EXPECT_EQ(evidence[0]["writer"], "dmp:mapping");
    EXPECT_NE(store.query.find("VALUES ?subject { <urn:module> }"), std::string::npos) << store.query;
    EXPECT_NE(store.query.find("GRAPH <urn:state/provenance>"), std::string::npos);
    // no IRI bound: nothing to read
    EXPECT_TRUE(collectEvidence(store, "urn:state", {{"w", state::Term::literal(1.0)}}).empty());
}

// ── Parallel branches: several nodes of one task open at once ──

TEST(Task, NodesOpenAtOnceKeepTheirOwnSpansPhasesAndChecks)
{
    auto sink = std::make_shared<MemorySink>();
    Tracer tracer(sink);
    TaskTrace task(tracer, "urn:task");
    task.begin(at(1));
    const auto filling = task.beginNode({"06 Filling", "Filling", "urn:filling", "Filling"}, at(10));
    const auto release = task.beginNode({"15 Releasing_LoadingModule", "Releasing", "urn:loading", "Loading"}, at(11));
    task.phase(filling, {"invoke", at(12), at(100)});
    task.phase(release, {"invoke", at(12), at(13)});
    task.nodeField(filling, "outcome", std::string("InTolerance"));
    task.endNode(release, "succeeded", at(14));
    task.endNode(filling, "succeeded", at(101));
    task.end("succeeded", at(102));

    std::map<std::string, std::string> node_of_span;
    for (const auto &p : sink->points())
        if (p.measurement == "exec_node" && std::get<std::string>(p.fields.at("status")) == "succeeded")
        {
            node_of_span[std::get<std::string>(p.fields.at("span_id"))] = p.tags.at("node");
            if (p.tags.at("node") == "06 Filling")
            {
                EXPECT_EQ(std::get<double>(p.fields.at("duration_ms")) * 1e6, 91.0); // 10 ns to 101 ns, not cut short
                EXPECT_EQ(std::get<std::string>(p.fields.at("outcome")), "InTolerance");
            }
        }
    ASSERT_EQ(node_of_span.size(), 2u); // neither ended the other
    for (const auto &p : sink->points())
        if (p.measurement == "exec_step")
            EXPECT_EQ(node_of_span.at(std::get<std::string>(p.fields.at("parent_id"))), p.tags.at("node"));
}

// ── Where an order's trace goes (spec 17.10: the Order AAS's Variables/Log) ──

TEST(Declared, TheOrderSaysWhereEachRecordsRowsGo)
{
    std::ifstream in(std::string(FIXTURES_DIR) + "/order_variables.json"); // aas-model's example order
    ASSERT_TRUE(in.good());
    const auto series = trace::declaredSeries(nlohmann::json::parse(in));
    ASSERT_EQ(series.size(), 6u);
    const auto &nodes = series.at("exec_node");
    EXPECT_EQ(nodes.bucket, "execution");
    EXPECT_EQ(nodes.measurement, "exec_node");
    EXPECT_EQ(nodes.tags.at("batch"), "https://smartproductionlab.aau.dk/aas/Vial2mLOrder");
    EXPECT_EQ(series.at("exec_planned").measurement, "exec_planned");
}

TEST(Declared, NothingDeclaredOrNothingReadableIsLeftToTheConfiguration)
{
    EXPECT_TRUE(trace::declaredSeries(nlohmann::json::object()).empty());
    EXPECT_TRUE(trace::declaredSeries(nlohmann::json::parse(R"({"submodelElements": [{"idShort": "Log", "value": 3}]})")).empty());
}

TEST(Declared, ARunWritesWhereItsOrderSays)
{
    auto sink = std::make_shared<trace::MemorySink>();
    trace::Tracer tracer(sink);
    trace::RunInfo run{"urn:process", "run-1", "production", "bt:test", "urn:order"};
    run.series["exec_node"] = {"orders", "order_nodes", {{"batch", "https://lab/aas/Order0001"}, {"line", "A"}}};
    tracer.setRun(run);
    tracer.write({"exec_node", {{"task", "t"}}, {{"status", std::string("running")}}, trace::Clock::now()});
    tracer.write({"exec_task", {{"task", "t"}}, {{"status", std::string("running")}}, trace::Clock::now()});
    const auto points = sink->points();
    ASSERT_EQ(points.size(), 2u);
    EXPECT_EQ(points[0].measurement, "order_nodes");
    EXPECT_EQ(sink->buckets()[0], "orders");
    EXPECT_EQ(points[0].tags.at("batch"), "https://lab/aas/Order0001"); // the declaration's tag wins
    EXPECT_EQ(points[0].tags.at("line"), "A");
    EXPECT_EQ(points[1].measurement, "exec_task"); // not declared: as configured
    EXPECT_TRUE(sink->buckets()[1].empty());
    EXPECT_EQ(points[1].tags.at("batch"), "urn:order");
    EXPECT_TRUE(tracer.status().contains("declared"));
}
