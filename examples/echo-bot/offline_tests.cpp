#include "reply.hpp"
#include "FakeHttp.hpp"
#include "test_support.hpp"

int main()
{
    namespace data = example::data;
    namespace net = example::net;
    example::Settings config{{91}, "91:fixture", {{8}}};
    example::FakeHttp http;
    net::TelegramBotApi api(config.token, http);
    imtg::ManualClock clock(imtg::ClockTime{});
    imtg::PlainTokenCodec unused;
    imtg::ActionRegistry actions(unused, clock);
    imtg::ReferenceRuntime runtime(actions, {}, {}, {});
    net::LongPoller poller(config.bot, api, runtime,
        [&config, &api](const data::Update& item) { return echo::reply(config, api, item); },
        {0, 1, 1, {false, false, false, true}});

    http.accept(R"([{"update_id":1,"message":{"chat":{"type":"private","id":8},"message_id":1,"date":1,"from":{"id":8,"is_bot":false,"first_name":"Ada"},"text":"/start"}}])");
    const auto sent = R"({"message_id":11,"chat":{"id":8}})";
    http.accept(sent);
    CHECK(poller.poll_once().handled == 1);
    CHECK(http.calls[1].first == "sendMessage" && http.calls[1].second.find("echo") != std::string::npos);

    data::Message message{{{8}, data::ChatType::Private}, 2, 1, data::User{{8}, false, "Ada"}, "ab&c"};
    http.accept(sent);
    CHECK(echo::reply(config, api, {2, message}) == example::UpdateDecision::Committed);
    CHECK(http.calls.back().second.find("ab%26c") != std::string::npos);
    http.lose();
    CHECK(echo::reply(config, api, {3, message}) == example::UpdateDecision::Blocked);
    message.chat = {{-77}, data::ChatType::Supergroup};
    CHECK(echo::reply(config, api, {4, message}) == example::UpdateDecision::Committed);
    CHECK(http.calls.size() == 4 && http.replies.empty());
    message.chat = {{9}, data::ChatType::Private};
    message.from->id = {9};
    CHECK(echo::reply(config, api, {5, message}) == example::UpdateDecision::Committed);
    CHECK(http.calls.size() == 4);
    http.accept(R"({"id":91,"is_bot":true,"first_name":"Demo"})");
    http.accept(R"({"url":"https://example.invalid"})");
    CHECK(!example::identify(api, config.bot, true));
    CHECK(http.replies.empty());
    http.accept(R"({"id":92,"is_bot":true,"first_name":"Other"})");
    CHECK(!example::identify(api, config.bot, true));
    CHECK(http.replies.empty());
    poller.request_stop();
    CHECK(runtime.shutdown());
}
