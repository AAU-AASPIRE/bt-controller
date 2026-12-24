#include "http.h"

#include <curl/curl.h>

#include <memory>

namespace http
{
    namespace
    {
        struct Global
        {
            Global() { curl_global_init(CURL_GLOBAL_DEFAULT); }
            ~Global() { curl_global_cleanup(); }
        };

        size_t collect(void *contents, size_t size, size_t nmemb, void *userp)
        {
            static_cast<std::string *>(userp)->append(static_cast<char *>(contents), size * nmemb);
            return size * nmemb;
        }
    }

    Response request(const std::string &method, const std::string &url, const std::string &body,
                     const std::vector<std::string> &headers, std::chrono::milliseconds timeout)
    {
        static Global global;
        Response response;
        std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), &curl_easy_cleanup);
        if (!curl)
        {
            response.error = "no HTTP handle";
            response.sent = false;
            return response;
        }
        curl_slist *list = nullptr;
        for (const auto &header : headers)
            list = curl_slist_append(list, header.c_str());
        std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> header_list(list, &curl_slist_free_all);

        curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl.get(), CURLOPT_CUSTOMREQUEST, method.c_str());
        if (method != "GET")
        {
            curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDS, body.c_str());
            curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
        }
        curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, header_list.get());
        curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, collect);
        curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &response.body);
        curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT_MS, static_cast<long>(timeout.count()));
        curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);

        const CURLcode res = curl_easy_perform(curl.get());
        if (res != CURLE_OK)
        {
            response.error = curl_easy_strerror(res);
            long bytes = 0; // the error alone does not tell: a connection and an answer time out alike
            curl_easy_getinfo(curl.get(), CURLINFO_REQUEST_SIZE, &bytes);
            response.sent = bytes > 0;
            return response;
        }
        curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &response.status);
        return response;
    }
}
