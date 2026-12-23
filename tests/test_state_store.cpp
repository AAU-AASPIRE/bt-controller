// The state store as the behaviour tree reaches it (spec 13): binding the pre-bound variables of compiled queries,
// reading SPARQL results, and, with STATE_STORE_URL set (tests/with_state_store.sh), a real Oxigraph.

#include <gtest/gtest.h>

#include <cstdlib>

#include "state/state_store.h"

using namespace state;
using nlohmann::json;

namespace
{
    const std::string LAB = "https://smartproductionlab.aau.dk/semantics/";
    const std::string STATE = "https://smartproductionlab.aau.dk/state";
    const std::string UNIT = "urn:uuid:7f3a9c2e-5b1d-4e8a-9f60-2d4c8b1a0e57";
}

TEST(Bind, ReplacesPreboundVariablesWithTerms)
{
    const std::string q = "ASK { GRAPH <" + STATE + "> { $unit <" + LAB + "HeldBy> $shuttle . ?x ?p $volume } }";
    EXPECT_EQ(bindQuery(q, {{"unit", Term::iri(UNIT)}, {"shuttle", Term::iri("https://x/aas/Shuttle1")},
                       {"volume", Term::literal(2.0)}}),
              "ASK { GRAPH <" + STATE + "> { <" + UNIT + "> <" + LAB + "HeldBy> <https://x/aas/Shuttle1> . ?x ?p " +
                  "\"2\"^^<http://www.w3.org/2001/XMLSchema#double> } }");
}

TEST(Bind, LeavesStringsIrisCommentsAndQueryVariablesAlone)
{
    const std::string q = "SELECT ?v WHERE { # $unit in a comment\n"
                          "  $unit <https://x/a$b> ?v . FILTER(?v != \"$unit\" && ?v != '''$unit''' && ?v<$limit) }";
    EXPECT_EQ(bindQuery(q, {{"unit", Term::iri("urn:u")}, {"limit", Term::literal(3)}}),
              "SELECT ?v WHERE { # $unit in a comment\n"
              "  <urn:u> <https://x/a$b> ?v . FILTER(?v != \"$unit\" && ?v != '''$unit''' && ?v<"
              "\"3\"^^<http://www.w3.org/2001/XMLSchema#double>) }");
}

TEST(Bind, RefusesUnboundVariablesAndBadTerms)
{
    EXPECT_THROW(bindQuery("ASK { $unit ?p ?o }", {}), BindError);
    EXPECT_THROW(bindQuery("ASK { $unit ?p ?o }", {{"unit", Term::iri("not an iri")}}), BindError);
    EXPECT_THROW(bindQuery("ASK { $unit ?p ?o }", {{"unit", Term::iri("urn:x>} ; DROP ALL ; {<urn:y")}}), BindError);
    EXPECT_THROW(Term::literal(json::array()), BindError);
    // a value from a script cannot close the literal it is written into
    EXPECT_EQ(Term::literal("a\" } DROP ALL { \"").sparql(),
              "\"a\\\" } DROP ALL { \\\"\"^^<http://www.w3.org/2001/XMLSchema#string>");
}

TEST(Bind, LiteralsAsTheStoreHoldsThem)
{
    EXPECT_EQ(Term::literal(true).sparql(), "\"true\"^^<http://www.w3.org/2001/XMLSchema#boolean>");
    EXPECT_EQ(Term::literal(1.95).sparql(), "\"1.95\"^^<http://www.w3.org/2001/XMLSchema#double>");
    EXPECT_EQ(Term::literal("InTolerance").sparql(), "\"InTolerance\"^^<http://www.w3.org/2001/XMLSchema#string>");
}

TEST(Results, ReadsAskWhateverItsSpacing)
{
    EXPECT_TRUE(parseAsk(R"({"head":{},"boolean":true})"));
    EXPECT_FALSE(parseAsk(R"({ "head" : {} , "boolean" : false })"));
    EXPECT_THROW(parseAsk(R"({"head":{}})"), StoreError);
    EXPECT_THROW(parseAsk("<html>"), StoreError);
}

TEST(Results, ReadsSelectRowsAsTermsAndJson)
{
    const auto rows = parseSelect(R"({"head":{"vars":["p","v"]},"results":{"bindings":[
        {"p":{"type":"uri","value":"https://x/OccupiedBy"},"v":{"type":"uri","value":"urn:uuid:1"}},
        {"p":{"type":"uri","value":"https://x/AbsoluteX"},
         "v":{"type":"literal","value":"240.0","datatype":"http://www.w3.org/2001/XMLSchema#double"}},
        {"p":{"type":"uri","value":"https://x/Tared"},
         "v":{"type":"literal","value":"true","datatype":"http://www.w3.org/2001/XMLSchema#boolean"}},
        {"p":{"type":"uri","value":"https://x/Label"},"v":{"type":"literal","value":"vial"}},
        {"p":{"type":"uri","value":"https://x/Unbound"}}]}})");
    ASSERT_EQ(rows.size(), 5u);
    EXPECT_EQ(rows[0].at("v"), Term::iri("urn:uuid:1"));
    EXPECT_EQ(rows[1].at("v").json(), 240.0);
    EXPECT_EQ(rows[2].at("v").json(), true);
    EXPECT_EQ(rows[3].at("v").json(), "vial");
    EXPECT_EQ(rows[4].count("v"), 0u);
}

namespace
{
    const char *storeUrl() { return std::getenv("STATE_STORE_URL"); }
}

TEST(Oxigraph, WritesAnEffectWholeAndReadsItBack)
{
    if (!storeUrl())
        GTEST_SKIP() << "STATE_STORE_URL is not set (tests/with_state_store.sh)";
    auto store = SparqlStore::oxigraph(storeUrl());
    const Bindings unit = {{"unit", Term::iri(UNIT)}};
    store.update(bindQuery("DELETE WHERE { GRAPH <" + STATE + "> { $unit ?p ?o } }", unit));

    // One effect phase, one update: the unit's content and who holds it.
    store.update(bindQuery("PREFIX lab: <" + LAB + ">\n"
                      "DELETE { GRAPH <" + STATE + "> { $unit lab:ContentVolume ?old } }\n"
                      "INSERT { GRAPH <" + STATE + "> { $unit lab:ContentVolume $volume . $unit lab:HeldBy $holder } }\n"
                      "WHERE { OPTIONAL { GRAPH <" + STATE + "> { $unit lab:ContentVolume ?old } } }",
                      {{"unit", Term::iri(UNIT)}, {"volume", Term::literal(2.0)},
                       {"holder", Term::iri("https://x/aas/Shuttle1")}}));

    EXPECT_TRUE(store.ask(bindQuery("ASK { GRAPH <" + STATE + "> { $unit <" + LAB + "ContentVolume> ?v FILTER(?v >= 1.9 && ?v <= 2.1) } }", unit)));
    EXPECT_FALSE(store.ask(bindQuery("ASK { GRAPH <" + STATE + "> { $unit <" + LAB + "ContentVolume> ?v FILTER(?v > 3) } }", unit)));

    const auto rows = store.select(bindQuery("SELECT ?p ?v WHERE { GRAPH <" + STATE + "> { $unit ?p ?v } } ORDER BY ?p", unit));
    ASSERT_EQ(rows.size(), 2u);
    EXPECT_EQ(rows[0].at("p").value, LAB + "ContentVolume");
    EXPECT_EQ(rows[0].at("v").json(), 2.0);
    EXPECT_EQ(rows[1].at("v"), Term::iri("https://x/aas/Shuttle1"));

    store.update(bindQuery("DELETE WHERE { GRAPH <" + STATE + "> { $unit ?p ?o } }", unit));
    EXPECT_FALSE(store.ask(bindQuery("ASK { GRAPH <" + STATE + "> { $unit ?p ?o } }", unit)));
}

TEST(Oxigraph, AnInvalidUpdateChangesNothingAndFails)
{
    if (!storeUrl())
        GTEST_SKIP() << "STATE_STORE_URL is not set (tests/with_state_store.sh)";
    auto store = SparqlStore::oxigraph(storeUrl());
    EXPECT_THROW(store.update("INSERT DATA { GRAPH <" + STATE + "> { <urn:a> <urn:b> <urn:c> } } ; NONSENSE"), StoreError);
    EXPECT_FALSE(store.ask("ASK { GRAPH <" + STATE + "> { <urn:a> <urn:b> <urn:c> } }"));
}

TEST(Oxigraph, AnUnreachableStoreIsAnError)
{
    auto store = SparqlStore::oxigraph("http://127.0.0.1:9", std::chrono::milliseconds(500));
    EXPECT_THROW(store.ask("ASK {}"), StoreError);
}
