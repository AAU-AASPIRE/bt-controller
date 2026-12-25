#include "trace/trace.h"

#include "http.h"
#include "utils.h"

#include <cctype>
#include <cmath>
#include <iostream>
#include <sstream>

namespace trace
{
    namespace
    {
        const char *const RECORD = "https://smartproductionlab.aau.dk/dmp/state#";

        /// Line protocol leaves no room for a newline in a tag or a field: it becomes a space.
        std::string escape(const std::string &text, const std::string &special)
        {
            std::string out;
            out.reserve(text.size());
            for (char c : text)
            {
                if (c == '\n' || c == '\r')
                {
                    out += ' ';
                    continue;
                }
                if (special.find(c) != std::string::npos)
                    out += '\\';
                out += c;
            }
            return out;
        }

        long long nanos(Clock::time_point t)
        {
            return std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch()).count();
        }

        double millis(Clock::time_point from, Clock::time_point to)
        {
            return std::chrono::duration<double, std::milli>(to - from).count();
        }

        std::string newId() { return bt_utils::generateUuid(); }

        std::string urlEncode(const std::string &text)
        {
            static const char *hex = "0123456789ABCDEF";
            std::string out;
            for (unsigned char c : text)
            {
                if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
                    out += static_cast<char>(c);
                else
                {
                    out += '%';
                    out += hex[c >> 4];
                    out += hex[c & 15];
                }
            }
            return out;
        }
    }

    std::string shortName(const std::string &path)
    {
        const auto cut = path.find_last_of("/#.");
        return cut == std::string::npos ? path : path.substr(cut + 1);
    }

    std::string lineProtocol(const Point &point)
    {
        std::ostringstream out;
        out << escape(point.measurement, ", ");
        for (const auto &[key, value] : point.tags)
            if (!value.empty())
                out << ',' << escape(key, ",= ") << '=' << escape(value, ",= ");
        bool first = true;
        for (const auto &[key, value] : point.fields)
        {
            std::string text;
            if (const auto *s = std::get_if<std::string>(&value))
                text = '"' + escape(*s, "\"\\") + '"';
            else if (const auto *d = std::get_if<double>(&value))
            {
                if (!std::isfinite(*d))
                    continue; // line protocol has no NaN or infinity
                std::ostringstream number;
                number.precision(17);
                number << *d;
                text = number.str();
            }
            else if (const auto *i = std::get_if<long long>(&value))
                text = std::to_string(*i) + 'i';
            else
                text = std::get<bool>(value) ? "true" : "false";
            out << (first ? ' ' : ',') << escape(key, ",= ") << '=' << text;
            first = false;
        }
        if (first)
            throw std::invalid_argument("a point needs a field: " + point.measurement);
        out << ' ' << nanos(point.time);
        return out.str();
    }

    // ── Sinks ────────────────────────────────────────────────────────

    void MemorySink::write(Point point, const std::string &bucket)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        points_.push_back(std::move(point));
        buckets_.push_back(bucket);
    }

    std::vector<Point> MemorySink::points() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return points_;
    }

    std::vector<std::string> MemorySink::buckets() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return buckets_;
    }

    InfluxSink::InfluxSink(InfluxOptions options) : options_(std::move(options))
    {
        thread_ = std::thread([this] { run(); });
    }

    InfluxSink::~InfluxSink()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_all();
        if (thread_.joinable())
            thread_.join();
    }

    void InfluxSink::write(Point point, const std::string &bucket)
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (queue_.size() >= options_.max_queue)
            {
                queue_.pop_front();
                ++dropped_;
            }
            queue_.emplace_back(std::move(point), bucket.empty() ? options_.bucket : bucket);
            if (queue_.size() < options_.batch)
                return;
        }
        wake_.notify_all();
    }

    nlohmann::json InfluxSink::status() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        nlohmann::json out = {{"bucket", options_.bucket}, {"queued", queue_.size()}, {"written", written_},
                              {"dropped", dropped_}, {"failed_batches", failed_batches_}};
        if (!last_error_.empty())
            out["last_error"] = last_error_;
        return out;
    }

    bool InfluxSink::flush(std::chrono::milliseconds deadline)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        wake_.notify_all();
        return drained_.wait_for(lock, deadline, [this] { return queue_.empty() && !busy_; });
    }

    void InfluxSink::run()
    {
        std::unique_lock<std::mutex> lock(mutex_);
        while (true)
        {
            wake_.wait_for(lock, options_.flush_interval, [this] { return stopping_ || queue_.size() >= options_.batch; });
            // after a stop: one more pass over what is queued, each batch tried once
            const bool last = stopping_;
            while (!queue_.empty())
            {
                // one request per bucket: a batch ends where the bucket changes
                std::string body;
                const std::string bucket = queue_.front().second;
                std::size_t n = 0;
                for (; n < options_.batch && n < queue_.size(); ++n)
                {
                    if (queue_[n].second != bucket)
                        break;
                    try
                    {
                        body += lineProtocol(queue_[n].first) + '\n';
                    }
                    catch (const std::exception &e)
                    {
                        last_error_ = e.what(); // a point that cannot be written is left out
                    }
                }
                busy_ = true;
                lock.unlock();
                bool sent = body.empty() || send(body, bucket);
                for (int attempt = 1; !sent && !last && attempt < options_.max_attempts; ++attempt)
                {
                    std::this_thread::sleep_for(options_.retry_pause * attempt);
                    sent = send(body, bucket);
                }
                lock.lock();
                busy_ = false;
                // the batch goes either way: written, or a gap in history (D25), so the queue cannot jam
                queue_.erase(queue_.begin(), queue_.begin() + static_cast<long>(std::min(n, queue_.size())));
                if (sent)
                    written_ += n;
                else
                {
                    ++failed_batches_;
                    dropped_ += n;
                }
            }
            drained_.notify_all();
            if (last)
                return;
        }
    }

    bool InfluxSink::send(const std::string &body, const std::string &bucket)
    {
        const std::string url = options_.url + "/api/v2/write?org=" + urlEncode(options_.org) +
                                "&bucket=" + urlEncode(bucket) + "&precision=ns";
        const auto response = http::request("POST", url, body,
                                            {"Authorization: Token " + options_.token,
                                             "Content-Type: text/plain; charset=utf-8"},
                                            options_.timeout);
        if (response.ok())
            return true;
        std::lock_guard<std::mutex> lock(mutex_);
        last_error_ = response.error.empty() ? "HTTP " + std::to_string(response.status) + ": " + response.body.substr(0, 300)
                                             : response.error;
        return false;
    }

    // ── Tracer ───────────────────────────────────────────────────────

    void Tracer::setRun(RunInfo run)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        run_ = std::move(run);
    }

    RunInfo Tracer::run() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return run_;
    }

    void Tracer::write(Point point) const
    {
        if (!sink_)
            return;
        const auto r = run();
        point.tags.emplace("process", r.process);
        point.tags.emplace("run", r.run);
        point.tags.emplace("task_kind", r.task_kind);
        point.tags.emplace("controller", r.controller);
        point.tags.emplace("batch", r.batch);
        std::string bucket;
        if (const auto declared = r.series.find(point.measurement); declared != r.series.end())
        {
            const auto &series = declared->second;
            bucket = series.bucket;
            if (!series.measurement.empty())
                point.measurement = series.measurement;
            for (const auto &[key, value] : series.tags)
                point.tags.insert_or_assign(key, value);
        }
        sink_->write(std::move(point), bucket);
    }

    nlohmann::json Tracer::status() const
    {
        if (!sink_)
            return nlohmann::json::object();
        auto out = sink_->status();
        const auto r = run();
        if (!r.series.empty())
        {
            auto &declared = out["declared"] = nlohmann::json::object();
            for (const auto &[record, series] : r.series)
                declared[record] = {{"bucket", series.bucket}, {"measurement", series.measurement}, {"tags", series.tags}};
        }
        return out;
    }

    // ── The order's declaration ──────────────────────────────────────

    namespace
    {
        const nlohmann::json *child(const nlohmann::json &element, const std::string &id_short)
        {
            const auto *list = element.contains("submodelElements") ? &element["submodelElements"]
                                                                     : element.contains("value") ? &element["value"] : nullptr;
            if (!list || !list->is_array())
                return nullptr;
            for (const auto &e : *list)
                if (e.is_object() && e.value("idShort", "") == id_short)
                    return &e;
            return nullptr;
        }

        const nlohmann::json *at(const nlohmann::json &element, std::initializer_list<const char *> path)
        {
            const nlohmann::json *here = &element;
            for (const char *id_short : path)
                if (!(here = child(*here, id_short)))
                    return nullptr;
            return here;
        }

        std::string text(const nlohmann::json *property)
        {
            return property && property->contains("value") && (*property)["value"].is_string()
                       ? (*property)["value"].get<std::string>() : "";
        }
    }

    std::map<std::string, Series> declaredSeries(const nlohmann::json &variables)
    {
        static const std::map<std::string, std::string> RECORDS = {
            {"Tasks", "exec_task"}, {"Nodes", "exec_node"}, {"Steps", "exec_step"},
            {"Checks", "exec_check"}, {"Solves", "exec_solve"}, {"Planned", "exec_planned"}};
        std::map<std::string, Series> out;
        try
        {
            const auto *log = at(variables, {"Log"});
            if (!log)
                return out;
            for (const auto &[id_short, record] : RECORDS)
            {
                const auto *series = child(*log, id_short);
                const auto *segments = series ? at(*series, {"Segments"}) : nullptr;
                // the first segment with a target (the LinkedSegment Live) is where rows go
                const nlohmann::json *target = nullptr;
                if (segments && segments->contains("value") && (*segments)["value"].is_array())
                    for (const auto &segment : (*segments)["value"])
                        if ((target = child(segment, "InfluxDb2Target")))
                            break;
                if (!target)
                    continue;
                Series s;
                s.bucket = text(child(*target, "Bucket"));
                s.measurement = text(child(*target, "Measurement"));
                if (const auto *tags = child(*target, "Tags"); tags && tags->contains("value") && (*tags)["value"].is_array())
                    for (const auto &tag : (*tags)["value"])
                        if (tag.is_object() && !tag.value("idShort", "").empty())
                            s.tags[tag["idShort"].get<std::string>()] = text(&tag);
                out[record] = std::move(s);
            }
        }
        catch (const std::exception &)
        {
        }
        return out;
    }

    // ── Evidence ─────────────────────────────────────────────────────

    nlohmann::json collectEvidence(state::StateStore &store, const std::string &state_graph,
                                   const state::Bindings &bindings, std::size_t limit)
    {
        std::string values;
        for (const auto &[name, term] : bindings)
            if (term.kind == state::Term::Kind::Iri)
                values += " " + term.sparql();
        nlohmann::json out = nlohmann::json::array();
        if (values.empty())
            return out;
        const std::string r = RECORD;
        const std::string query =
            "SELECT ?subject ?property ?value ?writer ?source ?time WHERE { VALUES ?subject {" + values + " } "
            "GRAPH <" + state_graph + "> { ?subject ?property ?value } "
            "OPTIONAL { GRAPH <" + state_graph + "/provenance> { ?record <" + r + "subject> ?subject ; <" + r + "property> ?property . "
            "OPTIONAL { ?record <" + r + "writer> ?writer } OPTIONAL { ?record <" + r + "source> ?source } "
            "OPTIONAL { ?record <" + r + "time> ?time } } } } LIMIT " + std::to_string(limit);
        try
        {
            for (const auto &row : store.select(query))
            {
                nlohmann::json item = nlohmann::json::object();
                for (const auto &[column, term] : row)
                    item[column] = term.json();
                out.push_back(std::move(item));
            }
            return out;
        }
        catch (const std::exception &e)
        {
            return nlohmann::json{{"error", e.what()}};
        }
    }

    // ── TaskTrace ────────────────────────────────────────────────────

    TaskTrace::TaskTrace(const Tracer &tracer, std::string task, std::string unit)
        : tracer_(tracer), task_(std::move(task)), unit_(std::move(unit)), span_id_(newId()) {}

    void TaskTrace::begin(Clock::time_point when)
    {
        start_ = when;
        std::map<std::string, Field> fields{{"span_id", span_id_}, {"status", std::string("running")}};
        if (!unit_.empty())
            fields.emplace("unit", unit_);
        tracer_.write({"exec_task", {{"task", task_}}, fields, start_});
    }

    void TaskTrace::end(const std::string &result, Clock::time_point when) { end(result, {}, when); }

    void TaskTrace::end(const std::string &result, std::map<std::string, Field> fields, Clock::time_point when)
    {
        // the nodes still open end with the task, and carry why it failed
        std::vector<std::string> open_spans;
        for (const auto &[span, node] : nodes_)
            open_spans.push_back(span);
        for (const auto &span : open_spans)
        {
            for (const auto &[key, value] : fields)
                nodes_.at(span).fields.emplace(key, value);
            endNode(span, result == "halted" ? "halted" : "failed", when);
        }
        fields["span_id"] = span_id_;
        fields["status"] = result;
        fields["end_ns"] = nanos(when);
        fields["duration_ms"] = millis(start_, when);
        if (!unit_.empty())
            fields.emplace("unit", unit_);
        tracer_.write({"exec_task", {{"task", task_}}, fields, start_});
    }

    const TaskTrace::OpenNode *TaskTrace::open(const std::string &span) const
    {
        auto it = span.empty() ? nodes_.end() : nodes_.find(span);
        return it == nodes_.end() ? nullptr : &it->second;
    }

    std::map<std::string, std::string> TaskTrace::nodeTags(const std::string &span) const
    {
        std::map<std::string, std::string> tags{{"task", task_}};
        if (const auto *node = open(span))
        {
            tags["node"] = node->info.node;
            tags["capability"] = node->info.capability;
            tags["resource"] = node->info.resource;
            tags["role"] = node->info.role;
        }
        return tags;
    }

    std::string TaskTrace::beginNode(NodeInfo info, Clock::time_point when)
    {
        const auto span = newId();
        nodes_[span] = OpenNode{std::move(info), span, when, {}, {}, {}};
        tracer_.write({"exec_node", nodeTags(span),
                       {{"span_id", span}, {"parent_id", span_id_}, {"status", std::string("running")}}, when});
        return span;
    }

    void TaskTrace::endNode(const std::string &span, const std::string &status, Clock::time_point when)
    {
        const auto *node = open(span);
        if (!node)
            return;
        if (status == "failed")
        {
            failure_ = Failure{node->info, {}, node->failed_check};
            for (const auto *key : {"capability_path", "call_status", "error", "message", "invocation"})
                if (auto it = node->fields.find(key); it != node->fields.end())
                    if (const auto *text = std::get_if<std::string>(&it->second); text && !text->empty())
                        failure_->fields[key] = *text;
        }
        std::string outcome;
        if (auto it = node->fields.find("outcome"); it != node->fields.end())
            if (const auto *text = std::get_if<std::string>(&it->second))
                outcome = *text;
        ended_.push_back({node->info, node->start, when, status, outcome, std::nullopt});
        auto fields = node->fields;
        fields["span_id"] = span;
        fields["parent_id"] = span_id_;
        fields["status"] = status;
        fields["end_ns"] = nanos(when);
        fields["duration_ms"] = millis(node->start, when);
        tracer_.write({"exec_node", nodeTags(span), std::move(fields), node->start});
        nodes_.erase(span);
    }

    void TaskTrace::waits(const std::string &span, Waiting waiting)
    {
        if (auto it = nodes_.find(span); it != nodes_.end())
            it->second.waiting = std::move(waiting);
    }

    void TaskTrace::waitsNoMore(const std::string &span)
    {
        if (auto it = nodes_.find(span); it != nodes_.end())
            it->second.waiting.reset();
    }

    std::vector<TaskTrace::NodeRun> TaskTrace::runs() const
    {
        auto found = ended_;
        for (const auto &[_, node] : nodes_)
            found.push_back({node.info, node.start, std::nullopt, "", "", node.waiting});
        std::stable_sort(found.begin(), found.end(), [](const NodeRun &a, const NodeRun &b) { return a.start < b.start; });
        return found;
    }

    std::optional<TaskTrace::NodeSpan> TaskTrace::nodeSpan(const std::string &span) const
    {
        const auto *node = open(span);
        if (!node)
            return std::nullopt;
        return NodeSpan{nodeTags(span), span, span_id_, node->start};
    }

    void TaskTrace::late(const Tracer &tracer, const NodeSpan &span, std::map<std::string, Field> fields,
                         const std::vector<PhaseRecord> &phases, const std::vector<CheckRecord> &checks)
    {
        fields["span_id"] = span.span_id;
        fields["parent_id"] = span.parent_id;
        fields["late"] = true;
        tracer.write({"exec_node", span.tags, std::move(fields), span.start});
        for (const auto &record : phases)
        {
            auto tags = span.tags;
            tags["phase"] = record.phase;
            tracer.write({"exec_step", std::move(tags),
                          {{"span_id", newId()}, {"parent_id", span.span_id}, {"end_ns", nanos(record.end)},
                           {"duration_ms", millis(record.start, record.end)}, {"late", true}},
                          record.start});
        }
        for (const auto &record : checks)
        {
            auto tags = span.tags;
            tags["check"] = record.kind;
            std::map<std::string, Field> f{{"span_id", newId()}, {"parent_id", span.span_id}, {"result", record.result},
                                           {"polls", record.polls}, {"end_ns", nanos(record.end)},
                                           {"duration_ms", millis(record.start, record.end)}, {"query", record.query},
                                           {"late", true}};
            if (!record.evidence.is_null())
                f["evidence"] = record.evidence.dump();
            if (!record.error.empty())
                f["error"] = record.error;
            tracer.write({"exec_check", std::move(tags), std::move(f), record.start});
        }
    }

    void TaskTrace::nodeField(const std::string &span, const std::string &key, Field value)
    {
        if (auto it = nodes_.find(span); it != nodes_.end())
            it->second.fields[key] = std::move(value);
    }

    void TaskTrace::nodeCapability(const std::string &span, const std::string &capability)
    {
        if (auto it = nodes_.find(span); it != nodes_.end() && it->second.info.capability.empty())
            it->second.info.capability = capability;
    }

    void TaskTrace::phase(const std::string &span, const PhaseRecord &record, std::map<std::string, Field> fields)
    {
        auto tags = nodeTags(span);
        tags["phase"] = record.phase;
        fields["span_id"] = newId();
        fields["parent_id"] = parent(span);
        fields["end_ns"] = nanos(record.end);
        fields["duration_ms"] = millis(record.start, record.end);
        tracer_.write({"exec_step", std::move(tags), std::move(fields), record.start});
    }

    void TaskTrace::check(const std::string &span, const CheckRecord &record)
    {
        if (auto it = nodes_.find(span); it != nodes_.end() && !record.result)
            it->second.failed_check = record.kind;
        auto tags = nodeTags(span);
        tags["check"] = record.kind;
        std::map<std::string, Field> fields{{"span_id", newId()},
                                            {"parent_id", parent(span)},
                                            {"result", record.result},
                                            {"polls", record.polls},
                                            {"end_ns", nanos(record.end)},
                                            {"duration_ms", millis(record.start, record.end)},
                                            {"query", record.query}};
        if (!record.evidence.is_null())
            fields["evidence"] = record.evidence.dump();
        if (!record.error.empty())
            fields["error"] = record.error;
        tracer_.write({"exec_check", std::move(tags), std::move(fields), record.start});
    }
}
