#include "Queue.hpp"
#include "FakeHttp.hpp"
#include "database.hpp"
#include "test_support.hpp"

#include <chrono>
#include <filesystem>
#include <iostream>

namespace {
using namespace std::chrono_literals;
using State = imtg::OutboxEffectState;
using example::checked;
using notification::Queue;
using notification::Event;

const example::Settings config{{91}, "91:fixture", {{8}}};
const auto sent = R"({"message_id":12,"chat":{"id":8}})";
const Event event{"build.17", {8}, 100, "Complete: docs"};

template<class Function>
void refused(Function call)
{
    bool caught = false;
    try {
        call();
    } catch (const std::runtime_error&) {
        caught = true;
    }
    CHECK(caught);
}

void recovery(std::chrono::milliseconds fraction)
{
    namespace fs = std::filesystem;
    const auto path = fs::absolute("notification-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()) + ".mdbx");
    CHECK(!fs::exists(path));
    const auto open = [&path] { return example::open_store(path.u8string().c_str(), config, "notification:1"); };
    example::FakeHttp http;
    example::net::TelegramBotApi api(config.token, http);
    imtg::ManualClock clock(imtg::ClockTime{99s});
    {
        auto db = open();
        Queue queue(config, *db, clock);
        CHECK(queue.enqueue(event) && !queue.enqueue(event));
        refused([&queue] { queue.enqueue({event.id, {8}, 100, "changed"}); });
        refused([&queue] { queue.enqueue({"other", {9}, 100, "wrong account"}); });
        CHECK(!queue.turn(api) && http.calls.empty());
        const auto row = queue.inspect(event.id);
        CHECK(row.attempts == 0 && row.event.text == event.text);
        checked(db->close());
    }
    auto wrong = config;
    wrong.bot.value = 92;
    refused([&path, &wrong] {
        (void)example::open_store(path.u8string().c_str(), wrong, "notification:1");
    });
    clock.advance(1s + fraction);
    {
        auto db = open();
        Queue queue(config, *db, clock);
        http.replies.push_back({example::net::HttpResponse{429, {},
            R"({"ok":false,"error_code":429,"description":"wait","parameters":{"retry_after":15}})"}, {}, true});
        CHECK(queue.turn(api) == State::RetryableFailure);
        CHECK(queue.inspect(event.id).next == (fraction == 0ms ? 115u : 116u));
        checked(db->close());
    }
    {
        auto db = open();
        Queue queue(config, *db, clock);
        clock.advance(14s);
        CHECK(!queue.turn(api) && http.calls.size() == 1);
        clock.advance(1s);
        if (fraction != 0ms) {
            CHECK(!queue.turn(api) && http.calls.size() == 1);
            clock.advance(1s - fraction);
        }
        http.accept(sent);
        CHECK(queue.turn(api) == State::Succeeded);
        const auto row = queue.inspect(event.id);
        CHECK(row.message == 12 && row.attempts == 2);
        CHECK(!queue.enqueue(event));
        CHECK(queue.enqueue({"new", {8}, 100, "before crash"}));
        checked(db->close());
    }
    {
        auto db = open();
        Queue queue(config, *db, clock);
        auto claimed = queue.claim();
        CHECK(claimed && claimed->event.id == "new");
        queue.admit(*claimed);
        checked(db->close()); // admitted: even a crash before HTTP is uncertain
    }
    {
        auto db = open();
        Queue queue(config, *db, clock);
        clock.advance(31s);
        CHECK(queue.turn(api) == State::UnknownOutcome);
        CHECK(queue.inspect("new").state == State::UnknownOutcome);
        CHECK(!queue.turn(api));
        CHECK(!queue.turn(api) && http.calls.size() == 2);
        checked(db->close());
    }
    fs::remove(path);
    fs::remove(path.string() + "-lck");
}

void fencing_and_gaps()
{
    imtg::InMemoryStorageBackend db;
    imtg::ManualClock clock(imtg::ClockTime{100s});
    Queue queue(config, db, clock);
    CHECK(queue.enqueue(event));
    auto claim = queue.claim();
    CHECK(claim);
    auto forged = *claim;
    forged.event.text = "other";
    refused([&queue, &forged] { queue.admit(forged); });
    clock.advance(31s);
    Queue next(config, db, clock);
    auto current = next.claim();
    CHECK(current && current->attempts == 2);
    refused([&queue, &claim] { queue.admit(*claim); });
    db.set_failure_injection({false, false, false, true});
    refused([&next, &current] { next.admit(*current); });
    clock.advance(31s);
    Queue recovery(config, db, clock);
    example::FakeHttp http;
    example::net::TelegramBotApi api(config.token, http);
    CHECK(recovery.turn(api) == State::UnknownOutcome && http.calls.empty());

    for (unsigned i = 0; i < 40; ++i) {
        CHECK(queue.enqueue({"a" + std::to_string(i), {8}, 2000000, "later"}));
    }
    CHECK(queue.enqueue({"z", {8}, 0, "due"}));
    Queue scan(config, db, clock);
    CHECK(!scan.turn(api));
    http.lose();
    CHECK(scan.turn(api) == State::UnknownOutcome);
    CHECK(scan.inspect("z").state == State::UnknownOutcome);
    CHECK(http.calls.size() == 1);

    auto work = example::begin(db, imtg::TransactionMode::ReadOnly);
    for (const auto* ns : {"sessions", "render_intents", "outbox_effects"}) {
        CHECK(checked(work.transaction()->scan(ns, "", 1)).empty());
    }
}

void fractional_retry_deadlines()
{
    for (const bool limited : {true, false}) {
        imtg::InMemoryStorageBackend db;
        imtg::ManualClock clock{imtg::ClockTime{100s + 999ms}};
        example::FakeHttp http;
        example::net::TelegramBotApi api{config.token, http};
        if (limited) {
            http.replies.push_back({example::net::HttpResponse{429, {},
                R"({"ok":false,"error_code":429,"description":"wait","parameters":{"retry_after":15}})"}, {}, true});
        } else {
            http.replies.push_back({{}, example::net::HttpFailureKind::Network, false});
        }
        {
            Queue queue(config, db, clock);
            CHECK(queue.enqueue(event));
            CHECK(queue.turn(api) == State::RetryableFailure);
        }
        // Restart at the truncated second, still 999 ms before the retry is due.
        clock.advance((limited ? 15s : 2s) - 999ms);
        Queue restarted(config, db, clock);
        http.accept(sent);
        CHECK(!restarted.turn(api) && http.calls.size() == 1);
        clock.advance(999ms);
        CHECK(!restarted.turn(api) && http.calls.size() == 1);
        clock.advance(1ms);
        CHECK(restarted.turn(api) == State::Succeeded && http.calls.size() == 2);
    }
}

void bounded_attempts()
{
    imtg::InMemoryStorageBackend db;
    imtg::ManualClock clock(imtg::ClockTime{100s});
    example::FakeHttp http;
    example::net::TelegramBotApi api(config.token, http);
    CHECK(Queue(config, db, clock).enqueue(event));
    for (int i = 1; i <= 5; ++i) {
        http.replies.push_back({{}, example::net::HttpFailureKind::Network, false});
        Queue queue(config, db, clock);
        CHECK(queue.turn(api) == (i == 5 ? State::Failed : State::RetryableFailure));
        clock.advance(1h);
    }
    CHECK(!Queue(config, db, clock).turn(api));
    CHECK(http.calls.size() == 5);
}

} // namespace

int main()
try {
    recovery(0ms);
    recovery(999ms);
    fencing_and_gaps();
    fractional_retry_deadlines();
    bounded_attempts();
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
