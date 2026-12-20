#include "Application.hpp"

#ifdef IMTG_TEST_MDBX
#include <imtg/storage/mdbx_storage.hpp>
#include <filesystem>
#endif

#include "test_support.hpp"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace data = guardian::data;
namespace mod = guardian::mod;
namespace transport = guardian::transport;

constexpr std::int64_t start = 1700000000;
constexpr imtg::UserId subject{8};
constexpr imtg::ChatId group{-77};
constexpr imtg::ChatId contact{12345};
const std::string human = R"({"id":8,"first_name":"Ada","is_bot":false})";
const std::string bot = R"({"id":91,"first_name":"guardian","is_bot":true,"username":"ExampleBot"})";
const std::string owner = R"({"id":70,"first_name":"Op","is_bot":false})";
const std::string chat = R"({"id":-77,"type":"supergroup"})";
const std::string join = R"({"update_id":10,"chat_join_request":{"chat":)" + chat
    + R"(,"date":1700000000,"from":)" + human + R"(,"user_chat_id":12345}})";

class Http final : public transport::IHttpTransport {
public:
    bool admin = true;
    bool invite = true;
    bool restrict_right = true;
    bool joined{};
    bool changed{};
    bool restricted{};
    bool banned{};
    std::int64_t ban_until{};
    bool fail_edit{};
    bool rate_limit{};
    bool denied{};
    bool invalid{};
    std::string batch;
    std::vector<std::string> calls;
    std::vector<std::string> bodies;

    std::size_t count(const std::string& method) const
    {
        return static_cast<std::size_t>(std::count(calls.begin(), calls.end(), method));
    }

    transport::HttpExchange execute(const transport::HttpRequest& request,
                                    const transport::CancellationToken& stop) noexcept override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (stop.is_cancelled()) {
            return {{}, transport::HttpFailureKind::Cancelled, false};
        }
        const auto method = request.url.substr(request.url.rfind('/') + 1);
        const auto& body = request.body;
        calls.push_back(method);
        bodies.push_back(body);
        invalid = invalid || !request.max_response_bytes || request.timeout.count() <= 0;
        std::string payload = "true";
        if (method == "getMe") {
            payload = bot;
        } else if (method == "getUpdates") {
            payload = "[" + batch + "]";
        } else if (method == "getChatMember") {
            if (denied) {
                return {transport::HttpResponse{403, {},
                    R"({"ok":false,"error_code":403,"description":"forbidden"})"}, {}, true};
            }
            if (rate_limit) {
                rate_limit = false;
                return {transport::HttpResponse{429, {},
                    R"({"ok":false,"error_code":429,"description":"busy","parameters":{"retry_after":7}})"}, {}, true};
            }
            if (body.find("user_id=91") != std::string::npos) {
                payload = R"({"user":)" + bot + R"(,"status":"administrator","can_invite_users":)"
                    + (invite ? "true" : "false") + R"(,"can_delete_messages":true,"can_restrict_members":)"
                    + (restrict_right ? "true" : "false") + "}";
            } else if (body.find("user_id=70") != std::string::npos) {
                payload = R"({"user":)" + owner + (admin ? R"(,"status":"creator"})" : R"(,"status":"member"})");
            } else if (banned) {
                payload = R"({"user":)" + human + R"(,"status":"kicked","until_date":)"
                    + std::to_string(ban_until) + "}";
            } else if (restricted) {
                payload = R"({"user":)" + human + R"(,"status":"restricted","is_member":true,"until_date":1700000150,)"
                    + R"("can_send_messages":false,"can_send_audios":false,"can_send_documents":false,"can_send_photos":false,"can_send_videos":false,"can_send_video_notes":false,"can_send_voice_notes":false,"can_send_polls":false,"can_send_other_messages":false,"can_add_web_page_previews":false,"can_react_to_messages":false,"can_edit_tag":false,"can_change_info":false,"can_invite_users":false,"can_pin_messages":false,"can_manage_topics":false})";
                if (changed) {
                    payload.replace(payload.find("1700000150"), 10, "1700009999");
                }
            } else {
                payload = R"({"user":)" + human + (joined ? R"(,"status":"member"})" : R"(,"status":"left"})");
            }
        } else if (method == "sendMessage" || method == "editMessageText") {
            if (method == "editMessageText" && fail_edit) {
                return {{}, transport::HttpFailureKind::Timeout, true};
            }
            const auto target = body.find("chat_id=-77") == 0 ? "-77" : "12345";
            payload = std::string(R"({"message_id":51,"chat":{"id":)") + target + "}}";
        } else if (method == "restrictChatMember") {
            restricted = body.find("until_date=0") == std::string::npos;
        } else if (method == "approveChatJoinRequest") {
            joined = true;
        } else if (method == "banChatMember") {
            restricted = joined = false;
            banned = true;
        } else if (method == "unbanChatMember") {
            banned = false;
            invalid = invalid || body.find("only_if_banned=true") == std::string::npos;
        }
        return {transport::HttpResponse{200, {}, R"({"ok":true,"result":)" + payload + "}"}, {}, true};
    }

private:
    std::mutex m_mutex;
};

guardian::Configuration options(mod::Presets preset = mod::Presets::Digits)
{
    guardian::Configuration result;
    result.key[0] = 9;
    result.initial.scope.chat = group;
    result.initial.enabled_challenge_types = preset;
    return result;
}

data::Update command(std::int64_t id, const std::string& text)
{
    data::Message message;
    message.chat = {group, data::ChatType::Supergroup};
    message.from = data::User{{70}, false, "owner"};
    message.message_id = 20;
    message.date = start;
    message.text = text;
    return {id, std::move(message)};
}

struct Scenario {
    explicit Scenario(mod::Presets preset = mod::Presets::Digits, imtg::IStorageBackend* persistent = nullptr)
        : config(options(preset)), api("91:fixture", http),
          identity(api.execute(data::GetMe{}).me.value()),
          app(api, clock, persistent ? *persistent : backend, identity, config, random),
          actions(codec, clock), runtime(actions, {}, {}, {}),
          poller({91}, api, runtime, [this](const data::Update& item) { return app.process(item); })
    {
    }

    void enable()
    {
        CHECK(app.process(command(1, "/guardian_enable@ExampleBot")));
        CHECK(app.process(command(2, "/guardian_dry_run off")));
        const auto policy = app.repository().policy().value().value();
        CHECK(policy.enabled && !policy.dry_run);
    }

    void poll(const std::string& batch)
    {
        http.batch = batch;
        const auto report = poller.poll_once();
        CHECK(report.outcome == transport::PollOutcome::Completed && report.handled == 1);
    }

    mod::NewcomerChallengeRecord active()
    {
        return app.repository().active(subject).value().value();
    }

    std::string choice(imtg::ChatId origin, std::size_t step)
    {
        mod::ChallengeRenderer renderer(config.key);
        const auto current = active();
        CHECK(current.status == mod::ChallengeStatus::AwaitingInput);
        const auto keyboard = renderer.keyboard(current).value();
        std::string token;
        for (const auto& row : keyboard.inline_keyboard) {
            for (const auto& button : row) {
                if (button.text == current.puzzle.expected_sequence.at(step)) {
                    token = button.callback_data;
                }
            }
        }
        CHECK(token.size() == 64);
        const auto source = origin == group ? chat : R"({"type":"private","id":12345})";
        return std::string(R"({"update_id":)") + std::to_string(20 + step)
             + R"(,"callback_query":{"id":"query)" + std::to_string(step)
             + R"(","chat_instance":"test","from":)" + human
             + R"(,"message":{"chat":)" + source
             + R"(,"message_id":51,"date":1700000000},"data":")" + token + R"("}})";
    }

    void solve(imtg::ChatId origin)
    {
        const auto initial = active().puzzle;
        const auto size = initial.expected_sequence.size();
        for (std::size_t step = initial.progress; step < size; ++step) {
            poll(choice(origin, step));
            CHECK(http.calls.back() == "answerCallbackQuery");
            CHECK(app.maintain());
        }
        CHECK(http.count("answerCallbackQuery") == size - initial.progress);
        CHECK(!app.repository().active(subject).value());
        CHECK(app.repository().trust(subject).value()->trusted);
    }

    guardian::Configuration config;
    Http http;
    transport::TelegramBotApi api;
    data::User identity;
    imtg::ManualClock clock{imtg::ClockTime{std::chrono::seconds(start)}};
    imtg::InMemoryStorageBackend backend;
    mod::SystemRandomSource random;
    guardian::Application app;
    imtg::PlainTokenCodec codec;
    imtg::ActionRegistry actions;
    imtg::ReferenceRuntime runtime;
    transport::LongPoller poller;
};

void commands()
{
    Scenario s;
    CHECK(!s.app.repository().policy().value()->enabled);
    s.http.admin = false;
    CHECK(s.app.process(command(100, "/guardian_enable")));
    CHECK(!s.app.repository().policy().value()->enabled);
    s.http.admin = true;
    CHECK(s.app.process(command(101, "/guardian_enable@anotherbot")));
    auto other = command(102, "/guardian_enable");
    std::get<data::Message>(other.payload).chat.id = {-99};
    CHECK(s.app.process(other));
    auto channel = command(109, "/guardian_enable");
    std::get<data::Message>(channel.payload).chat.type = data::ChatType::Channel;
    CHECK(s.app.process(channel));
    CHECK(!s.app.repository().policy().value()->enabled);
    s.enable();
    CHECK(s.app.process(command(103, "/guardian_status")));
    CHECK(s.http.bodies.back().find("revision") != std::string::npos);
    CHECK(s.app.process(command(104, "/guardian_trust @displayname")));
    CHECK(!s.app.repository().trust(subject).value());
    CHECK(s.app.process(command(105, "/guardian_trust 8")));
    CHECK(s.app.repository().trust(subject).value()->trusted);
    CHECK(s.app.process(command(106, "/guardian_revoke_trust 8")));
    CHECK(!s.app.repository().trust(subject).value()->trusted);
    CHECK(s.app.process(command(105, "/guardian_trust 8")));
    CHECK(!s.app.repository().trust(subject).value()->trusted);
    CHECK(s.app.process(command(107, "/guardian_disable")));
    CHECK(!s.app.repository().policy().value()->enabled);
    guardian::Application restarted(s.api, s.clock, s.backend, s.identity, s.config, s.random);
    CHECK(!restarted.repository().policy().value()->dry_run);
    s.app.stop();
    CHECK(!s.app.process(command(108, "/guardian_enable")));
    s.poller.request_stop();
    CHECK(s.poller.poll_once().outcome == transport::PollOutcome::Stopped);
    CHECK(s.runtime.shutdown());
}

void configuration()
{
    std::map<std::string, std::string> env;
    const auto parse = [&env] {
        return guardian::configuration([&env](const char* key) -> const char* {
            auto pos = env.find(key);
            return pos == env.end() ? nullptr : pos->second.c_str();
        });
    };
    CHECK(!parse());
    env = {{"GUARDIAN_BOT_TOKEN", "91:fixture"}, {"GUARDIAN_DATABASE", "unused"},
           {"GUARDIAN_CHAT_ID", "-77"}, {"GUARDIAN_SIGNING_KEY", std::string(64, 'b')}};
    CHECK(parse()->initial.enabled_challenge_types == mod::Presets::Digits);
    env["GUARDIAN_PRESET"] = "word";
    env["GUARDIAN_LOCALE"] = "ru";
    env["GUARDIAN_MODE"] = "post";
    const auto config = parse().value();
    CHECK(config.key.back() == 0xbb && config.initial.scope.chat == group);
    CHECK(config.initial.enabled_challenge_types == mod::Presets::Word);
    CHECK(config.initial.locale == mod::Locale::Russian);
    CHECK(config.initial.verification_mode == mod::VerificationMode::PostJoin);
    const std::map<std::string, std::string> invalid{
        {"GUARDIAN_CHAT_ID", "77"}, {"GUARDIAN_SIGNING_KEY", std::string(64, '0')},
        {"GUARDIAN_DATABASE", ""}, {"GUARDIAN_BOT_TOKEN", ""}, {"GUARDIAN_PRESET", "unknown"},
        {"GUARDIAN_LOCALE", "fr"}, {"GUARDIAN_MODE", "unknown"}};
    for (const auto& entry : invalid) {
        const auto previous = env[entry.first];
        env[entry.first] = entry.second;
        CHECK(!parse());
        env[entry.first] = previous;
    }
    env["GUARDIAN_SIGNING_KEY"].back() = 'x';
    CHECK(!parse());
    CHECK(!guardian::numeric_user("-1") && !guardian::numeric_user("0"));
    CHECK(!guardian::numeric_user("9x") && !guardian::numeric_user("4503599627370496"));
}

const std::string service = R"({"update_id":11,"message":{"message_id":19,"chat":)" + chat
    + R"(,"date":1700000000,"from":)" + owner + R"(,"new_chat_members":[)" + human + "]}}";
const std::string joined = R"({"update_id":10,"chat_member":{"chat":)" + chat
    + R"(,"date":1700000000,"from":)" + owner + R"(,"old_chat_member":{"status":"left","user":)"
    + human + R"(},"new_chat_member":{"status":"member","user":)" + human + "}}}";

void requests()
{
    Scenario s;
    s.enable();
    s.poll(join);
    CHECK(s.app.maintain());
    CHECK(s.http.bodies.back().find("chat_id=12345") != std::string::npos);
    CHECK(s.app.maintain());
    s.solve(contact);
    CHECK(s.http.count("approveChatJoinRequest") == 1 && s.http.joined);
    CHECK(s.app.maintain());
    CHECK(s.http.count("deleteMessage") == 1 && !s.http.invalid);
    CHECK(s.http.count("restrictChatMember") == 0);
}

void fallback()
{
    Scenario s(mod::Presets::Word);
    s.enable();
    s.http.joined = true;
    s.poll(joined);
    const auto id = s.active().id;
    s.poll(service);
    CHECK(s.active().id == id);
    CHECK(s.app.maintain() && s.http.restricted);
    CHECK(s.http.bodies.back().find("until_date=1700000150") != std::string::npos);
    CHECK(s.app.maintain());
    CHECK(s.app.maintain());
    CHECK(s.active().puzzle.type == mod::ChallengeType::Word);
    s.solve(group);
    CHECK(!s.http.restricted && s.http.count("restrictChatMember") == 2);
    CHECK(!s.http.count("banChatMember") && !s.http.invalid);
}

#ifdef IMTG_TEST_MDBX
void resume_pending_keyboard()
{
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    imtg::MdbxStorageConfig config;
    config.path = (std::filesystem::current_path() / ("app-" + std::to_string(stamp))).string();
    config.schema = {1, {{"event_journal", 1}, {"outbox", 1}}};
    std::string first;
    mod::NewcomerChallengeRecord snapshot;
    {
        auto backend = imtg::MdbxStorageBackend::open(config);
        CHECK(backend && backend.value()->validate_schema(config.schema));
        {
            Scenario s(mod::Presets::Word, backend.value().get());
            s.enable();
            s.poll(join);
            CHECK(s.app.maintain() && s.app.maintain());
            first = s.choice(contact, 0);
            s.poll(first);
            snapshot = s.active();
            CHECK(snapshot.status == mod::ChallengeStatus::KeyboardPlanned);
            CHECK(snapshot.puzzle.progress == 1 && s.http.count("answerCallbackQuery") == 1);
            s.poller.request_stop();
            s.app.stop();
            CHECK(s.runtime.shutdown());
        }
        CHECK(backend.value()->close());
    }
    auto backend = imtg::MdbxStorageBackend::open(config);
    CHECK(backend && backend.value()->validate_schema(config.schema));
    {
        // A changed initial preset must not reset a persisted policy.
        Scenario s(mod::Presets::Digits, backend.value().get());
        CHECK(s.app.repository().policy().value()->enabled_challenge_types == mod::Presets::Word);
        s.poll(join);
        s.poll(first);
        CHECK(!s.http.count("answerCallbackQuery") && !s.http.count("sendMessage"));
        CHECK(s.active().revision == snapshot.revision && s.app.maintain());
        const auto resumed = s.active();
        CHECK(resumed.id == snapshot.id && resumed.expires_at == snapshot.expires_at);
        CHECK(resumed.puzzle.progress == 1 && resumed.puzzle.permutation == snapshot.puzzle.permutation);
        CHECK(s.http.count("editMessageText") == 1);
        s.solve(contact);
        CHECK(s.http.count("approveChatJoinRequest") == 1);
        CHECK(!s.http.count("sendMessage") && !s.http.invalid);
    }
    CHECK(backend.value()->close());
}
#endif

void conditional_unban()
{
    for (bool changed : {false, true}) {
        Scenario s;
        s.enable();
        s.http.joined = true;
        s.poll(service);
        const auto id = s.active().id;
        CHECK(s.app.maintain() && s.app.maintain() && s.app.maintain());
        s.clock.advance(std::chrono::seconds(30));
        CHECK(s.app.maintain() && s.http.banned);
        CHECK(s.http.count("banChatMember") == 1);
        if (changed) {
            s.http.ban_until = start + 3600;
        }
        CHECK(s.app.maintain());
        CHECK(s.http.banned == changed && !s.http.invalid);
        CHECK(s.http.count("unbanChatMember") == (changed ? 0 : 1));
        CHECK(s.app.repository().challenge(id).value()->status == (changed
            ? mod::ChallengeStatus::Overridden : mod::ChallengeStatus::Removed));
    }
}

void negative_controls()
{
    {
        Scenario s;
        s.enable();
        const auto count = s.http.calls.size();
        CHECK(s.app.process({10, data::ChatJoinRequest{
            {group, data::ChatType::Channel}, {subject, false, "Ada"}, contact, start}}));
        CHECK(!s.app.repository().active(subject).value() && s.http.calls.size() == count);
    }
    {
        Scenario s;
        s.enable();
        s.http.denied = true;
        s.poll(join);
        CHECK(!s.app.repository().active(subject).value());
    }
    {
        Scenario s;
        s.enable();
        s.poll(join);
        const auto sends = s.http.count("sendMessage");
        s.http.rate_limit = true;
        CHECK(s.app.maintain() && s.app.retry_at() == start + 7);
        const auto count = s.http.calls.size();
        s.clock.advance(std::chrono::seconds(6));
        CHECK(s.app.maintain() && s.http.calls.size() == count);
        s.clock.advance(std::chrono::seconds(1));
        CHECK(s.app.maintain() && s.http.count("sendMessage") == sends + 1);
        CHECK(s.active().status == mod::ChallengeStatus::KeyboardPlanned);
        s.clock.advance(std::chrono::seconds(24));
        CHECK(s.app.maintain(false));
        CHECK(s.active().status == mod::ChallengeStatus::DeclinePlanned);
        CHECK(!s.http.count("declineChatJoinRequest"));
        CHECK(s.app.maintain() && s.http.count("declineChatJoinRequest") == 1);
    }
    {
        Scenario s;
        CHECK(s.app.process(command(1, "/guardian_enable")));
        s.poll(join);
        CHECK(!s.app.repository().active(subject).value());
        CHECK(s.app.maintain() && !s.http.count("approveChatJoinRequest"));
        CHECK(s.http.count("getChatMember") == 1);
    }
    {
        Scenario s;
        s.enable();
        s.http.invite = false;
        s.poll(join);
        CHECK(!s.app.repository().active(subject).value());
        s.http.restrict_right = false;
        s.http.joined = true;
        s.poll(service);
        CHECK(!s.app.repository().active(subject).value());
        CHECK(!s.http.count("restrictChatMember"));
    }
    {
        Scenario s;
        s.enable();
        s.http.joined = true;
        s.poll(service);
        const auto id = s.active().id;
        CHECK(s.app.maintain() && s.http.restricted);
        s.http.changed = true;
        CHECK(s.app.maintain());
        CHECK(!s.app.repository().active(subject).value());
        CHECK(s.app.repository().challenge(id).value()->status == mod::ChallengeStatus::Overridden);
        CHECK(s.http.count("restrictChatMember") == 1 && s.http.restricted);
    }
    {
        Scenario s;
        s.enable();
        s.http.rate_limit = true;
        const data::Update update{10, data::ChatJoinRequest{
            {group, data::ChatType::Supergroup}, {subject, false, "Ada"}, contact, start}};
        CHECK(!s.app.process(update) && s.app.retry_at() == start + 7);
        const auto calls = s.http.calls.size();
        CHECK(!s.app.process(update) && s.http.calls.size() == calls);
        CHECK(!s.app.repository().active(subject).value());
        s.clock.advance(std::chrono::seconds(7));
        s.poll(join);
        CHECK(s.app.maintain());
        s.http.fail_edit = true;
        CHECK(s.app.maintain());
        CHECK(s.active().status == mod::ChallengeStatus::UnknownOutcome);
        s.clock.advance(std::chrono::seconds(90));
        CHECK(s.app.maintain());
        CHECK(s.http.count("editMessageText") == 1 && !s.http.count("declineChatJoinRequest"));
    }
}

void replay_disabled()
{
    Scenario s;
    const data::Update update{10, data::ChatJoinRequest{
        {group, data::ChatType::Supergroup}, {subject, false, "Ada"}, contact, start}};
    CHECK(s.app.process(update));
    s.enable();
    CHECK(s.app.process(update));
    CHECK(!s.app.repository().active(subject).value());
}

void replay_denied()
{
    Scenario s;
    s.enable();
    const data::Update update{10, data::ChatJoinRequest{
        {group, data::ChatType::Supergroup}, {subject, false, "Ada"}, contact, start}};
    s.http.denied = true;
    CHECK(s.app.process(update));
    s.http.denied = false;
    CHECK(s.app.process(update));
    CHECK(!s.app.repository().active(subject).value());
}

void replay_command()
{
    Scenario s;
    auto update = command(99, "/guardian_enable");
    s.http.admin = false;
    CHECK(s.app.process(update));
    s.http.admin = true;
    CHECK(s.app.process(update));
    CHECK(!s.app.repository().policy().value()->enabled);
}

void no_keyboard_no_decline()
{
    Scenario s;
    s.enable();
    s.poll(join);
    s.clock.advance(std::chrono::seconds(31));
    CHECK(s.app.maintain());
    CHECK(s.http.count("declineChatJoinRequest") == 0);
}

void late_keyboard()
{
    Scenario s;
    s.enable();
    s.poll(join);
    CHECK(s.app.maintain());
    s.clock.advance(std::chrono::seconds(20));
    CHECK(s.app.maintain());
    CHECK(s.active().expires_at == start + 50);
}

} // namespace

int main()
{
    int failures{};
    for (auto scenario : {replay_disabled, replay_denied, replay_command, no_keyboard_no_decline, late_keyboard}) {
        try {
            scenario();
        } catch (const std::exception& failure) {
            std::cerr << failure.what() << '\n';
            ++failures;
        }
    }
    if (failures) return failures;
    configuration();
    commands();
    requests();
    fallback();
    conditional_unban();
    negative_controls();
#ifdef IMTG_TEST_MDBX
    resume_pending_keyboard();
#endif
}
