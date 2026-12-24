#include "backends/simulated_line.h"

#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdlib>
#include <iostream>
#include <stdexcept>

namespace
{
    using TimePoint = std::chrono::system_clock::time_point;

    std::int64_t ns(TimePoint time) { return std::chrono::duration_cast<std::chrono::nanoseconds>(time.time_since_epoch()).count(); }

    TimePoint at(const nlohmann::json &answer)
    {
        return TimePoint(std::chrono::duration_cast<TimePoint::duration>(std::chrono::nanoseconds(answer.at("now").get<std::int64_t>())));
    }

    /// A connected socket, closed with the last copy of the Exchange that holds it.
    struct Connection
    {
        int fd = -1;
        std::string rest; // read past the last line

        explicit Connection(const std::string &address)
        {
            const auto colon = address.rfind(':');
            if (colon == std::string::npos)
                throw std::runtime_error("the simulated line's address is host:port, not " + address);
            addrinfo hints{}, *found = nullptr;
            hints.ai_socktype = SOCK_STREAM;
            if (getaddrinfo(address.substr(0, colon).c_str(), address.substr(colon + 1).c_str(), &hints, &found) != 0)
                throw std::runtime_error("no such address: " + address);
            for (auto *each = found; each && fd < 0; each = each->ai_next)
            {
                fd = socket(each->ai_family, each->ai_socktype, each->ai_protocol);
                if (fd >= 0 && connect(fd, each->ai_addr, each->ai_addrlen) != 0)
                {
                    close(fd);
                    fd = -1;
                }
            }
            freeaddrinfo(found);
            if (fd < 0)
                throw std::runtime_error("no simulated line at " + address);
            const int on = 1;
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
        }
        ~Connection() { close(fd); }
        Connection(const Connection &) = delete;
        Connection &operator=(const Connection &) = delete;

        std::string exchange(const std::string &message)
        {
            for (std::size_t sent = 0; sent < message.size();)
            {
                const auto n = send(fd, message.data() + sent, message.size() - sent, MSG_NOSIGNAL);
                if (n <= 0)
                    throw std::runtime_error("the simulated line is gone");
                sent += static_cast<std::size_t>(n);
            }
            std::size_t end;
            while ((end = rest.find('\n')) == std::string::npos)
            {
                char buffer[65536];
                const auto n = recv(fd, buffer, sizeof buffer, 0);
                if (n <= 0)
                    throw std::runtime_error("the simulated line is gone");
                rest.append(buffer, static_cast<std::size_t>(n));
            }
            auto answer = rest.substr(0, end);
            rest.erase(0, end + 1);
            return answer;
        }
    };
}

SimulatedLine::Exchange SimulatedLine::tcp(const std::string &address)
{
    return [connection = std::make_shared<Connection>(address)](const nlohmann::json &message)
    { return nlohmann::json::parse(connection->exchange(message.dump() + "\n")); };
}

SimulatedLine::SimulatedLine(Exchange exchange) : SimulatedTime(at(exchange({{"hello", true}}))), exchange_(std::move(exchange)) {}

http::Response SimulatedLine::post(const std::string &url, const std::string &body, std::chrono::milliseconds timeout)
{
    std::unique_lock<std::mutex> lock(mutex_);
    mustWork();
    Call call;
    call.response.error = "no answer from the simulated line in " + std::to_string(timeout.count()) + " ms"; // until there is one
    call.gives_up = ready(call, now_ + timeout);
    const auto id = ++made_;
    calls_.push_back({{"id", id}, {"url", url}, {"body", body}});
    open_.emplace(id, &call);
    wait(lock, call);
    open_.erase(id); // given up; an answered one is out already
    return std::move(call.response);
}

std::chrono::system_clock::time_point SimulatedLine::goOn(std::chrono::system_clock::time_point next)
try
{
    const auto answer = exchange_({{"now", ns(now_)}, {"until", ns(next)}, {"calls", std::exchange(calls_, nlohmann::json::array())}});
    const auto now = std::max(now_, at(answer));
    const auto &answers = answer.at("answers");
    if (now > next || (answers.empty() && now < next)) // asked again, it would say the same for ever
        throw std::runtime_error("asked to go on until " + std::to_string(ns(next)) + " it went to " + std::to_string(ns(now)) +
                                 " with " + std::to_string(answers.size()) + " answer(s)");
    for (const auto &each : answers)
        if (auto call = open_.find(each.at("id").get<std::uint64_t>()); call != open_.end())
        {
            call->second->response.status = each.at("status").get<long>();
            call->second->response.body = each.at("body").get<std::string>();
            call->second->response.error.clear();
            sooner(call->second->gives_up, now);
            open_.erase(call);
        }
    return now;
}
catch (const std::exception &e)
{
    // Time cannot go on without the line, and every thread waits for it.
    std::cerr << "The simulated line is of no use any more: " << e.what() << std::endl;
    std::_Exit(EXIT_FAILURE);
}
