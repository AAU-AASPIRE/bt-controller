// The controller at a simulated line (plan D80 (2)): its calls answered by the line, its time the line's.

#include <gtest/gtest.h>

#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <map>
#include <thread>
#include <vector>

#include "backends/simulated_line.h"

using nlohmann::json;
using namespace std::chrono_literals;

namespace
{
    constexpr std::int64_t START = 1'800'000'000'000'000'000, SECOND = 1'000'000'000;

    /// A line that answers each call as many seconds after it was made as its body says.
    struct Line
    {
        std::multimap<std::int64_t, json> answers;
        std::vector<json> asked;

        json operator()(const json &message)
        {
            if (message.contains("hello"))
                return {{"now", START}};
            asked.push_back(message);
            const std::int64_t now = message.at("now");
            for (const auto &call : message.at("calls"))
                answers.emplace(now + std::stoll(call.at("body").get<std::string>()) * SECOND,
                                json{{"id", call.at("id")}, {"status", 200}, {"body", call.at("url")}});
            const std::int64_t until = message.at("until");
            json answer = {{"now", answers.empty() ? until : std::min(until, answers.begin()->first)}, {"answers", json::array()}};
            while (!answers.empty() && answers.begin()->first <= answer.at("now").get<std::int64_t>())
            {
                answer["answers"].push_back(answers.begin()->second);
                answers.erase(answers.begin());
            }
            return answer;
        }
    };

    double passed() { return std::chrono::duration<double>(timing::Clock::now().time_since_epoch()).count() - 1.8e9; }

    struct AtASimulatedLine : ::testing::Test
    {
        Line line;
        std::shared_ptr<SimulatedLine> time;
        void SetUp() override
        {
            time = std::make_shared<SimulatedLine>([this](const json &message) { return line(message); });
            timing::install(time);
        }
        void TearDown() override { timing::install(nullptr); }
    };
}

TEST_F(AtASimulatedLine, StartsAtTheLinesTime) { EXPECT_NEAR(passed(), 0.0, 1e-3); }

TEST_F(AtASimulatedLine, ACallTakesTheTimeTheLineSays)
{
    timing::Working working;
    const auto answer = time->post("http://aas/one", "7", 990s);
    EXPECT_TRUE(answer.ok());
    EXPECT_EQ(answer.body, "http://aas/one");
    EXPECT_NEAR(passed(), 7.0, 1e-3);
}

TEST_F(AtASimulatedLine, ItsThreadsGoOnWhileACallIsOut)
{
    timing::Working working;
    double answered = 0;
    std::thread call([&, busy = timing::Working()]() mutable
                     {
        time->post("http://aas/slow", "10", 990s);
        answered = passed();
        busy.done(); });
    std::vector<double> ticks;
    for (int i = 0; i < 40; ++i)
    {
        timing::sleepFor(500ms);
        ticks.push_back(passed());
    }
    call.join();
    EXPECT_NEAR(answered, 10.0, 1e-3);
    EXPECT_NEAR(ticks[0], 0.5, 1e-3);
    EXPECT_NEAR(ticks[39], 20.0, 1e-3);
}

TEST_F(AtASimulatedLine, CallsMadeTogetherAreAnsweredEachInItsTime)
{
    std::map<int, double> answered;
    std::vector<std::thread> calls;
    {
        timing::Working working;
        for (const int s : {3, 1, 2})
            calls.emplace_back([&, s, busy = timing::Working()]() mutable
                               {
                time->post("http://aas/call", std::to_string(s), 990s);
                answered[s] = passed(); // (one thread goes on at a time)
                busy.done(); });
    }
    for (auto &call : calls)
        call.join();
    for (const int s : {1, 2, 3})
        EXPECT_NEAR(answered[s], s, 1e-3);
    EXPECT_EQ(line.asked.size(), 3u) << "asked once for each answer";
}

TEST_F(AtASimulatedLine, ACallWithoutAnAnswerIsGivenUp)
{
    timing::Working working;
    const auto answer = time->post("http://aas/slow", "100", 5s);
    EXPECT_FALSE(answer.ok());
    EXPECT_FALSE(answer.error.empty());
    EXPECT_TRUE(answer.sent) << "what came of it is not known";
    EXPECT_NEAR(passed(), 5.0, 1e-3);
    timing::sleepFor(200s); // over its late answer
    EXPECT_NEAR(passed(), 205.0, 1e-3);
}

namespace
{
    /// Ends with 0 where a call still out is not answered into a process that ends.
    void endWithACallOut(SimulatedLine &time)
    {
        std::atomic<bool> answered{false};
        {
            timing::Working working;
            std::thread([&time, &answered, busy = timing::Working()]() mutable
                        {
                time.post("http://aas/slow", "10", 990s);
                answered = true; })
                .detach();
            timing::sleepFor(1s);
            timing::current()->finish();
        } // no thread works: time would go on to the answer
        std::this_thread::sleep_for(100ms);
        std::_Exit(answered ? 1 : 0);
    }

    void waitAtALineThatFallsShort()
    {
        timing::install(std::make_shared<SimulatedLine>(
            [](const json &message)
            { return message.contains("hello") ? json{{"now", START}}
                                               : json{{"now", message.at("until").get<std::int64_t>() - 100}, {"answers", json::array()}}; }));
        timing::Working working;
        timing::sleepFor(1s);
        std::_Exit(0);
    }
}

TEST_F(AtASimulatedLine, NoCallIsAnsweredOnceTheProcessEnds)
{
    EXPECT_EXIT(endWithACallOut(*time), ::testing::ExitedWithCode(0), "");
}

TEST(SimulatedLineTime, EndsAtALineThatDoesNotGoWhereItIsAsked)
{
    EXPECT_EXIT(waitAtALineThatFallsShort(), ::testing::ExitedWithCode(EXIT_FAILURE), "of no use any more");
}

TEST_F(AtASimulatedLine, RefusesACallItsTimeCannotKnowOf)
{
    EXPECT_THROW(time->post("http://aas/one", "1", 990s), std::logic_error);
    EXPECT_TRUE(line.asked.empty());
}

TEST(SimulatedLineOverTcp, OneTextALineEachWay)
{
    const int server = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof address;
    ASSERT_EQ(bind(server, reinterpret_cast<sockaddr *>(&address), size), 0);
    ASSERT_EQ(listen(server, 1), 0);
    getsockname(server, reinterpret_cast<sockaddr *>(&address), &size);
    std::thread line([server]
                     {
        const int peer = accept(server, nullptr, nullptr);
        std::string got;
        char c;
        while (recv(peer, &c, 1, 0) == 1 && c != '\n')
            got += c;
        // in two pieces, and the next answer's beginning with the first
        const std::string answer = R"({"now":1800000000000000000,"heard":)" + got + "}\n{\"now\":5}\n";
        send(peer, answer.data(), 10, MSG_NOSIGNAL);
        std::this_thread::sleep_for(20ms);
        send(peer, answer.data() + 10, answer.size() - 10, MSG_NOSIGNAL);
        while (recv(peer, &c, 1, 0) == 1) // until it hangs up
            ;
        close(peer); });
    {
        const auto exchange = SimulatedLine::tcp("127.0.0.1:" + std::to_string(ntohs(address.sin_port)));
        EXPECT_EQ(exchange({{"hello", true}}).at("heard"), json({{"hello", true}}));
        EXPECT_EQ(exchange({{"now", 1}}).at("now"), 5);
    }
    line.join();
    close(server);
}

TEST(SimulatedLineOverTcp, SaysWhereNoneIs)
{
    EXPECT_THROW(SimulatedLine::tcp("nowhere"), std::runtime_error);
    EXPECT_THROW(SimulatedLine::tcp("127.0.0.1:1"), std::runtime_error);
}
