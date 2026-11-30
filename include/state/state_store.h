#pragma once

#include <nlohmann/json.hpp>

#include <chrono>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

/// The state store as the behaviour tree reads and writes it: SPARQL 1.1 Protocol and Update (plan 4.1; spec 13).
namespace state
{
    /// The store could not be reached, answered with an error, or answered what is not SPARQL results.
    class StoreError : public std::runtime_error
    {
    public:
        using std::runtime_error::runtime_error;
    };

    /// A query or update the host cannot bind (a variable left unbound, a value that is no RDF term).
    class BindError : public std::runtime_error
    {
    public:
        using std::runtime_error::runtime_error;
    };

    /// An RDF term: an IRI, a literal with its datatype (or language), or a blank node.
    struct Term
    {
        enum class Kind
        {
            Iri,
            Literal,
            Blank
        };
        Kind kind = Kind::Literal;
        std::string value;    // the IRI, the literal's lexical form, the blank node's label
        std::string datatype; // a literal's datatype IRI (xsd:string when it has none)
        std::string language; // a literal's language tag

        static Term iri(const std::string &iri);
        /// A literal from JSON as the store holds values (spec 13): a number xsd:double, a boolean xsd:boolean,
        /// a string xsd:string.
        static Term literal(const nlohmann::json &value);

        /// The term in SPARQL syntax, checked: <iri>, "lexical"^^<datatype>, "text"@lang.
        std::string sparql() const;
        /// The term as JSON for a script (D34): numbers, booleans and strings as themselves, an IRI as its text.
        nlohmann::json json() const;

        bool operator==(const Term &other) const = default;
    };

    using Row = std::map<std::string, Term>;
    using Bindings = std::map<std::string, Term>;

    /// Replace the pre-bound variables of a compiled query or update: each `$name` outside strings, IRIs and
    /// comments becomes its term from `bindings`. A `$` variable left unbound is a BindError; `?` variables
    /// are the query's own and stay.
    std::string bindQuery(const std::string &sparql, const Bindings &bindings);

    /// SPARQL 1.1 Query Results JSON: an ASK's boolean, or a SELECT's rows.
    bool parseAsk(const std::string &response);
    std::vector<Row> parseSelect(const std::string &response);

    class StateStore
    {
    public:
        virtual ~StateStore() = default;
        virtual bool ask(const std::string &query) = 0;
        virtual std::vector<Row> select(const std::string &query) = 0;
        /// One update request: applied whole or not at all (the store's transaction).
        virtual void update(const std::string &update) = 0;
    };

    /// A store over HTTP: Oxigraph answers queries at `<base>/query` and updates at `<base>/update`.
    /// Each request uses a handle of its own, so it may be called from any thread.
    class SparqlStore : public StateStore
    {
    public:
        SparqlStore(std::string query_url, std::string update_url,
                    std::chrono::milliseconds timeout = std::chrono::seconds(5));
        /// The endpoints of an Oxigraph server at `base_url` (http://state-store:7878 in the stack).
        static SparqlStore oxigraph(const std::string &base_url,
                                    std::chrono::milliseconds timeout = std::chrono::seconds(5));

        bool ask(const std::string &query) override;
        std::vector<Row> select(const std::string &query) override;
        void update(const std::string &update) override;

    private:
        std::string query_url_;
        std::string update_url_;
        std::chrono::milliseconds timeout_;

        std::string post(const std::string &url, const std::string &content_type, const std::string &body,
                         const char *accept);
    };
}
