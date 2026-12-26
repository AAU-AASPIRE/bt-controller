#include "exec/journal.h"

#include "utils.h"

namespace exec
{
    namespace
    {
        state::Term now()
        {
            return state::Term{state::Term::Kind::Literal, bt_utils::getCurrentTimestampISO(),
                               "http://www.w3.org/2001/XMLSchema#dateTime", ""};
        }

        std::string text(const std::string &value) { return state::Term::literal(value).sparql(); }
        std::string iri(const std::string &value) { return state::Term::iri(value).sparql(); }

        const std::string LAB = "https://smartproductionlab.aau.dk/semantics/";
        const std::string RECORD = "https://smartproductionlab.aau.dk/dmp/state#"; // the provenance's terms (spec 13)
    }

    StoreJournal::StoreJournal(state::StateStore &store, std::string graph, std::string state_graph)
        : store_(store), graph_(std::move(graph)), state_graph_(std::move(state_graph)) {}

    std::string StoreJournal::settle(const std::string &unit) const
    {
        const std::string j = std::string(NS);
        return "INSERT { GRAPH <" + graph_ + "> { ?call <" + j + "settledAt> " + now().sparql() + " } }\n"
               "WHERE { GRAPH <" + graph_ + "> { ?call <" + j + "unit> " + iri(unit) + " ; <" + j + "answeredAt> ?a .\n"
               "  FILTER NOT EXISTS { ?call <" + j + "settledAt> ?s } } }";
    }

    void StoreJournal::unitAdmitted(const std::string &unit, const std::string &process, const std::string &run,
                                    const std::string &writer)
    {
        const std::string j = NS;
        store_.update("INSERT DATA { GRAPH <" + graph_ + "> { " + iri(unit) + " <" + j + "process> " + iri(process) +
                      " ; <" + j + "run> " + text(run) + " ; <" + j + "writer> " + text(writer) + " ; <" + j +
                      "admittedAt> " + now().sparql() + " } }");
    }

    void StoreJournal::unitEnded(const std::string &unit, const std::string &result)
    {
        const std::string j = NS;
        store_.update(settle(unit) + " ;\nINSERT DATA { GRAPH <" + graph_ + "> { " + iri(unit) + " <" + j +
                      "result> " + text(result) + " ; <" + j + "endedAt> " + now().sparql() + " } }");
    }

    void StoreJournal::unitLeft(const std::string &unit) { store_.update(settle(unit)); }

    void StoreJournal::callSent(const JournalSent &sent)
    {
        const std::string j = NS;
        std::string triples = iri(sent.invocation) + " <" + j + "unit> " + iri(sent.unit) + " ; <" + j + "writer> " +
                              text(sent.writer) + " ; <" + j + "capability> " + text(sent.capability) + " ; <" + j +
                              "operation> " + text(sent.operation) + " ; <" + j + "inputs> " + text(sent.inputs.dump()) +
                              " ; <" + j + "sentAt> " + now().sparql();
        for (const auto &subject : sent.subjects)
            triples += " ; <" + j + "subject> " + iri(subject);
        store_.update(settle(sent.unit) + " ;\nINSERT DATA { GRAPH <" + graph_ + "> { " + triples + " } }");
    }

    void StoreJournal::callAnswered(const std::string &invocation, const JournalAnswer &answer)
    {
        const std::string j = NS;
        std::string triples = iri(invocation) + " <" + j + "status> " + text(answer.status) + " ; <" + j +
                              "outputs> " + text(answer.outputs.is_null() ? "null" : answer.outputs.dump()) + " ; <" +
                              j + "answeredAt> " + now().sparql();
        if (!answer.outcome.empty())
            triples += " ; <" + j + "outcome> " + text(answer.outcome);
        if (!answer.error.empty())
            triples += " ; <" + j + "error> " + text(answer.error);
        if (!answer.message.empty())
            triples += " ; <" + j + "message> " + text(answer.message);
        store_.update("INSERT DATA { GRAPH <" + graph_ + "> { " + triples + " } }");
    }

    void StoreJournal::callUnanswered(const std::string &invocation, const std::string &message)
    {
        const std::string j = NS;
        store_.update("INSERT DATA { GRAPH <" + graph_ + "> { " + iri(invocation) + " <" + j + "unansweredAt> " + now().sparql() +
                      " ; <" + j + "message> " + text(message) + " } }");
    }

    std::optional<StoreJournal::Waiting> StoreJournal::unansweredCall(const std::string &invocation)
    {
        const std::string j = NS;
        const auto rows = store_.select("SELECT ?unit ?writer ?at WHERE { GRAPH <" + graph_ + "> { " + iri(invocation) + " <" + j +
                                        "unit> ?unit ; <" + j + "writer> ?writer ; <" + j + "sentAt> ?sent .\n  OPTIONAL { " + iri(invocation) + " <" + j +
                                        "unansweredAt> ?at }\n  FILTER NOT EXISTS { " + iri(invocation) + " <" + j +
                                        "answeredAt>|<" + j + "settledAt> ?end } } }");
        if (rows.empty())
            return std::nullopt;
        return Waiting{rows.front().at("unit").value, rows.front().at("writer").value, rows.front().count("at") > 0};
    }

    std::vector<OpenCall> StoreJournal::unansweredCalls(const std::string &unit)
    {
        const std::string j = NS;
        std::vector<OpenCall> calls;
        for (const auto &row : store_.select("SELECT ?call ?capability WHERE { GRAPH <" + graph_ + "> { ?call <" + j + "unit> " + iri(unit) + " ; <" + j +
                                             "capability> ?capability ; <" + j + "sentAt> ?sent .\n  FILTER NOT EXISTS { ?call <" + j + "answeredAt>|<" + j +
                                             "settledAt> ?end } } } ORDER BY ?sent"))
        {
            OpenCall call;
            call.invocation = row.at("call").value;
            call.unit = unit;
            call.capability = row.at("capability").value;
            calls.push_back(std::move(call));
        }
        return calls;
    }

    void StoreJournal::callConfirmed(const std::string &invocation)
    {
        const std::string j = NS, at = now().sparql();
        store_.update("INSERT DATA { GRAPH <" + graph_ + "> { " + iri(invocation) + " <" + j + "confirmedAt> " + at + " ; <" + j +
                      "settledAt> " + at + " } }");
    }

    std::vector<OpenCall> StoreJournal::openCalls(const std::string &process)
    {
        const std::string j = NS;
        const auto rows = store_.select(
            "SELECT ?call ?unit ?capability ?answered ?status ?outcome ?error WHERE { GRAPH <" + graph_ + "> {\n"
            "  ?unit <" + j + "process> " + iri(process) + " .\n"
            "  ?call <" + j + "unit> ?unit ; <" + j + "capability> ?capability ; <" + j + "sentAt> ?sent .\n"
            "  FILTER NOT EXISTS { ?call <" + j + "settledAt> ?s }\n"
            "  FILTER (EXISTS { ?call <" + j + "unansweredAt> ?u } || NOT EXISTS { ?unit <" + j + "endedAt> ?e })\n"
            "  OPTIONAL { ?call <" + j + "answeredAt> ?answered ; <" + j + "status> ?status }\n"
            "  OPTIONAL { ?call <" + j + "outcome> ?outcome } OPTIONAL { ?call <" + j + "error> ?error } } }\n"
            "ORDER BY ?sent");
        std::vector<OpenCall> calls;
        for (const auto &row : rows)
        {
            OpenCall call;
            call.invocation = row.at("call").value;
            call.unit = row.at("unit").value;
            call.capability = row.at("capability").value;
            call.answered = row.count("answered") > 0;
            if (row.count("status"))
                call.status = row.at("status").value;
            if (row.count("outcome"))
                call.outcome = row.at("outcome").value;
            if (row.count("error"))
                call.error = row.at("error").value;
            calls.push_back(std::move(call));
        }
        return calls;
    }

    std::vector<std::string> StoreJournal::unfinishedUnits(const std::string &process)
    {
        const std::string j = NS;
        std::vector<std::string> units;
        for (const auto &row : store_.select("SELECT ?unit WHERE { GRAPH <" + graph_ + "> { ?unit <" + j + "process> " +
                                             iri(process) + " ; <" + j + "admittedAt> ?a . FILTER NOT EXISTS { ?unit <" +
                                             j + "endedAt> ?e } } } ORDER BY ?a"))
            units.push_back(row.at("unit").value);
        return units;
    }

    std::string StoreJournal::provenance(const std::string &deviation, const std::string &property,
                                         const std::string &writer) const
    {
        const auto graph = "<" + state_graph_ + "/provenance>";
        const auto fields = " <" + RECORD + "subject> " + iri(deviation) + " ; <" + RECORD + "property> <" + property + "> ";
        return "DELETE { GRAPH " + graph + " { ?record ?p ?o } }\n"
               "INSERT { GRAPH " + graph + " { ?record" + fields + "; <" + RECORD + "writer> " + text(writer) + " ; <" +
               RECORD + "time> " + now().sparql() + " } }\n"
               "WHERE { BIND(IRI(CONCAT(\"urn:dmp:state:\", SHA256(CONCAT(" + text(deviation) + ", \"\\n\", \"" + property +
               "\")))) AS ?record) OPTIONAL { GRAPH " + graph + " { ?record" + fields + "; ?p ?o } } }";
    }

    std::string StoreJournal::deviationRaised(const JournalDeviation &deviation)
    {
        const std::string j = NS, id = deviation.task + "/deviation", state = LAB + "DeviationState", concerns = LAB + "Concerns";
        const auto d = iri(id), task = iri(deviation.task);
        std::string record = d + " <" + j + "task> " + task + " ; <" + j + "process> " + iri(deviation.process) + " ; <" + j +
                             "run> " + text(deviation.run) + " ; <" + j + "writer> " + text(deviation.writer) + " ; <" + j +
                             "raisedAt> " + now().sparql();
        if (!deviation.batch.empty())
            record += " ; <" + j + "batch> " + iri(deviation.batch);
        if (!deviation.resource.empty())
            record += " ; <" + j + "resource> " + iri(deviation.resource);
        if (!deviation.invocation.empty())
            record += " ; <" + j + "invocation> " + iri(deviation.invocation);
        for (const auto &[key, value] : deviation.cause)
            record += " ; <" + j + key + "> " + text(value);
        std::string facts = d + " a <" + LAB + "Deviation> ; <" + state + "> <" + LAB + "DeviationOpen>";
        for (const auto &resource : deviation.concerns)
            facts += " ; <" + concerns + "> " + iri(resource);
        if (!deviation.unit.empty())
        {
            record += " ; <" + j + "unit> " + iri(deviation.unit);
            facts += " ; <" + concerns + "> " + iri(deviation.unit);
        }
        // once per task: one raised already stays as it is
        const auto fresh = "FILTER NOT EXISTS { GRAPH <" + graph_ + "> { " + d + " <" + j + "raisedAt> ?raised } }";
        store_.update("INSERT { GRAPH <" + graph_ + "> { " + record + " . " + d + " <" + j + "unit> ?unit }\n"
                      "         GRAPH <" + state_graph_ + "> { " + facts + " . " + d + " <" + concerns + "> ?unit } }\n"
                      "WHERE { " + fresh + "\n"
                      "  OPTIONAL { GRAPH <" + state_graph_ + "> { " + task + " <" + LAB + "Serves> ?unit } } } ;\n" +
                      provenance(id, state, deviation.writer) + " ;\n" + provenance(id, concerns, deviation.writer));
        return id;
    }

    void StoreJournal::deviationConcerns(const std::string &deviation, const std::string &writer,
                                         const std::vector<std::string> &resources)
    {
        if (resources.empty())
            return;
        std::string triples = iri(deviation) + " <" + LAB + "Concerns> ";
        for (std::size_t i = 0; i < resources.size(); ++i)
            triples += (i ? " , " : "") + iri(resources[i]);
        store_.update("INSERT DATA { GRAPH <" + state_graph_ + "> { " + triples + " } } ;\n" +
                      provenance(deviation, LAB + "Concerns", writer));
    }
}
