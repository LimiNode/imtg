#include "Application.hpp"
#include "FakeHttp.hpp"
#include "database.hpp"
#include "inline_view.hpp"
#include "test_support.hpp"

#include <chrono>
#include <filesystem>
#include <iostream>

namespace {
using namespace std::chrono_literals;
namespace data = example::data;
using counter::Operation;
using counter::Application;
using example::checked;
using example::UpdateDecision;

const example::Settings config{{91}, "91:fixture", {{8}, {9}}};
const std::string secret(64, 'a');
const auto sent = R"({"message_id":11,"chat":{"id":8}})";

struct Host {
    counter::Tokens tokens{config.bot, secret};
    imtg::ManualClock clock{imtg::ClockTime{1000s}};
    example::FakeHttp http;
    example::net::TelegramBotApi api{config.token, http};
    Application app;

    explicit Host(imtg::IStorageBackend& db) : app(config, tokens, clock, db, api) {}

    void flush(const std::string& response = sent)
    {
        CHECK(!app.settled());
        app.plan();
        http.accept(response);
        app.deliver();
        CHECK(http.replies.empty() && app.settled());
    }

    std::string button(Operation op)
    {
        const auto state = app.snapshot({8});
        return checked(tokens.encode({{"counter.v1"}, 1, checked(counter::encode(
            {{8}, state.session.revision, op})), {}}));
    }

    void click(std::int64_t update_id, const std::string& token,
               std::int64_t message_id = 11, std::uint64_t user = 8)
    {
        data::Message origin{{{8}, data::ChatType::Private}, message_id, 150,
                            data::User{{91}, true, "Demo"}};
        data::CallbackQuery query{"query", {{user}, false, "Ada"}, "instance", origin, {}, token};
        http.accept("true");
        CHECK(app.accept({update_id, query}) == UpdateDecision::Committed);
        CHECK(http.replies.empty() && http.calls.back().first == "answerCallbackQuery");
    }
};

data::Update start(std::int64_t id, std::uint64_t user = 8)
{
    return {id, data::Message{{{static_cast<std::int64_t>(user)}, data::ChatType::Private},
                              1, 150, data::User{{user}, false, "Ada"}, "/start"}};
}

void controls_and_projection()
{
    for (const auto& key : {std::string(64, '0'), std::string(63, 'a'), std::string(63, 'a') + "g"}) {
        bool invalid = false;
        try {
            counter::Tokens rejected(config.bot, key);
        } catch (const std::runtime_error&) {
            invalid = true;
        }
        CHECK(invalid);
    }
    counter::Tokens tokens(config.bot, secret);
    imtg::ManualClock clock(imtg::ClockTime{1000s});
    imtg::ActionRegistry actions(tokens, clock);
    auto handle = counter::bind_controls(actions);
    const auto largest = checked(actions.make_token(handle, counter::Control{
        {(1ULL << 52) - 1}, UINT64_MAX, Operation::Language}));
    CHECK(largest.size() <= 64 && tokens.decode(largest));
    counter::Tokens another({92}, secret);
    CHECK(!another.decode(largest));
    CHECK(!tokens.decode("") && !tokens.decode(largest + "x"));
    auto forged = largest;
    forged.back() = forged.back() == 'A' ? 'B' : 'A';
    CHECK(!tokens.decode(forged));

    imtg::SessionRecord session;
    session.conversation = {config.bot, {8}, imtg::UserInChat{{8}}};
    session.revision = 1;
    session.screen = {"counter", 1};
    auto tree = counter::render(actions, handle, session, {3, true});
    const auto view = example::project(tree, tokens);
    CHECK(view.text == "Счётчик: 3" && view.keyboard.inline_keyboard.size() == 2);
    CHECK(view.keyboard.inline_keyboard[0][1].callback_data ==
          checked(actions.make_token(handle, counter::Control{{8}, 1, Operation::Up})));
    CHECK(view.canonical(11) != view.canonical(12));

    imtg::UiBuilder raw;
    {
        auto root = checked(raw.begin("raw"));
        auto row = checked(raw.row("buttons"));
        checked(raw.button("unsafe", "?", "counter.v1", "8:1i"));
    }
    const auto untyped = checked(raw.finish());
    bool rejected = false;
    try {
        (void)example::project(untyped, tokens);
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    CHECK(rejected);
}

void polling_round_trip()
{
    imtg::InMemoryStorageBackend db;
    Host host(db);
    auto& http = host.http;
    imtg::ReferenceRuntime runtime(host.app.actions(), {}, {}, {});
    example::net::LongPoller poller(config.bot, host.api, runtime,
        [&host](const data::Update& item) { return host.app.accept(item); },
        {0, 1, 1, {false, false, true, true}});
    http.accept(R"([{"update_id":1,"message":{"chat":{"type":"private","id":8},"message_id":1,"date":1,"from":{"id":8,"is_bot":false,"first_name":"Ada"},"text":"/start"}}])");
    CHECK(poller.poll_once().handled == 1);
    host.flush();
    const auto token = host.button(Operation::Up);
    const auto click = [&host, &poller, &http, &token](int update, const std::string& origin) {
        http.accept("[{\"update_id\":" + std::to_string(update) +
            R"(,"callback_query":{"id":"cb","chat_instance":"a","from":{"id":8,"is_bot":false,"first_name":"Ada"},"data":")"
            + token + R"(","message":{"message_id":11,"chat":{"type":"private","id":8},)" + origin + "}}}]");
        http.accept("true");
        CHECK(poller.poll_once().handled == 1);
        CHECK(http.calls.back().first == "answerCallbackQuery");
        return host.app.snapshot({8}).model.value;
    };
    const std::string author = R"("from":{"id":91,"is_bot":true,"first_name":"Demo"})";
    CHECK(click(2, "\"date\":0," + author) == 0);
    CHECK(click(3, "\"date\":42,\"sender_chat\":{}," + author) == 0);
    CHECK(click(4, R"("date":42,"from":{"id":92,"is_bot":true,"first_name":"Other"})") == 0);
    CHECK(click(5, "\"date\":42," + author) == 1);
    host.flush();
    CHECK(http.calls.back().first == "editMessageText");
    CHECK(click(6, "\"date\":42," + author) == 1 && host.app.settled());
    poller.request_stop();
    CHECK(runtime.shutdown());
}

void interaction()
{
    imtg::InMemoryStorageBackend db;
    Host host(db);
    auto& app = host.app;
    CHECK(app.accept(start(1)) == UpdateDecision::Committed);
    host.flush();
    CHECK(host.http.calls.size() == 1 && host.http.calls.back().first == "sendMessage");
    CHECK(host.http.calls.back().second.find("reply_markup") != std::string::npos);
    const auto plus = host.button(Operation::Up);
    host.click(2, plus, 12); // wrong physical message
    host.click(3, plus, 11, 9); // forwarded to another user
    host.click(4, plus + "X");
    host.click(40, host.button(Operation::Language)); // valid signature, wrong screen
    CHECK(app.settled() && app.snapshot({8}).session.revision == 1);
    host.click(5, plus);
    host.flush();
    CHECK(host.http.calls.back().first == "editMessageText");
    CHECK(host.http.calls.back().second.find("message_id=11") != std::string::npos);
    host.click(5, host.button(Operation::Up)); // replayed update ID
    host.click(6, plus); // valid signature, stale revision
    CHECK(app.settled() && app.snapshot({8}).model.value == 1);
    host.click(7, host.button(Operation::Menu));
    host.flush();
    CHECK(app.snapshot({8}).session.state.name == "menu");
    host.click(8, host.button(Operation::Language));
    host.flush();
    CHECK(app.snapshot({8}).model.russian);
    host.click(9, host.button(Operation::Home));
    host.flush();
    CHECK(app.snapshot({8}).model.value == 1);
    CHECK(app.snapshot({8}).session.state.name == "counter");
    CHECK(app.accept(start(10, 9)) == UpdateDecision::Committed);
    host.flush(R"({"message_id":12,"chat":{"id":9}})");
    CHECK(host.http.calls.back().first == "sendMessage");
    CHECK(app.snapshot({9}).model.value == 0 && !app.snapshot({9}).model.russian);
    CHECK(app.snapshot({8}).message == 11 && app.snapshot({9}).message == 12);
    host.click(11, host.button(Operation::Down));
    host.flush();
    host.click(12, host.button(Operation::Down));
    host.flush();
    CHECK(app.snapshot({8}).model.value == -1);
    host.click(13, host.button(Operation::Reset));
    host.flush();
    CHECK(app.snapshot({8}).model.value == 0);
    CHECK(app.snapshot({9}).session.revision == 1);
}

void delayed_and_uncertain()
{
    imtg::InMemoryStorageBackend db;
    Host host(db);
    db.set_failure_injection({false, true, false, false});
    CHECK(host.app.accept(start(1)) == UpdateDecision::Blocked);
    CHECK(host.app.snapshot({8}).session.revision == 0 && db.record_count() == 0);
    CHECK(host.app.accept(start(1)) == UpdateDecision::Committed);
    host.app.plan();
    host.http.replies.push_back({example::net::HttpResponse{429, {},
        R"({"ok":false,"error_code":429,"description":"slow down","parameters":{"retry_after":15}})"}, {}, true});
    host.app.deliver();
    host.clock.advance(14s);
    host.app.deliver();
    CHECK(!host.app.settled() && host.http.calls.size() == 1);
    host.clock.advance(1s);
    host.http.lose();
    host.app.deliver();
    CHECK(host.http.calls.size() == 2 && !host.app.settled());
    Host restarted(db);
    restarted.clock.advance(1h);
    restarted.app.plan();
    restarted.app.deliver();
    CHECK(restarted.http.calls.empty() && !restarted.app.settled());
    CHECK(restarted.app.snapshot({8}).message == 0);
    CHECK(restarted.app.accept(start(2)) == UpdateDecision::Blocked);
    const auto state = restarted.app.snapshot({8});
    const auto intent = imtg::RenderIntentRepository::make_id(state.session.conversation, 1);
    const auto id = imtg::OutboxEffectId::from_slot({intent, state.target.target_identity,
                                                     imtg::EffectKind::Send, "body"});
    auto work = example::begin(db, imtg::TransactionMode::ReadOnly);
    const auto row = checked(imtg::OutboxRepository{}.load(id, *work.transaction()));
    CHECK(row && row->state == imtg::OutboxEffectState::UnknownOutcome);
}

void uncertain_commit()
{
    imtg::InMemoryStorageBackend db;
    Host host(db);
    db.set_failure_injection({false, false, false, true});
    CHECK(host.app.accept(start(1)) == UpdateDecision::Blocked);
    CHECK(host.http.calls.empty());
    Host restarted(db);
    restarted.flush();
    CHECK(restarted.app.accept(start(1)) == UpdateDecision::Committed);
    CHECK(restarted.app.settled() && restarted.app.snapshot({8}).session.revision == 1);
}

void reopen()
{
    namespace fs = std::filesystem;
    const auto path = fs::absolute("counter-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()) + ".mdbx");
    CHECK(!fs::exists(path));
    const auto open = [&path] { return example::open_store(path.u8string().c_str(), config, "counter:1"); };
    {
        auto db = open();
        Host host(*db);
        CHECK(host.app.accept(start(1)) == UpdateDecision::Committed);
        checked(db->close()); // after TX1
    }
    {
        auto db = open();
        Host host(*db);
        host.app.plan();
        checked(db->close()); // after TX2, no HTTP yet
    }
    std::string action;
    {
        auto db = open();
        Host host(*db);
        host.http.accept(sent);
        host.app.deliver();
        CHECK(host.app.settled() && host.http.calls.size() == 1);
        action = host.button(Operation::Down);
        checked(db->close());
    }
    {
        auto db = open();
        Host host(*db);
        host.click(2, action);
        host.flush();
        CHECK(host.http.calls.back().first == "editMessageText");
        checked(db->close());
    }
    {
        auto db = open();
        Host host(*db);
        host.click(2, action);
        CHECK(host.app.settled() && host.app.snapshot({8}).model.value == -1);
        CHECK(host.app.snapshot({8}).message == 11);
        checked(db->close());
    }
    fs::remove(path);
    fs::remove(path.string() + "-lck");
}

} // namespace

int main()
try {
    controls_and_projection();
    polling_round_trip();
    interaction();
    delayed_and_uncertain();
    uncertain_commit();
    reopen();
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
