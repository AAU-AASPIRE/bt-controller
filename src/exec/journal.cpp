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
    }

    StoreJournal::StoreJournal(state::StateStore &store, std::string graph) : store_(store), graph_(std::move(graph)) {}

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

    std::vector<OpenCall> StoreJournal::openCalls(const std::string &process)
    {
        const std::string j = NS;
        const auto rows = store_.select(
            "SELECT ?call ?unit ?capability ?answered ?status ?outcome ?error WHERE { GRAPH <" + graph_ + "> {\n"
            "  ?unit <" + j + "process> " + iri(process) + " . FILTER NOT EXISTS { ?unit <" + j + "endedAt> ?e }\n"
            "  ?call <" + j + "unit> ?unit ; <" + j + "capability> ?capability ; <" + j + "sentAt> ?sent .\n"
            "  FILTER NOT EXISTS { ?call <" + j + "settledAt> ?s }\n"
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
}
