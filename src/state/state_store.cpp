#include "state/state_store.h"

#include <curl/curl.h>

#include <cctype>
#include <cmath>
#include <cstdio>
#include <memory>

namespace state
{
    namespace
    {
        const std::string XSD = "http://www.w3.org/2001/XMLSchema#";
        const std::string RDF_LANG_STRING = "http://www.w3.org/1999/02/22-rdf-syntax-ns#langString";

        bool isIriChar(unsigned char c)
        {
            // IRIREF of the SPARQL grammar: no controls, no space, none of <>"{}|^` or the backslash
            return c > 0x20 && c != '<' && c != '>' && c != '"' && c != '{' && c != '}' && c != '|' && c != '^' &&
                   c != '`' && c != '\\';
        }

        std::string escapeString(const std::string &text)
        {
            std::string out;
            out.reserve(text.size() + 2);
            for (char c : text)
            {
                switch (c)
                {
                case '"':
                    out += "\\\"";
                    break;
                case '\\':
                    out += "\\\\";
                    break;
                case '\n':
                    out += "\\n";
                    break;
                case '\r':
                    out += "\\r";
                    break;
                case '\t':
                    out += "\\t";
                    break;
                default:
                    out += c;
                }
            }
            return out;
        }

        bool isNameChar(unsigned char c) { return std::isalnum(c) || c == '_'; }

        size_t writeCallback(void *contents, size_t size, size_t nmemb, void *userp)
        {
            static_cast<std::string *>(userp)->append(static_cast<char *>(contents), size * nmemb);
            return size * nmemb;
        }

        struct CurlGlobal
        {
            CurlGlobal() { curl_global_init(CURL_GLOBAL_DEFAULT); }
            ~CurlGlobal() { curl_global_cleanup(); }
        };

        nlohmann::json parseResults(const std::string &response)
        {
            auto parsed = nlohmann::json::parse(response, nullptr, false);
            if (parsed.is_discarded() || !parsed.is_object())
                throw StoreError("the store answered what is not SPARQL results JSON: " + response.substr(0, 200));
            return parsed;
        }
    } // namespace

    Term Term::iri(const std::string &iri) { return Term{Kind::Iri, iri, "", ""}; }

    Term Term::literal(const nlohmann::json &value)
    {
        if (value.is_boolean())
            return Term{Kind::Literal, value.get<bool>() ? "true" : "false", XSD + "boolean", ""};
        if (value.is_number())
        {
            const double number = value.get<double>();
            if (!std::isfinite(number))
                throw BindError("no RDF literal for a number that is not finite");
            char buffer[32];
            std::snprintf(buffer, sizeof buffer, "%.17g", number);
            return Term{Kind::Literal, buffer, XSD + "double", ""};
        }
        if (value.is_string())
            return Term{Kind::Literal, value.get<std::string>(), XSD + "string", ""};
        throw BindError("no RDF literal for " + value.dump());
    }

    std::string Term::sparql() const
    {
        switch (kind)
        {
        case Kind::Iri:
            if (value.empty())
                throw BindError("an empty IRI");
            for (unsigned char c : value)
                if (!isIriChar(c))
                    throw BindError("not an IRI: " + value);
            return "<" + value + ">";
        case Kind::Literal:
        {
            std::string out = "\"" + escapeString(value) + "\"";
            if (!language.empty())
                return out + "@" + language;
            if (!datatype.empty())
                return out + "^^" + Term::iri(datatype).sparql();
            return out;
        }
        case Kind::Blank:
            break;
        }
        throw BindError("a blank node cannot be bound into a query");
    }

    nlohmann::json Term::json() const
    {
        if (kind != Kind::Literal)
            return value;
        if (datatype == XSD + "boolean")
            return value == "true" || value == "1";
        static const char *numeric[] = {"double", "float", "decimal", "integer", "int", "long", "short",
                                         "nonNegativeInteger", "positiveInteger", "negativeInteger",
                                         "nonPositiveInteger", "unsignedInt", "unsignedLong"};
        for (const char *type : numeric)
            if (datatype == XSD + type)
            {
                try
                {
                    return std::stod(value);
                }
                catch (const std::exception &)
                {
                    throw StoreError("the store holds a " + datatype + " that is no number: " + value);
                }
            }
        return value;
    }

    std::string bindQuery(const std::string &sparql, const Bindings &bindings)
    {
        std::string out;
        out.reserve(sparql.size());
        const size_t n = sparql.size();
        size_t i = 0;
        while (i < n)
        {
            const char c = sparql[i];
            if (c == '#') // a comment, to the end of the line
            {
                const size_t end = sparql.find('\n', i);
                const size_t stop = end == std::string::npos ? n : end;
                out.append(sparql, i, stop - i);
                i = stop;
            }
            else if (c == '"' || c == '\'') // a string, short or long
            {
                const bool long_form = sparql.compare(i, 3, std::string(3, c)) == 0;
                const std::string close = long_form ? std::string(3, c) : std::string(1, c);
                size_t j = i + close.size();
                while (j < n && sparql.compare(j, close.size(), close) != 0)
                    j += sparql[j] == '\\' ? 2 : 1;
                j = std::min(n, j + close.size());
                out.append(sparql, i, j - i);
                i = j;
            }
            else if (c == '<' && i + 1 < n && isIriChar(static_cast<unsigned char>(sparql[i + 1])) &&
                     sparql[i + 1] != '=')
            {
                // an IRI if it closes before any character an IRI cannot hold; otherwise the operator <
                size_t j = i + 1;
                while (j < n && isIriChar(static_cast<unsigned char>(sparql[j])))
                    ++j;
                if (j < n && sparql[j] == '>')
                {
                    out.append(sparql, i, j + 1 - i);
                    i = j + 1;
                }
                else
                    out += sparql[i++];
            }
            else if (c == '$' && i + 1 < n && isNameChar(static_cast<unsigned char>(sparql[i + 1])))
            {
                size_t j = i + 1;
                while (j < n && isNameChar(static_cast<unsigned char>(sparql[j])))
                    ++j;
                const std::string name = sparql.substr(i + 1, j - i - 1);
                const auto found = bindings.find(name);
                if (found == bindings.end())
                    throw BindError("the query's $" + name + " is not bound");
                out += found->second.sparql();
                i = j;
            }
            else
                out += sparql[i++];
        }
        return out;
    }

    bool parseAsk(const std::string &response)
    {
        const auto results = parseResults(response);
        if (!results.contains("boolean") || !results["boolean"].is_boolean())
            throw StoreError("an ASK was answered without a boolean: " + response.substr(0, 200));
        return results["boolean"].get<bool>();
    }

    std::vector<Row> parseSelect(const std::string &response)
    {
        const auto results = parseResults(response);
        if (!results.contains("results") || !results["results"].contains("bindings") ||
            !results["results"]["bindings"].is_array())
            throw StoreError("a SELECT was answered without bindings: " + response.substr(0, 200));
        std::vector<Row> rows;
        for (const auto &binding : results["results"]["bindings"])
        {
            Row row;
            for (const auto &[name, term] : binding.items())
            {
                const std::string type = term.value("type", "");
                Term t;
                t.value = term.value("value", "");
                if (type == "uri")
                    t.kind = Term::Kind::Iri;
                else if (type == "bnode")
                    t.kind = Term::Kind::Blank;
                else if (type == "literal" || type == "typed-literal")
                {
                    t.kind = Term::Kind::Literal;
                    t.language = term.value("xml:lang", "");
                    t.datatype = term.value("datatype", t.language.empty() ? XSD + "string" : RDF_LANG_STRING);
                }
                else
                    throw StoreError("a SELECT binding of unknown type '" + type + "'");
                row.emplace(name, std::move(t));
            }
            rows.push_back(std::move(row));
        }
        return rows;
    }

    SparqlStore::SparqlStore(std::string query_url, std::string update_url, std::chrono::milliseconds timeout)
        : query_url_(std::move(query_url)), update_url_(std::move(update_url)), timeout_(timeout)
    {
        static CurlGlobal global;
    }

    SparqlStore SparqlStore::oxigraph(const std::string &base_url, std::chrono::milliseconds timeout)
    {
        std::string base = base_url;
        while (!base.empty() && base.back() == '/')
            base.pop_back();
        return SparqlStore(base + "/query", base + "/update", timeout);
    }

    std::string SparqlStore::post(const std::string &url, const std::string &content_type, const std::string &body,
                                  const char *accept)
    {
        std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), &curl_easy_cleanup);
        if (!curl)
            throw StoreError("no HTTP handle");
        std::string response;
        curl_slist *headers = curl_slist_append(nullptr, ("Content-Type: " + content_type).c_str());
        if (accept)
            headers = curl_slist_append(headers, accept);
        std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> header_list(headers, &curl_slist_free_all);

        curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl.get(), CURLOPT_POST, 1L);
        curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDS, body.c_str());
        curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
        curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, header_list.get());
        curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, writeCallback);
        curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &response);
        curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT_MS, static_cast<long>(timeout_.count()));
        curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);

        const CURLcode res = curl_easy_perform(curl.get());
        long status = 0;
        curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status);
        if (res != CURLE_OK)
            throw StoreError(url + ": " + curl_easy_strerror(res));
        if (status < 200 || status >= 300)
            throw StoreError(url + ": HTTP " + std::to_string(status) + ": " + response.substr(0, 300));
        return response;
    }

    bool SparqlStore::ask(const std::string &query)
    {
        return parseAsk(post(query_url_, "application/sparql-query", query, "Accept: application/sparql-results+json"));
    }

    std::vector<Row> SparqlStore::select(const std::string &query)
    {
        return parseSelect(post(query_url_, "application/sparql-query", query, "Accept: application/sparql-results+json"));
    }

    void SparqlStore::update(const std::string &update)
    {
        post(update_url_, "application/sparql-update", update, nullptr);
    }
}
