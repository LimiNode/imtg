#include <imtg/telegram_transport.hpp>

#include "test_support.hpp"

#include <atomic>
#include <chrono>
#include <future>
#include <string>
#include <utility>
#include <vector>

namespace {

using imtg::ActionRegistry;
using imtg::BotId;
using imtg::ChatId;
using imtg::ClockTime;
using imtg::ManualClock;
using imtg::PlainTokenCodec;
using imtg::ReferenceRuntime;
using imtg::RuntimeConfig;
using imtg::UserId;
using imtg::telegram_transport::CancellationToken;
using imtg::telegram_transport::HttpExchange;
using imtg::telegram_transport::HttpFailureKind;
using imtg::telegram_transport::HttpRequest;
using imtg::telegram_transport::HttpResponse;
using imtg::telegram_transport::IHttpTransport;
using imtg::telegram_transport::LongPoller;
using imtg::telegram_transport::PollOutcome;
using imtg::telegram_transport::TelegramBotApi;
using imtg::telegram_transport::TelegramBotApiConfig;
using imtg::telegram_transport::TelegramOutcome;
namespace data = imtg::telegram::data;

class Http final : public IHttpTransport {
public:
    std::string payload = "true";
    int status = 200;
    HttpRequest last;
    unsigned calls{};
    LongPoller* cancel_during_read = nullptr;

    HttpExchange execute(const HttpRequest& request, const CancellationToken& token) noexcept override
    {
        last = request;
        ++calls;
        if (cancel_during_read) {
            cancel_during_read->request_stop();
            if (token.is_cancelled()) {
                return {{}, HttpFailureKind::Cancelled, true};
            }
        }
        return {HttpResponse{status, {}, status == 200
            ? R"({"ok":true,"result":)" + payload + "}" : payload}, {}, true};
    }
};

const std::string actor = R"({"id":8,"first_name":"Ada","is_bot":false})";
const std::string group = R"({"id":-77,"type":"supergroup"})";
const std::string origin = R"({"chat":)" + group + R"(,"message_id":51,"date":10})";
const std::string join = R"("chat_join_request":{"chat":)" + group
    + R"(,"from":)" + actor + R"(,"date":10,"user_chat_id":4503599627370495})";
const std::string click = R"("callback_query":{"from":)" + actor
    + R"(,"id":"cb","chat_instance":"ci","data":"press","message":)" + origin + "}";
const std::string change = R"("chat_member":{"chat":)" + group + R"(,"from":)" + actor
    + R"(,"date":10,"old_chat_member":{"status":"left","user":)" + actor
    + R"(},"new_chat_member":{"status":"member","user":)" + actor + "}}";

std::string event(int id, const std::string& field)
{
    return R"({"update_id":)" + std::to_string(id) + "," + field + "}";
}

std::string another_chat()
{
    auto other = click;
    other.replace(other.find("-77"), 3, "-88");
    return other;
}

void methods()
{
    Http http;
    TelegramBotApi api("91:fixture", http);
    http.payload = R"({"id":91,"is_bot":true,"first_name":"Bot","username":"fixture"})";
    auto me = api.execute(data::GetMe{});
    CHECK(me.succeeded() && me.me->id.value == 91 && me.me->username == "fixture");
    CHECK(http.last.body.empty());
    http.payload = actor;
    CHECK(!api.execute(data::GetMe{}).succeeded());
    http.payload = R"({"id":92,"is_bot":true,"first_name":"Bot"})";
    CHECK(!api.execute(data::GetMe{}).succeeded());

    const ChatId chat{-77};
    const UserId user{8};
    http.payload = origin;
    data::InlineKeyboardMarkup buttons{{{{"1", std::string(64, 'x')}, {"2", "!+"}}}};
    CHECK(api.execute(data::SendMessage{chat, "test", buttons}).succeeded());
    CHECK(http.last.body.find("reply_markup=") != std::string::npos);
    CHECK(http.last.body.find("%21%2B") != std::string::npos);
    CHECK(api.execute(data::EditMessageText{chat, 51, "good", buttons}).succeeded());
    CHECK(api.execute(data::EditMessageReplyMarkup{chat, 51, buttons}).succeeded());
    CHECK(!api.execute(data::EditMessageReplyMarkup{chat, 52, buttons}).succeeded());
    buttons.inline_keyboard[0][0].callback_data += 'x';
    auto calls = http.calls;
    CHECK(!api.execute(data::SendMessage{chat, "test", buttons}).succeeded());
    CHECK(!api.execute(data::DeleteMessage{chat, 0}).succeeded());
    CHECK(!api.execute(data::BanChatMember{chat, {}}).succeeded());
    CHECK(!api.execute(data::RestrictChatMember{chat, user, {}, -1}).succeeded());
    CHECK(!api.execute(data::GetUpdates{0, 0, 1}).succeeded());
    CHECK(!api.execute(data::GetUpdates{-1, 16, 1}).succeeded());
    CHECK(!api.execute(data::GetUpdates{0, 101, 1}).succeeded());
    CHECK(!api.execute(data::GetUpdates{0, 10, 10}).succeeded());
    CHECK(http.calls == calls);

    http.payload = "true";
    CHECK(!api.execute(data::EditMessageReplyMarkup{chat, 51, {}}).succeeded());
    CHECK(api.execute(data::AnswerCallbackQuery{"cb", "not yours"}).succeeded());
    CHECK(http.last.body == "callback_query_id=cb&text=not%20yours");
    CHECK(api.execute(data::ApproveChatJoinRequest{chat, user}).succeeded());
    CHECK(http.last.url.find("/approveChatJoinRequest") != std::string::npos);
    CHECK(api.execute(data::DeclineChatJoinRequest{chat, user}).succeeded());
    CHECK(http.last.url.find("/declineChatJoinRequest") != std::string::npos);
    CHECK(http.last.body == "chat_id=-77&user_id=8");
    CHECK(api.execute(data::BanChatMember{chat, user}).succeeded());
    CHECK(api.execute(data::UnbanChatMember{chat, user}).succeeded());
    CHECK(http.last.body.find("only_if_banned=true") != std::string::npos);
    CHECK(api.execute(data::DeleteMessage{chat, 51}).succeeded());
    auto permissions = data::ChatPermissions::unrestricted();
    CHECK(api.execute(data::RestrictChatMember{chat, user, permissions, 0}).succeeded());
    CHECK(http.last.body.find("false") == std::string::npos);
    CHECK(http.last.body.find("use_independent_chat_permissions=true&until_date=0") != std::string::npos);
    CHECK(api.execute(data::RestrictChatMember{chat, user, {}, 500}).succeeded());
    CHECK(http.last.body.find("can_send_messages%22%3Afalse") != std::string::npos);

    http.payload = "false";
    CHECK(api.execute(data::DeclineChatJoinRequest{chat, user}).outcome == TelegramOutcome::UnknownOutcome);
    http.payload = R"({"status":"administrator","can_invite_users":true,)"
                   R"("can_restrict_members":false,"can_delete_messages":true,"user":)" + actor + "}";
    auto admin = api.execute(data::GetChatMember{chat, user});
    CHECK(admin.succeeded() && admin.member->can_invite_users && !admin.member->can_restrict_members);
    CHECK(!api.execute(data::GetChatMember{chat, UserId{9}}).succeeded());
    http.payload = R"({"status":"restricted","is_member":true,"until_date":900,"user":)" + actor
        + R"(,"can_send_messages":false,"can_send_audios":true,"can_send_documents":false,"can_send_photos":true,"can_send_videos":false,"can_send_video_notes":true,"can_send_voice_notes":false,"can_send_polls":true,"can_send_other_messages":false,"can_add_web_page_previews":true,"can_react_to_messages":false,"can_edit_tag":true,"can_change_info":false,"can_invite_users":true,"can_pin_messages":false,"can_manage_topics":true})";
    auto limited = api.execute(data::GetChatMember{chat, user});
    CHECK(limited.succeeded() && limited.member->until_date == 900);
    CHECK(limited.member->permissions.can_send_audios && !limited.member->permissions.can_send_messages);
    http.payload.erase(http.payload.rfind(','));
    http.payload += '}';
    CHECK(!api.execute(data::GetChatMember{chat, user}).succeeded());
}

void updates()
{
    Http http;
    TelegramBotApi api("91:fixture", http);
    const auto service = R"("message":{"date":42,"message_id":51,"chat":)" + group
        + R"(,"new_chat_members":[)" + actor + "]}";
    const auto game = R"("callback_query":{"from":)" + actor
        + R"(,"id":"g","chat_instance":"ci","game_short_name":"play","inline_message_id":"im"})";
    http.payload = "[" + event(1, join) + "," + event(2, change) + "," + event(3, click)
        + "," + event(4, service) + "," + event(5, game) + "," + event(6, R"("edited_message":{})") + "]";
    auto reply = api.execute(data::GetUpdates{});
    CHECK(reply.succeeded() && reply.updates.size() == 6);
    CHECK(http.last.body == "offset=0&limit=16&timeout=5&allowed_updates="
          "%5B%22chat_join_request%22%2C%22chat_member%22%2C%22callback_query%22%2C%22message%22%5D");
    CHECK(std::get<data::ChatJoinRequest>(reply.updates[0].payload).user_chat_id.value == 4503599627370495LL);
    CHECK(!std::get<data::ChatMemberUpdated>(reply.updates[1].payload).old_chat_member.is_member);
    CHECK(std::get<data::CallbackQuery>(reply.updates[2].payload).message->message_id == 51);
    CHECK(std::get<data::Message>(reply.updates[3].payload).new_chat_members.front().id.value == 8);
    CHECK(std::get<data::CallbackQuery>(reply.updates[4].payload).inline_message_id == "im");
    CHECK(std::holds_alternative<data::UnsupportedUpdate>(reply.updates[5].payload));
    CHECK(!api.execute(data::GetUpdates{0, 5, 1}).succeeded());
    CHECK(!api.execute(data::GetUpdates{2, 10, 1}).succeeded());
    http.payload = "[" + event(3, join) + "," + event(3, click) + "]";
    reply = api.execute(data::GetUpdates{});
    CHECK(!reply.succeeded() && reply.updates.empty());
    http.payload = "[" + event(1, join + "," + click) + "]";
    CHECK(!api.execute(data::GetUpdates{}).succeeded());
    http.payload = "[" + event(1, click.substr(0, click.size() - 1) + R"(,"inline_message_id":"x"})") + "]";
    CHECK(!api.execute(data::GetUpdates{}).succeeded());
    http.payload = "[" + event(1, join.substr(0, join.size() - 1) + R"(,"query_id":"x"})") + "]";
    reply = api.execute(data::GetUpdates{});
    CHECK(reply.succeeded() && std::holds_alternative<data::UnsupportedUpdate>(reply.updates.front().payload));
    http.payload = R"([{"update_id":18446744073709551615,"message":{}}])";
    CHECK(!api.execute(data::GetUpdates{}).succeeded());
    TelegramBotApiConfig config;
    config.max_response_bytes = 16;
    TelegramBotApi tiny("91:fixture", http, config);
    CHECK(tiny.execute(data::GetUpdates{}).transport_failure == HttpFailureKind::ResponseTooLarge);
}

void polling(ActionRegistry& actions)
{
    Http http;
    TelegramBotApi api("91:fixture", http);
    ReferenceRuntime runtime(actions, {}, {}, {});
    const BotId bot{91};
    const auto handler = [](const data::Update&) { return true; };
    LongPoller poller(bot, api, runtime, handler);
    http.payload = "[" + event(5, join) + "," + event(7, R"("unknown":{})") + "]";
    auto result = poller.poll_once();
    CHECK(result.outcome == PollOutcome::Completed && result.next_offset == 8);
    CHECK(result.handled == 1 && result.unsupported == 1);
    http.payload = "[]";
    CHECK(poller.poll_once().next_offset == 0);
    CHECK(http.last.body.find("offset=8&") == 0);

    http.payload = "[" + event(5, join) + "," + event(6, change) + "," + event(7, click)
        + "," + event(8, another_chat()) + "]";
    std::atomic<int> invokes{0};
    LongPoller gap(bot, api, runtime, [&invokes](const data::Update& item) {
        ++invokes;
        if (item.update_id == 6) {
            throw std::runtime_error("handler failed");
        }
        return true;
    });
    result = gap.poll_once();
    CHECK(result.outcome == PollOutcome::Retry && result.next_offset == 6);
    CHECK(result.handled == 2 && invokes == 3);

    http.status = 429;
    http.payload = R"({"ok":false,"error_code":429,"description":"busy","parameters":{"retry_after":33}})";
    result = poller.poll_once();
    CHECK(result.transport == TelegramOutcome::RateLimited && result.retry_in == std::chrono::seconds(33));
    const auto attempts = http.calls;
    CHECK(poller.poll_once().outcome == PollOutcome::Backoff && attempts == http.calls);
    poller.request_stop();
    CHECK(poller.poll_once().outcome == PollOutcome::Stopped && attempts == http.calls);
    http.status = 409;
    http.payload = R"({"ok":false,"error_code":409,"description":"webhook active"})";
    LongPoller conflict(bot, api, runtime, handler);
    CHECK(conflict.poll_once().outcome == PollOutcome::Rejected);
    LongPoller cancel(bot, api, runtime, handler);
    http.cancel_during_read = &cancel;
    result = cancel.poll_once();
    CHECK(result.outcome == PollOutcome::Stopped && result.next_offset == 0);
    CHECK(result.transport == TelegramOutcome::UnknownOutcome);
    CHECK(runtime.shutdown());
}

void overload(ActionRegistry& actions)
{
    Http http;
    TelegramBotApi api("91:fixture", http);
    RuntimeConfig config;
    config.fail_queue_insertion_on_submit = 0;
    ReferenceRuntime runtime(actions, {}, {}, {}, config);
    LongPoller poller(BotId{91}, api, runtime, [](const data::Update&) { return true; });
    http.payload = "[" + event(5, join) + "," + event(6, click)
        + "," + event(7, another_chat()) + "]";
    auto report = poller.poll_once();
    CHECK(report.outcome == PollOutcome::Overloaded && report.overloaded == 2);
    CHECK(report.handled == 1 && report.next_offset == 0);
    CHECK(runtime.shutdown());
    LongPoller closed(BotId{91}, api, runtime, [](const data::Update&) { return true; });
    CHECK(closed.poll_once().outcome == PollOutcome::Stopped);

    // The second chat releases the first only after its second task was admitted.
    config.fail_queue_insertion_on_submit = static_cast<std::size_t>(-1);
    config.fail_ready_requeue = true;
    config.worker_count = 2;
    ReferenceRuntime failing(actions, {}, {}, {}, config);
    std::promise<void> release;
    auto ready = release.get_future();
    LongPoller discard(BotId{91}, api, failing, [&release, &ready](const data::Update& item) {
        if (item.update_id == 5) {
            return ready.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
        }
        if (item.update_id == 7) {
            release.set_value();
        }
        return true;
    });
    report = discard.poll_once();
    CHECK(report.outcome == PollOutcome::Stopped && report.next_offset == 6);
    CHECK(report.handled == 2 && !failing.shutdown() && failing.discarded_task_count() == 1);
}

} // namespace

int main()
{
    ManualClock clock(ClockTime{});
    PlainTokenCodec codec;
    ActionRegistry actions(codec, clock);
    methods();
    updates();
    polling(actions);
    overload(actions);
}
