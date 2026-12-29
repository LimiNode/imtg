#include "Application.hpp"

#ifdef IMTG_TEST_MDBX
#include "operations.hpp"
#include <imtg/storage/mdbx_storage.hpp>
#include <filesystem>
#endif

#include "test_support.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <iostream>
#include <map>
#include <mutex>
#include <sstream>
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
    bool bot_subject{};
    bool changed{};
    bool restricted{};
    bool banned{};
    std::int64_t ban_until{};
    std::int64_t restriction_until{};
    imtg::ManualClock* clock{};
    std::map<std::string, std::chrono::milliseconds> latency;
    std::string reject;
    std::string lost;
    guardian::Application* stop_during_request{};
    bool fail_edit{};
    bool rate_limit{};
    bool denied{};
    bool invalid{};
    bool too_large{};
    bool webhook{};
    bool ordinary_group{};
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
        if (clock) clock->advance(latency[method]);
        if (stop_during_request) stop_during_request->stop();
        if (method == reject) {
            return {transport::HttpResponse{400, {},
                R"({"ok":false,"error_code":400,"description":"rejected"})"}, {}, true};
        }
        if (method == lost) return {{}, transport::HttpFailureKind::Network, true};
        const auto until = [&]() {
            std::int64_t value{};
            const auto pos = body.find("until_date=");
            invalid = invalid || pos == std::string::npos
                || std::from_chars(body.data() + pos + 11, body.data() + body.size(), value).ec != std::errc{};
            return value;
        };
        invalid = invalid || !request.max_response_bytes || request.timeout.count() <= 0;
        const auto person = bot_subject ? R"({"id":8,"first_name":"Other","is_bot":true})" : human;
        std::string payload = "true";
        if (method == "getMe") {
            payload = bot;
        } else if (method == "getWebhookInfo") {
            payload = webhook
                ? R"({"url":"set","has_custom_certificate":false,"pending_update_count":2})"
                : R"({"url":"","has_custom_certificate":false,"pending_update_count":2})";
        } else if (method == "getChat") {
            payload = ordinary_group ? R"({"id":-77,"type":"group"})" : chat;
        } else if (method == "getUpdates") {
            if (too_large) return {{}, transport::HttpFailureKind::ResponseTooLarge, true};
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
                payload = R"({"user":)" + person + R"(,"status":"kicked","until_date":)"
                    + std::to_string(ban_until) + "}";
            } else if (restricted) {
                payload = R"({"user":)" + person + R"(,"status":"restricted","is_member":true,"until_date":)"
                    + std::to_string(changed ? start + 9999 : restriction_until) + ","
                    + R"("can_send_messages":false,"can_send_audios":false,"can_send_documents":false,"can_send_photos":false,"can_send_videos":false,"can_send_video_notes":false,"can_send_voice_notes":false,"can_send_polls":false,"can_send_other_messages":false,"can_add_web_page_previews":false,"can_react_to_messages":false,"can_edit_tag":false,"can_change_info":false,"can_invite_users":false,"can_pin_messages":false,"can_manage_topics":false})";
            } else {
                payload = R"({"user":)" + person + (joined ? R"(,"status":"member"})" : R"(,"status":"left"})");
            }
        } else if (method == "sendMessage" || method == "editMessageText") {
            if (method == "editMessageText" && fail_edit) {
                return {{}, transport::HttpFailureKind::Timeout, true};
            }
            const auto target = body.find("chat_id=-77") == 0 ? "-77" : "12345";
            payload = std::string(R"({"message_id":51,"chat":{"id":)") + target + "}}";
        } else if (method == "restrictChatMember") {
            restriction_until = until();
            restricted = restriction_until != 0;
        } else if (method == "approveChatJoinRequest") {
            joined = true;
        } else if (method == "banChatMember") {
            ban_until = until();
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

guardian::Configuration options(mod::Presets preset = mod::Presets::Digits,
                                guardian::Trial trial = guardian::Trial::Enforce)
{
    guardian::Configuration result;
    result.initial.scope.bot = {91};
    result.trial = trial;
    result.operator_id = {70};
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
    explicit Scenario(mod::Presets preset = mod::Presets::Digits, imtg::IStorageBackend* persistent = nullptr,
                      guardian::Trial trial = guardian::Trial::Enforce)
        : config(options(preset, trial)), api("91:fixture", http),
          identity(api.execute(data::GetMe{}).me.value()),
          app(api, clock, persistent ? *persistent : backend, identity, config, random),
          actions(codec, clock), runtime(actions, {}, {}, {}),
          poller({91}, api, runtime, [this](const data::Update& item) { return app.process(item); }, {0, 1, 1})
    {
        http.clock = &clock;
    }

    void enable()
    {
        CHECK(app.process(command(1, "/guardian_enable@ExampleBot")) == transport::UpdateDecision::Committed);
        CHECK(app.process(command(2, "/guardian_dry_run off")) == transport::UpdateDecision::Committed);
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
    CHECK(s.app.process(command(100, "/guardian_enable")) == transport::UpdateDecision::Committed);
    CHECK(!s.app.repository().policy().value()->enabled);
    s.http.admin = true;
    CHECK(s.app.process(command(101, "/guardian_enable@anotherbot")) == transport::UpdateDecision::Committed);
    auto other = command(102, "/guardian_enable");
    std::get<data::Message>(other.payload).chat.id = {-99};
    CHECK(s.app.process(other) == transport::UpdateDecision::Committed);
    auto channel = command(109, "/guardian_enable");
    std::get<data::Message>(channel.payload).chat.type = data::ChatType::Channel;
    CHECK(s.app.process(channel) == transport::UpdateDecision::Committed);
    CHECK(!s.app.repository().policy().value()->enabled);
    s.enable();
    CHECK(s.app.process(command(103, "/guardian_status")) == transport::UpdateDecision::Committed);
    CHECK(s.http.bodies.back().find("revision") != std::string::npos);
    CHECK(s.app.process(command(104, "/guardian_trust @displayname")) == transport::UpdateDecision::Committed);
    CHECK(!s.app.repository().trust(subject).value());
    CHECK(s.app.process(command(105, "/guardian_trust 8")) == transport::UpdateDecision::Committed);
    CHECK(s.app.repository().trust(subject).value()->trusted);
    CHECK(s.app.process(command(106, "/guardian_revoke_trust 8")) == transport::UpdateDecision::Committed);
    CHECK(!s.app.repository().trust(subject).value()->trusted);
    CHECK(s.app.process(command(105, "/guardian_trust 8")) == transport::UpdateDecision::Committed);
    CHECK(!s.app.repository().trust(subject).value()->trusted);
    CHECK(s.app.process(command(107, "/guardian_disable")) == transport::UpdateDecision::Committed);
    CHECK(!s.app.repository().policy().value()->enabled);
    guardian::Application restarted(s.api, s.clock, s.backend, s.identity, s.config, s.random);
    CHECK(!restarted.repository().policy().value()->dry_run);
    s.app.stop();
    CHECK(s.app.process(command(108, "/guardian_enable")) == transport::UpdateDecision::Retry);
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
           {"GUARDIAN_BOT_ID", "91"}, {"GUARDIAN_OPERATOR_ID", "70"},
           {"GUARDIAN_CHAT_ID", "-77"}, {"GUARDIAN_SIGNING_KEY", std::string(64, 'b')}};
    CHECK(parse()->trial == guardian::Trial::Connection && !parse()->metrics);
    env["GUARDIAN_TRIAL"] = "L1";
    CHECK(parse()->trial == guardian::Trial::Observe);
    env["GUARDIAN_TRIAL"] = "L2";
    env["GUARDIAN_METRICS"] = "on";
    CHECK(parse()->trial == guardian::Trial::Enforce && parse()->metrics);
    CHECK(parse()->initial.enabled_challenge_types == mod::Presets::Digits);
    CHECK(!parse()->mdbx_max_bytes);
    for (const auto* invalid : {"", "-1", "0", "15", "16MiB", "18446744073709551615"}) {
        env["GUARDIAN_MDBX_MAX_MIB"] = invalid;
        CHECK(!parse());
    }
    env["GUARDIAN_MDBX_MAX_MIB"] = "64";
    CHECK(parse()->mdbx_max_bytes == 64 * 1024 * 1024);
    env["GUARDIAN_PRESET"] = "word";
    env["GUARDIAN_LOCALE"] = "ru";
    env["GUARDIAN_MODE"] = "post";
    env["GUARDIAN_OVERLOAD"] = "manual";
    env["GUARDIAN_RESET"] = "on";
    env["GUARDIAN_DELIVERY_TIMEOUT"] = "18";
    const auto config = parse().value();
    CHECK(config.key.back() == 0xbb && config.initial.scope.chat == group);
    CHECK(config.initial.enabled_challenge_types == mod::Presets::Word);
    CHECK(config.initial.locale == mod::Locale::Russian);
    CHECK(config.initial.verification_mode == mod::VerificationMode::PostJoin);
    CHECK(config.initial.overload == mod::OverloadPolicy::ManualReview);
    CHECK(config.initial.allow_reset && config.initial.delivery_timeout == 18);
    const std::map<std::string, std::string> invalid{
        {"GUARDIAN_BOT_ID", "92"}, {"GUARDIAN_OPERATOR_ID", "91"},
        {"GUARDIAN_TRIAL", "production"}, {"GUARDIAN_METRICS", "true"},
        {"GUARDIAN_CHAT_ID", "77"}, {"GUARDIAN_SIGNING_KEY", std::string(64, '0')},
        {"GUARDIAN_DATABASE", ""}, {"GUARDIAN_BOT_TOKEN", ""}, {"GUARDIAN_PRESET", "unknown"},
        {"GUARDIAN_LOCALE", "fr"}, {"GUARDIAN_MODE", "unknown"}, {"GUARDIAN_RESET", "yes"},
        {"GUARDIAN_OVERLOAD", "ban"}, {"GUARDIAN_DELIVERY_TIMEOUT", "241"}};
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

void preflight()
{
    Http http;
    transport::TelegramBotApi api("91:fixture", http);
    auto config = options();
    const auto probe = [&api, &config] { return guardian::check_scope(api, config); };
    config.initial.scope.bot.value = 92;
    CHECK(!probe() && http.calls.size() == 1);
    config.initial.scope.bot.value = 91;
    http.webhook = true;
    CHECK(!probe() && !http.count("getChat"));
    http.webhook = false;
    http.ordinary_group = true;
    CHECK(!probe() && !http.count("getChatMember"));
    http.ordinary_group = false;
    http.invite = false;
    CHECK(!probe());
    config.initial.verification_mode = mod::VerificationMode::PostJoin;
    CHECK(probe());
    http.invite = true;
    http.restrict_right = false;
    CHECK(!probe());
    config.initial.verification_mode = mod::VerificationMode::JoinRequest;
    CHECK(probe());
    http.admin = false;
    CHECK(!probe());
    http.admin = true;
    for (const auto* method : {"getMe", "getWebhookInfo", "getChat", "getChatMember"}) {
        http.lost = method;
        CHECK(!probe());
    }
    for (const auto& call : http.calls) {
        CHECK(call == "getMe" || call == "getChat" || call == "getWebhookInfo" || call == "getChatMember");
    }
}

void trial_ceiling()
{
    for (const auto level : {guardian::Trial::Connection, guardian::Trial::Observe}) {
        Scenario s(mod::Presets::Digits, nullptr, level);
        const auto run = [&s](int id, const char* text) {
            CHECK(s.app.process(command(id, text)) == transport::UpdateDecision::Committed);
        };
        run(1, "/guardian_enable");
        run(2, "/guardian_dry_run off");
        run(3, "/guardian_trust 8");
        run(4, "/guardian_status");
        CHECK(s.http.bodies.back().find("revision") != std::string::npos);
        CHECK(!s.app.repository().trust(subject).value());
        const auto policy = s.app.repository().policy().value().value();
        CHECK(policy.enabled == (level == guardian::Trial::Observe) && policy.dry_run);
        const auto count = s.http.calls.size();
        s.poll(joined);
        s.poll(service);
        s.clock.advance(std::chrono::seconds(60));
        CHECK(s.app.maintain() && !s.app.repository().active(subject).value());
        CHECK(s.http.calls.size() == count + 2 && !s.app.last_turn().http_starts);
        const auto journal = s.app.repository().journal(0, 64).value();
        const auto observations = std::count_if(journal.begin(), journal.end(), [](const auto& row) {
            return row.event == mod::JournalEvent::DryRun;
        });
        CHECK((observations > 0) == (level == guardian::Trial::Observe));
        guardian::Application reopen(s.api, s.clock, s.backend, s.identity, s.config, s.random);
        s.http.batch = joined;
        const auto replay = s.api.execute(data::GetUpdates{});
        CHECK(replay.succeeded() && replay.updates.size() == 1);
        CHECK(reopen.process(replay.updates.front()) == transport::UpdateDecision::Committed);
        CHECK(reopen.repository().journal(0, 64).value().size() == journal.size());
    }
    Scenario enabled;
    enabled.enable();
    auto config = enabled.config;
    config.trial = guardian::Trial::Observe;
    bool refused = false;
    try {
        guardian::Application reopen(enabled.api, enabled.clock, enabled.backend, enabled.identity, config, enabled.random);
    } catch (const std::runtime_error&) {
        refused = true;
    }
    CHECK(refused && !enabled.app.repository().policy().value()->dry_run);
}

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
    CHECK(s.http.restriction_until == start + 180);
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
    const auto path = (std::filesystem::current_path() / ("app-" + std::to_string(stamp))).string();
    auto config = guardian::database_config(path, 64 * 1024 * 1024);
    auto binding = options();
    std::string first;
    mod::NewcomerChallengeRecord snapshot;
    {
        auto backend = imtg::MdbxStorageBackend::open(config);
        CHECK(backend && backend.value()->validate_schema(config.schema));
        CHECK(backend.value()->opening_geometry().size_upper == 64 * 1024 * 1024);
        CHECK(!guardian::check_trial_store(*backend.value(), binding, false));
        CHECK(guardian::check_trial_store(*backend.value(), binding, true));
        CHECK(!guardian::check_trial_store(*backend.value(), binding, true));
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
    CHECK(!imtg::MdbxStorageBackend::open(guardian::database_config(path, 32 * 1024 * 1024)));
    config = guardian::database_config(path);
    auto backend = imtg::MdbxStorageBackend::open(config);
    CHECK(backend && backend.value()->validate_schema(config.schema));
    CHECK(backend.value()->opening_geometry().size_upper == 64 * 1024 * 1024);
    CHECK(guardian::check_trial_store(*backend.value(), binding, false));
    binding.trial = guardian::Trial::Observe;
    CHECK(!guardian::check_trial_store(*backend.value(), binding, false));
    binding = options();
    binding.initial.scope.chat.value = -78;
    CHECK(!guardian::check_trial_store(*backend.value(), binding, false));
    binding = options();
    binding.initial.scope.bot.value = 92;
    CHECK(!guardian::check_trial_store(*backend.value(), binding, false));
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

std::string removal(std::int64_t until, const std::string& actor = bot)
{
    return R"({"update_id":13,"chat_member":{"chat":)" + chat
        + R"(,"date":1700000030,"from":)" + actor + R"(,"old_chat_member":{"status":"member","user":)"
        + human + R"(},"new_chat_member":{"status":"kicked","until_date":)"
        + std::to_string(until) + R"(,"user":)" + human + "}}}";
}

void conditional_unban()
{
    for (const auto actual : {start + 330, start + 3600, std::int64_t{0}}) {
        Scenario s;
        s.enable();
        s.http.joined = true;
        s.poll(service);
        const auto id = s.active().id;
        CHECK(s.app.maintain() && s.app.maintain() && s.app.maintain());
        s.clock.advance(std::chrono::seconds(30));
        CHECK(s.app.maintain() && s.http.banned);
        CHECK(s.http.count("banChatMember") == 1);
        CHECK(s.http.ban_until == start + 330);
        CHECK(s.app.maintain() && !s.http.count("unbanChatMember"));
        CHECK(!s.active().removal_verified);
        s.poll(removal(s.http.ban_until));
        CHECK(s.active().removal_verified);
        const bool changed = actual != s.http.ban_until;
        s.http.ban_until = actual;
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
            {group, data::ChatType::Channel}, {subject, false, "Ada"}, contact, start}}) == transport::UpdateDecision::Committed);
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
        const auto id = s.active().id;
        s.clock.advance(std::chrono::seconds(24));
        CHECK(s.app.maintain(false));
        CHECK(!s.app.repository().active(subject).value());
        CHECK(s.app.repository().challenge(id).value()->status == mod::ChallengeStatus::Undelivered);
        CHECK(!s.http.count("declineChatJoinRequest"));
        CHECK(s.app.maintain() && !s.http.count("declineChatJoinRequest"));
    }
    {
        Scenario s;
        CHECK(s.app.process(command(1, "/guardian_enable")) == transport::UpdateDecision::Committed);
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
        CHECK(s.app.process(update) == transport::UpdateDecision::Retry && s.app.retry_at() == start + 7);
        const auto calls = s.http.calls.size();
        CHECK(s.app.process(update) == transport::UpdateDecision::Retry && s.http.calls.size() == calls);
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

#ifdef IMTG_TEST_MDBX
mod::RecoveryEntry recovery_fixture(const std::string& path)
{
    CHECK(!std::filesystem::exists(path));
    imtg::MdbxStorageConfig config;
    config.path = path;
    config.schema = {1, {{"event_journal", 1}, {"outbox", 1}}};
    auto backend = imtg::MdbxStorageBackend::open(config);
    CHECK(backend && backend.value()->validate_schema(config.schema));
    mod::RecoveryEntry entry;
    {
        Scenario s(mod::Presets::Digits, backend.value().get());
        s.enable();
        s.poll(join);
        CHECK(s.app.maintain());
        s.http.fail_edit = true;
        CHECK(s.app.maintain());
        entry = s.app.repository().recovery().value().at(0);
        CHECK(entry.challenge.status == mod::ChallengeStatus::UnknownOutcome);
        CHECK(entry.operation == mod::Operation::Edit && entry.challenge.last_confirmed == mod::Operation::Send);
        CHECK(s.runtime.shutdown());
    }
    CHECK(backend.value()->close());
    return entry;
}

void operator_commands()
{
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto path = (std::filesystem::current_path() / ("ops-" + std::to_string(stamp))).string();
    const auto entry = recovery_fixture(path);
    const auto& r = entry.challenge;
    std::ostringstream out;
    const guardian::Lookup lookup = [&](std::string_view key) -> const char* {
        if (key == "GUARDIAN_OPERATOR_ID") return "70";
        if (key == "GUARDIAN_DATABASE") return path.c_str();
        if (key == "GUARDIAN_CHAT_ID") return "-77";
        throw std::runtime_error("unexpected configuration read in offline path");
    };
    const auto run = [&](const std::vector<std::string>& args) {
        out.str("");
        return guardian::offline({args.begin(), args.end()}, lookup, start + 40, out);
    };
    CHECK(!run({"list", "92", "-77"}));
    CHECK(!run({"list", "91", "-78"}));
    CHECK(run({"list", "91", "-77"}));
    CHECK(out.str().find("user=8 id=" + r.id) != std::string::npos);
    CHECK(out.str().find("operation=edit status=unknown last=send") != std::string::npos);
    CHECK(out.str().find("fixture") == std::string::npos);
    CHECK(!run({"journal", "91", "-77", "-1"}));
    CHECK(run({"journal", "91", "-77", "0"}));
    CHECK(out.str().find("operation=edit") != std::string::npos);
    CHECK(run({"journal", "91", "-77", "9999"}) && out.str().find("seq=") == std::string::npos);
    const std::vector<std::string> valid{"resolve", "91", "-77", "70", "451", "8", r.id,
        std::to_string(r.revision), std::to_string(entry.work_revision), std::to_string(entry.token.value),
        "edit", "obsolete"};
    for (std::size_t i = 0; i < valid.size(); ++i) {
        auto stale = valid;
        stale[i] = i == 3 ? "71" : i == 4 ? "0" : i == 10 ? "ban" : i == 11 ? "retry-all" : "99999";
        CHECK(!run(stale));
    }
    auto invalid = valid;
    invalid[11] = "restriction";
    CHECK(!run(invalid));
    invalid[11] = "removal";
    CHECK(!run(invalid));
    CHECK(run(valid) && !run(valid));
    CHECK(run({"list", "91", "-77"}) && out.str().find("user=8") == std::string::npos);
    CHECK(run({"journal", "91", "-77", "0"}));
    CHECK(out.str().find("actor=70 evidence=451 user=8 id=" + r.id) != std::string::npos);
}
#endif

void blocked_poll()
{
    const guardian::Lookup lookup = [](std::string_view key) {
        return key == "GUARDIAN_OPERATOR_ID" ? "70" : "-77";
    };
    CHECK(!guardian::skip_permit({"skip-blocked", "91", "-77", "10", "71", "42"}, lookup));
    CHECK(!guardian::skip_permit({"skip-blocked", "91", "-78", "10", "70", "42"}, lookup));
    CHECK(!guardian::skip_permit({"skip-blocked", "91", "-77", "10", "70", "0"}, lookup));
    const auto grant = guardian::skip_permit({"skip-blocked", "91", "-77", "10", "70", "42"}, lookup);
    CHECK(grant);
    for (const bool malformed : {true, false}) {
        Scenario s;
        s.http.batch = malformed ? R"({"update_id":10,"message":{}})" : R"({"update_id":10,"poll":{}})";
        auto report = s.poller.poll_once();
        CHECK(report.outcome == transport::PollOutcome::Blocked);
        CHECK(report.blocked && report.blocked->update_id == 10);
        auto wrong = grant;
        wrong->bot.value = 92;
        CHECK(!s.app.recover_poll(s.poller, report, wrong) && !wrong);
        wrong = grant;
        wrong->chat = {-99};
        CHECK(!s.app.recover_poll(s.poller, report, wrong) && !wrong);
        wrong = grant;
        wrong->update = 11;
        CHECK(!s.app.recover_poll(s.poller, report, wrong) && !wrong);
        CHECK(s.poller.poll_once().outcome == transport::PollOutcome::Blocked);
        CHECK(s.http.count("getUpdates") == 1);
        auto once = grant;
        CHECK(s.app.recover_poll(s.poller, report, once) && !once);
        s.poll(service);
        CHECK(s.http.bodies.back().find("offset=11") != std::string::npos);
    }
    Scenario s;
    s.http.too_large = true;
    const auto report = s.poller.poll_once();
    auto once = grant;
    CHECK(report.outcome == transport::PollOutcome::Blocked && !report.blocked->update_id);
    CHECK(!s.app.recover_poll(s.poller, report, once) && !once);
    CHECK(s.poller.poll_once().outcome == transport::PollOutcome::Blocked);
    CHECK(s.http.count("getUpdates") == 1);
}

void direct_ban_override()
{
    for (auto action : {mod::FailureAction::Ban, mod::FailureAction::Remove}) {
        for (const bool changed : {true, false}) {
            Scenario s;
            s.enable();
            auto rules = s.app.repository().policy().value().value();
            rules.bot_account_policy = mod::BotAccountPolicy::Reject;
            rules.failure_action = action;
            mod::VerificationRepository repo(s.backend, rules.scope);
            mod::ChallengeRenderer renderer(s.config.key);
            mod::NewcomerVerificationService service(repo, s.random, renderer);
            data::ChatMember admin;
            admin.user.id = {70};
            admin.status = data::MemberStatus::Creator;
            admin.is_member = true;
            admin.can_restrict_members = admin.can_invite_users = true;
            CHECK(service.configure(rules, {3, rules.scope, admin}, start));
            s.http.joined = true;
            s.http.bot_subject = true;
            data::Message members;
            members.chat = {group, data::ChatType::Supergroup};
            members.date = start;
            members.new_chat_members = {{subject, true, "Other"}};
            CHECK(s.app.process({10, members}) == transport::UpdateDecision::Committed);
            auto pending = s.active();
            CHECK(pending.status == mod::ChallengeStatus::SanctionPlanned && !pending.restricted);
            s.http.restricted = changed; // Another administrator acted after planning.
            s.http.restriction_until = start + 500;
            CHECK(s.app.maintain());
            CHECK(s.http.count("banChatMember") == (changed ? 0 : 1));
            if (changed) {
                CHECK(!s.http.banned && s.http.restricted);
                CHECK(s.app.repository().challenge(pending.id).value()->status == mod::ChallengeStatus::Overridden);
            }
        }
    }
}

void repeated_yield()
{
    using namespace std::chrono_literals;
    {
        Scenario s;
        s.enable();
        s.poll(join);
        const auto initial = s.http.count("sendMessage");
        s.http.latency["getChatMember"] = 1100ms;
        for (int i = 0; i < 7; ++i) {
            CHECK(s.app.maintain());
            CHECK(s.active().status == mod::ChallengeStatus::ChallengePlanned);
            CHECK(s.app.last_turn().http_starts == 2 && s.http.count("sendMessage") == initial);
            CHECK(s.app.maintain() && !s.app.last_turn().http_starts);
            s.clock.advance(1s);
        }
        s.http.latency["getChatMember"] = 700ms;
        CHECK(s.app.maintain() && s.http.count("sendMessage") == initial + 1);
    }
    for (const bool remove : {false, true}) {
        Scenario s;
        s.enable();
        s.http.joined = true;
        s.poll(service);
        CHECK(s.app.maintain() && s.http.restricted);
        if (remove) {
            CHECK(s.app.maintain() && s.app.maintain());
            s.clock.advance(30s);
            CHECK(s.app.maintain() && s.http.banned);
            s.poll(removal(s.http.ban_until));
        }
        CHECK(s.app.process(command(400, "/guardian_disable")) == transport::UpdateDecision::Committed);
        const auto action = remove ? "unbanChatMember" : "restrictChatMember";
        const auto initial = s.http.count(action);
        s.http.latency["getChatMember"] = 1900ms;
        CHECK(s.app.maintain());
        CHECK(s.http.count(action) == initial + 1 && s.app.last_turn().http_starts <= 5);
        CHECK(!s.app.repository().active(subject).value() && !s.http.restricted && !s.http.banned);
    }
}

void domain_barrier()
{
    Scenario s;
    CHECK(s.app.process(command(4100, "/guardian_status")) == transport::UpdateDecision::Committed);
    s.http.batch = join;
    const auto report = s.poller.poll_once();
    CHECK(report.outcome == transport::PollOutcome::Blocked);
    CHECK(report.blocked && report.blocked->update_id == 10 && !report.next_offset);
    CHECK(report.blocked->reason == transport::BlockedReason::Application);
    CHECK(s.poller.poll_once().outcome == transport::PollOutcome::Blocked && s.http.count("getUpdates") == 1);
    std::optional<guardian::SkipPermit> once = guardian::SkipPermit{{91}, group, {70}, 10, 43};
    CHECK(s.app.recover_poll(s.poller, report, once) && !once);
    CHECK(s.http.count("getUpdates") == 1); // No remote ACK on local authorization.
    s.http.batch.clear();
    CHECK(s.poller.poll_once().outcome == transport::PollOutcome::Completed);
    CHECK(s.http.bodies.back().find("offset=11&") == 0);
}

void slow_network()
{
    using namespace std::chrono_literals;
    {
        Scenario s;
        s.enable();
        s.http.latency["getChatMember"] = 2100ms;
        const auto calls = s.http.calls.size();
        s.poll(join);
        CHECK(s.http.calls.size() == calls + 2); // Poll and first lookup only.
        CHECK(s.app.repository().counters().value().at_capacity == 1);
        CHECK(!s.app.repository().active(subject).value());
        s.http.latency.clear();
        CHECK(s.app.process({10, data::ChatJoinRequest{
            {group, data::ChatType::Supergroup}, {subject, false, "Ada"}, contact, start}}) == transport::UpdateDecision::Committed);
        CHECK(s.http.calls.size() == calls + 2);
    }
    {
        Scenario s;
        s.enable();
        s.poll(join);
        s.http.latency["getChatMember"] = 1100ms;
        const auto sends = s.http.count("sendMessage");
        CHECK(s.app.maintain());
        CHECK(s.app.last_turn().http_starts == 2 && s.app.last_turn().elapsed >= 2200ms);
        CHECK(s.http.count("sendMessage") == sends);
        s.clock.advance(30s);
        CHECK(s.app.maintain(false) && s.app.last_turn().expired == 1);
        CHECK(!s.app.last_turn().http_starts && !s.app.repository().active(subject).value());
        CHECK(!s.http.count("declineChatJoinRequest"));
    }
    {
        Scenario s;
        s.enable();
        s.poll(join);
        const auto id = s.active().id;
        // Transport deliberately violates its nominal timeout; late evidence is still fenced.
        s.http.latency["sendMessage"] = 20s;
        s.http.latency["editMessageText"] = 11s;
        CHECK(s.app.maintain() && s.app.last_turn().http_starts == 3);
        CHECK(s.app.maintain() && s.app.last_turn().elapsed >= 11s);
        CHECK(!s.app.repository().active(subject).value());
        CHECK(s.app.repository().challenge(id).value()->status == mod::ChallengeStatus::Undelivered);
        CHECK(!s.http.count("declineChatJoinRequest"));
    }
    {
        Scenario s;
        s.enable();
        s.poll(join);
        CHECK(s.app.maintain() && s.app.maintain());
        const auto deadline = s.active().expires_at;
        s.http.latency["answerCallbackQuery"] = 1300ms;
        const auto count = s.http.calls.size();
        s.poll(s.choice(contact, 0));
        CHECK(s.http.calls.size() == count + 2 && s.http.calls.back() == "answerCallbackQuery");
        CHECK(s.app.last_answer_ms() >= 1300 && s.active().expires_at == deadline);
    }
    {
        Scenario s;
        s.enable();
        s.poll(join);
        const auto count = s.http.calls.size();
        s.http.stop_during_request = &s.app;
        CHECK(s.app.maintain());
        CHECK(s.http.calls.size() == count + 1 && s.http.calls.back() == "getChatMember");
        CHECK(!s.app.maintain() && s.active().status == mod::ChallengeStatus::ChallengePlanned);
    }
}

void new_generation()
{
    using namespace std::chrono_literals;
    for (const bool from_message : {false, true}) {
        Scenario s;
        s.enable();
        s.http.joined = true;
        s.poll(joined);
        const auto id = s.active().id;
        CHECK(s.app.maintain() && s.app.maintain() && s.app.maintain());
        auto stale = s.choice(group, 0);
        s.clock.advance(30s);
        CHECK(s.app.maintain(false) && s.active().status == mod::ChallengeStatus::SanctionPlanned);
        const auto departed = from_message
            ? R"({"update_id":12,"message":{"message_id":19,"chat":)" + chat
                + R"(,"date":1700000030,"left_chat_member":)" + human + "}}"
            : R"({"update_id":12,"chat_member":{"chat":)" + chat
                + R"(,"date":1700000030,"from":)" + owner + R"(,"old_chat_member":{"status":"member","user":)"
                + human + R"(},"new_chat_member":{"status":"left","user":)" + human + "}}}";
        s.poll(departed);
        CHECK(!s.app.repository().active(subject).value());
        s.http.restricted = false;
        auto rejoin = joined;
        rejoin.replace(rejoin.find(":10,"), 4, ":13,");
        rejoin.replace(rejoin.find("1700000000"), 10, "1700000030");
        s.poll(rejoin);
        CHECK(s.active().id != id && s.active().source_update_id == 13);
        s.poll(stale);
        CHECK(s.active().puzzle.progress == 0 && s.app.maintain());
        CHECK(!s.http.count("banChatMember"));
    }
    {
        Scenario s;
        s.enable();
        s.poll(join);
        const auto first = s.active().id;
        auto replacement = join;
        replacement.replace(replacement.find(":10,"), 4, ":11,");
        s.poll(replacement);
        CHECK(s.active().id != first);
        s.http.joined = true;
        auto accepted = joined;
        accepted.replace(accepted.find(":10,"), 4, ":12,");
        s.poll(accepted);
        auto second = service;
        second.replace(second.find(":11,"), 4, ":13,");
        s.poll(second);
        CHECK(!s.app.repository().active(subject).value() && s.app.maintain());
        CHECK(!s.http.count("restrictChatMember") && !s.http.count("approveChatJoinRequest"));
    }
}

void intake_saturation()
{
    Scenario s;
    s.enable();
    s.http.joined = true;
    data::Message members;
    members.chat = {group, data::ChatType::Supergroup};
    members.date = start;
    for (std::uint64_t id = 8; id < 108; ++id) {
        members.new_chat_members.push_back({{id == 91 ? 108 : id}, false, "member"});
    }
    const data::Update update{12, members};
    const auto calls = s.http.calls.size();
    CHECK(s.app.process(update) == transport::UpdateDecision::Committed);
    CHECK(s.http.calls.size() == calls + 2 && s.active().status == mod::ChallengeStatus::RestrictionPlanned);
    const auto counts = s.app.repository().counters().value();
    CHECK(counts.unprotected == 99 && counts.at_capacity == 99);
    s.http.rate_limit = true;
    CHECK(s.app.process(update) == transport::UpdateDecision::Committed && s.http.calls.size() == calls + 2);
    CHECK(s.http.rate_limit && s.app.repository().counters().value().unprotected == 99);
    members.new_chat_members = {s.identity};
    CHECK(s.app.process({13, members}) == transport::UpdateDecision::Committed && s.http.rate_limit && s.http.calls.size() == calls + 2);
    CHECK(!s.app.repository().active(s.identity.id).value());
}

void compensation()
{
    using namespace std::chrono_literals;
    for (const bool disabled : {false, true}) {
        Scenario s;
        s.enable();
        s.http.joined = true;
        s.poll(service);
        CHECK(s.app.maintain() && s.http.restricted);
        CHECK(s.app.process(command(12, disabled ? "/guardian_disable" : "/guardian_dry_run on")) == transport::UpdateDecision::Committed);
        s.http.restrict_right = false;
        CHECK(s.app.maintain() && s.http.restricted);
        CHECK(s.active().status == mod::ChallengeStatus::ReleasePlanned);
        s.clock.advance(1s);
        s.http.restrict_right = true;
        CHECK(s.app.maintain() && !s.http.restricted);
        CHECK(!s.app.repository().active(subject).value() && !s.app.repository().trust(subject).value());
    }
    for (int kind = 0; kind < 4; ++kind) {
        Scenario s;
        s.enable();
        s.http.joined = true;
        s.poll(service);
        CHECK(s.app.maintain() && s.app.maintain() && s.app.maintain());
        s.clock.advance(30s);
        if (!kind) s.http.lost = "banChatMember";
        CHECK(s.app.maintain());
        if (kind) {
            s.poll(removal(s.http.ban_until, kind == 3 ? owner : bot));
            if (kind == 1) s.http.reject = "unbanChatMember";
            if (kind == 2) s.http.lost = "unbanChatMember";
        }
        CHECK(s.app.maintain() && s.app.maintain());
        CHECK(s.app.repository().recovery().value().size() == 1);
        CHECK(s.active().status == (kind == 0 || kind == 2
            ? mod::ChallengeStatus::UnknownOutcome : mod::ChallengeStatus::ReviewRequired));
        CHECK(s.http.count("banChatMember") == 1);
        CHECK(s.http.count("unbanChatMember") == (kind == 1 || kind == 2 ? 1 : 0));
    }
}

void coordinator_budget()
{
    using namespace std::chrono_literals;
    for (bool slow : {true, false}) {
        Scenario s;
        s.enable();
        s.poll(join);
        CHECK(s.app.maintain());
        CHECK(s.app.process(command(12, "/guardian_revoke_trust 8")) == transport::UpdateDecision::Committed);
        CHECK(s.app.process({13, data::ChatJoinRequest{
            {group, data::ChatType::Supergroup}, {subject, false, "Ada"}, contact, start}}) == transport::UpdateDecision::Committed);
        mod::VerificationRepository repo(s.backend, s.app.repository().scope());
        mod::ChallengeRenderer renderer(s.config.key);
        mod::NewcomerVerificationService service(repo, s.random, renderer);
        for (std::int64_t n = 14; n <= 16; ++n) {
            data::CallbackQuery callback;
            callback.from.id = subject;
            callback.id = std::to_string(n);
            CHECK(!service.callback(n, callback, start).value().answer_id.empty());
        }
        if (slow) s.http.latency["getChatMember"] = 2100ms;
        CHECK(s.app.maintain());
        const auto turn = s.app.last_turn();
        CHECK(turn.examined == 1 && turn.http_starts == (slow ? 1U : 5U));
        if (slow) {
            CHECK(!s.http.count("deleteMessage") && !s.http.count("answerCallbackQuery"));
            CHECK(s.app.maintain());
            CHECK(s.app.last_turn().http_starts == 2);
        }
        CHECK(s.http.count("deleteMessage") == 1 && s.http.count("answerCallbackQuery") == 1);
        s.http.latency.clear();
        s.clock.advance(1s);
        CHECK(s.app.maintain() && s.app.maintain());
        CHECK(s.http.count("answerCallbackQuery") == 3 && s.http.count("deleteMessage") == 1);
        CHECK(s.app.last_turn().http_starts <= 5 && !s.http.invalid);
    }
}

void expiry_backlog()
{
    for (const unsigned count : {64U, 256U}) {
        Scenario s;
        s.enable();
        auto rules = s.app.repository().policy().value().value();
        mod::VerificationRepository repo(s.backend, rules.scope);
        mod::ChallengeRenderer renderer(s.config.key);
        mod::NewcomerVerificationService service(repo, s.random, renderer);
        data::ChatMember admin;
        admin.user.id = {70};
        admin.status = data::MemberStatus::Administrator;
        admin.can_restrict_members = admin.can_invite_users = true;
        rules.max_active_challenges = count;
        CHECK(service.configure(rules, {3, rules.scope, admin}, start));
        mod::Arrival request;
        request.source = mod::SourceKind::JoinRequest;
        request.contact = contact;
        request.chat = {group, data::ChatType::Supergroup};
        request.date = start;
        request.bot = admin;
        request.bot.user = s.identity;
        for (unsigned i = 0; i < count; ++i) {
            request.update_id = 4 + i;
            request.user.id = {1000U + i};
            request.subject.user = request.user;
            CHECK(service.arrive(request, start).value().disposition == mod::Disposition::Planned);
        }
        const auto calls = s.http.calls.size();
        s.clock.advance(std::chrono::seconds(31));
        CHECK(s.app.maintain(false));
        const auto turn = s.app.last_turn();
        CHECK(turn.examined == count && turn.expired == count && !turn.http_starts);
        CHECK(s.http.calls.size() == calls && s.app.maintain() && !s.app.last_turn().examined);
        CHECK(!s.http.count("declineChatJoinRequest"));
        std::cout << "backlog=" << count << " local_expiry_ms=" << turn.elapsed.count() << '\n';
    }
}

void replay_disabled()
{
    Scenario s;
    const data::Update update{10, data::ChatJoinRequest{
        {group, data::ChatType::Supergroup}, {subject, false, "Ada"}, contact, start}};
    CHECK(s.app.process(update) == transport::UpdateDecision::Committed);
    s.enable();
    CHECK(s.app.process(update) == transport::UpdateDecision::Committed);
    CHECK(!s.app.repository().active(subject).value());
}

void replay_denied()
{
    Scenario s;
    s.enable();
    const data::Update update{10, data::ChatJoinRequest{
        {group, data::ChatType::Supergroup}, {subject, false, "Ada"}, contact, start}};
    s.http.denied = true;
    CHECK(s.app.process(update) == transport::UpdateDecision::Committed);
    s.http.denied = false;
    CHECK(s.app.process(update) == transport::UpdateDecision::Committed);
    CHECK(!s.app.repository().active(subject).value());
}

void replay_command()
{
    Scenario s;
    auto update = command(99, "/guardian_enable");
    s.http.admin = false;
    CHECK(s.app.process(update) == transport::UpdateDecision::Committed);
    s.http.admin = true;
    CHECK(s.app.process(update) == transport::UpdateDecision::Committed);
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

int main(int argc, char** argv)
{
    if (argc == 2 && std::string_view(argv[1]) == "--backlog") {
        expiry_backlog();
        return 0;
    }
#ifdef IMTG_TEST_MDBX
    if (argc == 3 && std::string_view(argv[1]) == "--seed-operator") {
        recovery_fixture(argv[2]);
        return 0;
    }
#endif
    CHECK(argc == 1);
    int failures{};
    for (auto scenario : {direct_ban_override, repeated_yield, domain_barrier, replay_disabled, replay_denied, replay_command, no_keyboard_no_decline, late_keyboard}) {
        try {
            scenario();
        } catch (const std::exception& failure) {
            std::cerr << failure.what() << '\n';
            ++failures;
        }
    }
    if (failures) return failures;
#ifdef IMTG_TEST_MDBX
    operator_commands();
#endif
    blocked_poll();
    slow_network();
    new_generation();
    intake_saturation();
    compensation();
    coordinator_budget();
    configuration();
    preflight();
    trial_ceiling();
    commands();
    requests();
    fallback();
    conditional_unban();
    negative_controls();
#ifdef IMTG_TEST_MDBX
    resume_pending_keyboard();
#endif
}
