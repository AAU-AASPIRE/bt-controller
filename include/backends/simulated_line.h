#pragma once

#include "http.h"
#include "timing.h"

#include <nlohmann/json.hpp>

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

/// A simulated line that answers the controller's calls and keeps the time (plan D80 (2)): the controller runs as it does
/// at the real line, its calls going to the simulation instead of the AAS server's /invoke, and time going on as the
/// simulation says. One exchange at a time, made when no thread of the controller works:
///
///     -> {"now": ns, "until": ns, "calls": [{"id": 7, "url": "...", "body": "..."}]}   the calls made since the last
///     <- {"now": ns, "answers": [{"id": 7, "status": 200, "body": "..."}]}
///
/// The line goes on until `until` (the next time the controller acts by itself, or gives a call up) or until it answers a
/// call, whichever comes first, and says when that is: exactly `until` without an answer, never later. ns: since 1970, on
/// the line's clock. While it is asked, the controller's clock is held: the line must not wait for a request to the
/// controller that needs it (/operations/Confirm).
class SimulatedLine : public timing::SimulatedTime
{
public:
    /// One message to the line and its answer; throws where the line is gone.
    using Exchange = std::function<nlohmann::json(const nlohmann::json &)>;

    /// The line's time starts where its answer to {"hello": true} says ({"now": ns}).
    explicit SimulatedLine(Exchange exchange);

    /// A call as http::post makes one, answered by the line, in its time; without an answer in `timeout` it is given up,
    /// and an answer after that is not read. Only for a thread that works.
    http::Response post(const std::string &url, const std::string &body, std::chrono::milliseconds timeout);

    /// A line over TCP at `address` (host:port), a JSON text a line each way.
    static Exchange tcp(const std::string &address);

private:
    struct Call : Waiter
    {
        http::Response response;
        Turn gives_up;
    };

    std::chrono::system_clock::time_point goOn(std::chrono::system_clock::time_point next) override;

    Exchange exchange_;
    std::uint64_t made_ = 0;
    nlohmann::json calls_ = nlohmann::json::array(); // made since the last exchange
    std::map<std::uint64_t, Call *> open_;
};
