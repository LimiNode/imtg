#include "Application.hpp"
#include "database.hpp"

#include <imtg/telegram_transport/KurlykHttpTransport.hpp>

#include <cstdlib>
#include <iostream>

int main()
try {
    namespace net = example::net;
    auto config = example::settings();
    const auto* key = std::getenv("IMTG_COUNTER_KEY");
    const auto* path = std::getenv("IMTG_TEST_DATABASE");
    if (!config || !key || !path) {
        std::cerr << "counter.configuration_invalid\n";
        return 2;
    }
    const counter::Tokens tokens(config->bot, key);
    example::Network network;
    net::KurlykHttpTransport http;
    net::TelegramBotApi api(std::move(config->token), http);
    if (!example::identify(api, config->bot, true)) {
        std::cerr << "counter.identity_or_polling_unconfirmed\n";
        return 2;
    }

    auto db = example::open_store(path, *config, "counter:1");
    bool clean = true;
    {
        imtg::SystemClock clock;
        counter::Application app(*config, tokens, clock, *db, api);
        imtg::ReferenceRuntime runtime(app.actions(), {}, {}, {});
        net::LongPoller poller(config->bot, api, runtime,
            [&app](const example::data::Update& item) { return app.accept(item); },
            {0, 1, 1, {false, false, true, true}});

        // Recover before intake, then finish the one accepted update before
        // asking Telegram to advance its offset. Never poll across a gap.
        while (!example::stopping()) {
            if (!app.settled()) {
                app.plan();
                if (example::stopping()) break;
                app.deliver();
                if (!app.settled()) {
                    std::cerr << "counter.delivery_unresolved: inspect storage before restarting\n";
                    clean = false;
                    break;
                }
            }
            if (example::stopping()) break;
            const auto turn = poller.poll_once();
            if (turn.outcome == net::PollOutcome::Blocked || turn.outcome == net::PollOutcome::Rejected
                || turn.outcome == net::PollOutcome::Stopped) {
                std::cerr << "counter.poll_stopped\n";
                clean = false;
                break;
            }
            example::wait_for(turn.retry_in);
        }
        poller.request_stop();
        clean = runtime.shutdown() && clean;
    }
    return db->close() && clean ? 0 : 1;
} catch (...) {
    std::cerr << "counter.stopped_with_error: verify configuration and durable state\n";
    return 1;
}
