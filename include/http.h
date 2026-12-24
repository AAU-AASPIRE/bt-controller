#pragma once

#include <chrono>
#include <string>
#include <vector>

/// HTTP for the controller's clients (the AAS API, the state store). Every request uses a handle of its own, so the
/// functions may be called from any thread.
namespace http
{
    struct Response
    {
        long status = 0;  // 0: no answer (see error)
        std::string body;
        std::string error; // the transport's error, empty when there was an answer
        bool sent = true;  // false: nothing of the request went out (the server was not reached)
        bool ok() const { return error.empty() && status >= 200 && status < 300; }
    };

    Response request(const std::string &method, const std::string &url, const std::string &body,
                     const std::vector<std::string> &headers, std::chrono::milliseconds timeout);

    inline Response get(const std::string &url, std::chrono::milliseconds timeout,
                        const std::vector<std::string> &headers = {"Accept: application/json"})
    {
        return request("GET", url, "", headers, timeout);
    }

    inline Response post(const std::string &url, const std::string &body, std::chrono::milliseconds timeout,
                         const std::vector<std::string> &headers = {"Accept: application/json",
                                                                    "Content-Type: application/json"})
    {
        return request("POST", url, body, headers, timeout);
    }
}
