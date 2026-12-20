#include "Application.hpp"
#include "operations.hpp"

#include <imtg/storage/mdbx_storage.hpp>
#include <imtg/telegram_transport/KurlykHttpTransport.hpp>

#include <kurlyk.hpp>
#include <logit.hpp>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <future>
#include <iostream>
#include <optional>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

using guardian::transport::PollOutcome;
using std::chrono_literals::operator""ms;
using std::chrono_literals::operator""s;

std::atomic_bool stopping{false};
static_assert(std::atomic_bool::is_always_lock_free, "signal handler requires lock-free atomic");

void request_stop(int)
{
    stopping.store(true, std::memory_order_relaxed);
}

class Networking {
public:
    Networking() { kurlyk::init(true); }
    ~Networking() { kurlyk::deinit(); }
};

bool serve(guardian::Application& app, guardian::transport::LongPoller& poller,
           std::optional<guardian::SkipPermit> permit)
{
    while (!stopping.load()) {
        if (!app.maintain()) {
            return stopping.load();
        }
        if (app.now() < app.retry_at()) {
            std::this_thread::sleep_for(250ms);
            continue;
        }
        const auto report = poller.poll_once();
        if (report.outcome == PollOutcome::Stopped) {
            return stopping.load();
        }
        if (report.outcome == PollOutcome::Rejected) {
            std::cerr << "guardian.poll_rejected\n";
            return false;
        }
        if (report.outcome == PollOutcome::Blocked) {
            if (!app.recover_poll(poller, report, permit)) return false;
            continue;
        }
        permit.reset(); // Permission never applies to a later polling turn.
        if (report.overloaded) {
            std::cerr << "guardian.overload " << report.overloaded << '\n';
        }
        if (report.outcome == PollOutcome::Retry) {
            std::cerr << "guardian.poll_retry\n";
        }
        if (report.retry_in.count() > 0) {
            const auto deadline = std::chrono::steady_clock::now() + report.retry_in;
            auto next_maintenance = std::chrono::steady_clock::now() + 1s;
            while (!stopping.load() && std::chrono::steady_clock::now() < deadline) {
                std::this_thread::sleep_for(100ms);
                if (std::chrono::steady_clock::now() >= next_maintenance) {
                    if (!app.maintain(report.transport != guardian::transport::TelegramOutcome::RateLimited)) {
                        return stopping.load();
                    }
                    next_maintenance = std::chrono::steady_clock::now() + 1s;
                }
            }
        }
    }
    return true;
}

int run(guardian::Configuration config)
{
    Networking network;
    guardian::transport::KurlykHttpTransport http;
    guardian::transport::TelegramBotApiConfig limits;
    limits.max_response_bytes = 512 * 1024;
    limits.timeout = 2s;
    guardian::transport::TelegramBotApi api(std::move(config.token), http, limits);
    const auto identity = api.execute(guardian::data::GetMe{});
    if (!identity.me || stopping.load() || (config.skip && config.skip->bot.value != identity.me->id.value)) {
        std::cerr << "guardian.identity_unconfirmed\n";
        return 2;
    }
    imtg::MdbxStorageConfig database;
    database.path = config.database;
    database.schema = {1, {{"event_journal", 1}, {"outbox", 1}}};
    auto storage = imtg::MdbxStorageBackend::open(database);
    if (!storage || !storage.value()->validate_schema(database.schema)) {
        std::cerr << "guardian.storage_unavailable\n";
        return 2;
    }
    bool clean = false;
    {
        imtg::SystemClock clock;
        guardian::mod::SystemRandomSource random;
        guardian::Application app(api, clock, *storage.value(), *identity.me, config, random);
        // No UI routes: this registry is required by ReferenceRuntime only.
        // Guardian callbacks exclusively use ChallengeRenderer's authenticated tokens.
        imtg::PlainTokenCodec unused_ui_codec;
        imtg::ActionRegistry actions(unused_ui_codec, clock);
        imtg::ReferenceRuntime runtime(actions, {}, {}, {});
        guardian::transport::LongPoller poller({identity.me->id.value}, api, runtime,
            [&app](const guardian::data::Update& update) { return app.process(update); },
            {0, 1, 1});
        auto coordinator = std::async(std::launch::async, [&app, &poller, permit = config.skip] {
            return serve(app, poller, permit);
        });
        while (coordinator.wait_for(100ms) != std::future_status::ready && !stopping.load()) {}
        poller.request_stop();
        app.stop();
        clean = coordinator.get();
        if (!runtime.shutdown()) {
            clean = false;
        }
    }
    return storage.value()->close() && clean ? 0 : 1;
}

} // namespace

int main(int argc, char** argv)
{
    try {
        const guardian::Lookup lookup = [](const char* name) { return std::getenv(name); };
        const std::vector<std::string_view> args(argv + 1, argv + argc);
        if (!args.empty() && args.front() != "skip-blocked") {
            const auto time = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            if (guardian::offline(args, lookup, time, std::cout)) return 0;
            std::cerr << "guardian.offline_rejected_or_unconfirmed\n";
            return 2;
        }
        auto config = guardian::configuration(lookup);
        if (config && !args.empty()) {
            config->skip = guardian::skip_permit(args, lookup);
            if (!config->skip) config.reset();
        }
        if (!config) {
            std::cerr << "guardian.configuration_invalid\n";
            return 2;
        }
        std::signal(SIGINT, request_stop);
        std::signal(SIGTERM, request_stop);
        LOGIT_ADD_MEMORY_LOGGER(64, 4096, 0);
        LOGIT_SET_MAX_QUEUE(128);
        LOGIT_SET_QUEUE_POLICY(LOGIT_QUEUE_DROP_NEWEST);
        const auto result = run(std::move(*config));
        LOGIT_WAIT();
        LOGIT_SHUTDOWN();
        return result;
    } catch (...) {
        // Never print exception text, URLs, request bodies, secrets or Telegram responses.
        std::cerr << "guardian.stopped_with_error\n";
        return 1;
    }
}
