#include "reply.hpp"

#include <imtg/telegram_transport/KurlykHttpTransport.hpp>

#include <iostream>
#include <utility>

int main()
try {
    namespace net = example::net;
    auto config = example::settings();
    if (!config) {
        std::cerr << "echo.configuration_invalid\n";
        return 2;
    }
    example::Network network;
    net::KurlykHttpTransport http;
    net::TelegramBotApi api(std::move(config->token), http);
    if (!example::identify(api, config->bot, true)) {
        std::cerr << "echo.identity_or_polling_unconfirmed\n";
        return 2;
    }

    imtg::SystemClock clock;
    imtg::PlainTokenCodec unused;
    imtg::ActionRegistry actions(unused, clock);
    imtg::ReferenceRuntime runtime(actions, {}, {}, {});
    net::LongPoller poller(config->bot, api, runtime,
        [&config, &api](const example::data::Update& update) { return echo::reply(*config, api, update); },
        {0, 1, 1, {false, false, false, true}});

    bool clean = true;
    while (!example::stopping()) {
        const auto turn = poller.poll_once();
        if (turn.outcome == net::PollOutcome::Blocked || turn.outcome == net::PollOutcome::Rejected
            || turn.outcome == net::PollOutcome::Stopped) {
            std::cerr << "echo.poll_stopped: inspect incomplete work before restarting\n";
            clean = false;
            break;
        }
        example::wait_for(turn.retry_in);
    }
    poller.request_stop();
    return runtime.shutdown() && clean ? 0 : 1;
} catch (...) {
    std::cerr << "echo.stopped_with_error\n";
    return 1;
}
