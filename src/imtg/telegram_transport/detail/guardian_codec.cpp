#include <imtg/telegram_transport.hpp>

#include "guardian_codec.hpp"

#include <nlohmann/json.hpp>

#include <limits>
#include <type_traits>

namespace imtg::telegram_transport::detail {
namespace {

namespace data = telegram::data;
using Json = nlohmann::json;
constexpr std::int64_t max_id = (std::int64_t{1} << 52) - 1;
constexpr auto max_integer = (std::numeric_limits<std::int64_t>::max)();

struct InvalidField {};

void require(bool condition)
{
    if (!condition) {
        throw InvalidField{};
    }
}

std::int64_t number(const Json& object, const char* key,
                    std::int64_t minimum = 1, std::int64_t maximum = max_integer)
{
    const auto& value = object.at(key);
    require(value.is_number_integer() && (!value.is_number_unsigned()
        || value.get<std::uint64_t>() <= static_cast<std::uint64_t>(maximum)));
    const auto result = value.get<std::int64_t>();
    require(result >= minimum && result <= maximum);
    return result;
}

const std::string& field(const Json& object, const char* key, std::size_t limit = 256)
{
    const auto& value = object.at(key).get_ref<const std::string&>();
    require(!value.empty() && value.size() <= limit);
    return value;
}

data::User user(const Json& value)
{
    return {UserId{static_cast<std::uint64_t>(number(value, "id", 1, max_id))},
            value.at("is_bot").get<bool>(), field(value, "first_name", 1024),
            value.contains("username") ? field(value, "username") : std::string{}};
}

data::Chat chat(const Json& value)
{
    data::Chat result{ChatId{number(value, "id", -max_id, max_id)}};
    require(result.id.value != 0);
    const auto& type = field(value, "type");
    if (type == "private") result.type = data::ChatType::Private;
    else if (type == "group") result.type = data::ChatType::Group;
    else if (type == "supergroup") result.type = data::ChatType::Supergroup;
    else if (type == "channel") result.type = data::ChatType::Channel;
    else throw InvalidField{};
    return result;
}

data::ChatMember member(const Json& value)
{
    data::ChatMember result;
    result.user = user(value.at("user"));
    const auto& status = field(value, "status");
    result.is_member = true;
    if (status == "creator") {
        result.status = data::MemberStatus::Creator;
        result.can_invite_users = result.can_restrict_members = result.can_delete_messages = true;
    } else if (status == "administrator") {
        result.status = data::MemberStatus::Administrator;
        result.can_invite_users = value.at("can_invite_users").get<bool>();
        result.can_restrict_members = value.at("can_restrict_members").get<bool>();
        result.can_delete_messages = value.at("can_delete_messages").get<bool>();
    } else if (status == "member") {
        result.status = data::MemberStatus::Member;
    } else if (status == "restricted") {
        result.status = data::MemberStatus::Restricted;
        result.is_member = value.at("is_member").get<bool>();
        for (const auto& permission : data::chat_permission_fields) {
            result.permissions.*permission.flag = value.at(permission.field).get<bool>();
        }
        result.until_date = number(value, "until_date", 0);
    } else if (status == "left" || status == "kicked") {
        result.is_member = false;
        if (status == "kicked") {
            result.status = data::MemberStatus::Kicked;
            result.until_date = number(value, "until_date", 0);
        }
    } else {
        throw InvalidField{};
    }
    return result;
}

data::Message message(const Json& value, bool origin)
{
    data::Message result;
    result.chat = chat(value.at("chat"));
    result.message_id = number(value, "message_id");
    result.date = number(value, "date", origin ? 0 : 1);
    if (result.date > 0 && value.contains("from") && !value.contains("sender_chat")) {
        result.from = user(value.at("from"));
    }
    if (origin) {
        return result;
    }
    if (value.contains("text")) {
        result.text = field(value, "text", 16384);
    }
    if (value.contains("new_chat_members")) {
        require(!value.contains("left_chat_member"));
        const auto& users = value.at("new_chat_members");
        require(users.is_array() && !users.empty() && users.size() <= 100);
        for (const auto& entry : users) {
            result.new_chat_members.push_back(user(entry));
        }
    }
    if (value.contains("left_chat_member")) {
        result.left_chat_member = user(value.at("left_chat_member"));
    }
    return result;
}

data::CallbackQuery callback(const Json& value)
{
    data::CallbackQuery result;
    result.id = field(value, "id");
    result.from = user(value.at("from"));
    result.chat_instance = field(value, "chat_instance");
    require(value.contains("message") != value.contains("inline_message_id"));
    if (value.contains("message")) {
        result.message = message(value.at("message"), true);
    } else {
        result.inline_message_id = field(value, "inline_message_id", 1024);
    }
    require(value.contains("data") != value.contains("game_short_name"));
    if (value.contains("data")) {
        result.data = field(value, "data", 64);
    } else {
        result.game_short_name = field(value, "game_short_name");
    }
    return result;
}

data::Update update(const Json& value)
{
    data::Update result;
    result.update_id = number(value, "update_id", 1, max_integer - 1);
    require(value.size() == 2);
    if (value.contains("chat_join_request")) {
        const auto& join = value.at("chat_join_request");
        data::ChatJoinRequest request{
            chat(join.at("chat")), user(join.at("from")),
            ChatId{number(join, "user_chat_id", 1, max_id)}, number(join, "date")};
        if (join.contains("query_id")) (void)field(join, "query_id");
        else result.payload = std::move(request);
    } else if (value.contains("chat_member")) {
        const auto& change = value.at("chat_member");
        data::ChatMemberUpdated event{
            chat(change.at("chat")), user(change.at("from")), number(change, "date"),
            member(change.at("old_chat_member")), member(change.at("new_chat_member"))};
        require(event.old_chat_member.user.id == event.new_chat_member.user.id);
        result.payload = std::move(event);
    } else if (value.contains("message")) {
        auto event = message(value.at("message"), false);
        result.payload = std::move(event);
    } else if (value.contains("callback_query")) {
        result.payload = callback(value.at("callback_query"));
    } else {
        for (auto item = value.begin(); item != value.end(); ++item) {
            if (item.key() != "update_id") require(item->is_object());
        }
    }
    return result;
}

std::string markup(const data::InlineKeyboardMarkup& keyboard)
{
    require(keyboard.inline_keyboard.size() <= 8);
    auto rows = Json::array();
    for (const auto& row : keyboard.inline_keyboard) {
        require(!row.empty() && row.size() <= 8);
        auto buttons = Json::array();
        for (const auto& button : row) {
            require(!button.text.empty() && button.text.size() <= 128
                    && !button.callback_data.empty() && button.callback_data.size() <= 64);
            buttons.push_back({{"text", button.text}, {"callback_data", button.callback_data}});
        }
        rows.push_back(std::move(buttons));
    }
    return Json{{"inline_keyboard", std::move(rows)}}.dump();
}

} // namespace

void decode_read(const telegram::data::Request& request, const Json& payload,
                 std::string_view bot_prefix, TelegramResult& result)
{
    if (const auto* poll = std::get_if<data::GetUpdates>(&request)) {
        require(payload.is_array() && payload.size() <= poll->limit);
        auto minimum = poll->offset;
        for (const auto& entry : payload) {
            const auto id = number(entry, "update_id", 1, max_integer - 1);
            require(id >= minimum);
            minimum = id + 1;
        }
        result.updates.reserve(payload.size());
        for (const auto& entry : payload) {
            try {
                result.updates.push_back(update(entry));
            } catch (const InvalidField&) {
                result.malformed_update_id = number(entry, "update_id");
                break;
            } catch (const Json::exception&) {
                result.malformed_update_id = number(entry, "update_id");
                break;
            }
        }
    } else if (const auto* expected = std::get_if<data::GetChat>(&request)) {
        auto found = chat(payload);
        require(found.id == expected->chat_id);
        result.chat = found;
    } else if (std::holds_alternative<data::GetWebhookInfo>(request)) {
        const auto& url = payload.at("url").get_ref<const std::string&>();
        require(payload.at("has_custom_certificate").is_boolean());
        number(payload, "pending_update_count", 0);
        result.webhook_active = !url.empty();
    } else if (const auto* lookup = std::get_if<data::GetChatMember>(&request)) {
        auto found = member(payload);
        require(found.user.id == lookup->user_id);
        result.member = std::move(found);
    } else {
        auto bot = user(payload);
        require(bot.is_bot && std::to_string(bot.id.value) == bot_prefix);
        result.me = std::move(bot);
    }
}

EncodedRequest encode(const data::Request& request, const TelegramBotApiConfig& config)
{
    EncodedRequest result;
    auto& fields = result.fields;
    std::visit([&result, &fields, &config](const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, data::GetMe>) {
            result.method = "getMe";
        } else if constexpr (std::is_same_v<T, data::GetWebhookInfo>) {
            result.method = "getWebhookInfo";
        } else if constexpr (std::is_same_v<T, data::GetUpdates>) {
            require(value.offset >= 0 && value.limit >= 1 && value.limit <= 100
                    && value.timeout > 0 && value.timeout <= 60
                    && std::chrono::seconds(value.timeout) < config.timeout);
            result.method = "getUpdates";
            Json topics = Json::array();
            if (value.allowed_updates.chat_join_request) topics.push_back("chat_join_request");
            if (value.allowed_updates.chat_member) topics.push_back("chat_member");
            if (value.allowed_updates.callback_query) topics.push_back("callback_query");
            if (value.allowed_updates.message) topics.push_back("message");
            require(!topics.empty());
            fields = {{"offset", std::to_string(value.offset)},
                      {"limit", std::to_string(value.limit)},
                      {"timeout", std::to_string(value.timeout)},
                      {"allowed_updates", topics.dump()}};
        } else if constexpr (std::is_same_v<T, data::AnswerCallbackQuery>) {
            result.method = "answerCallbackQuery";
            require(!value.callback_query_id.empty()
                    && value.callback_query_id.size() <= config.max_callback_id_bytes
                    && value.text.size() <= 200);
            fields.emplace_back("callback_query_id", value.callback_query_id);
            if (!value.text.empty()) {
                fields.emplace_back("text", value.text);
            }
        } else {
            const auto id = value.chat_id.value;
            require(id != 0 && id >= -max_id && id <= max_id);
            result.chat = value.chat_id;
            fields.emplace_back("chat_id", std::to_string(id));
            if constexpr (std::is_same_v<T, data::EditMessageText>
                       || std::is_same_v<T, data::EditMessageReplyMarkup>
                       || std::is_same_v<T, data::DeleteMessage>) {
                require(value.message_id > 0);
                result.message = value.message_id;
                fields.emplace_back("message_id", std::to_string(value.message_id));
            }
            if constexpr (std::is_same_v<T, data::SendMessage>
                       || std::is_same_v<T, data::EditMessageText>) {
                result.method = std::is_same_v<T, data::SendMessage> ? "sendMessage" : "editMessageText";
                require(!value.text.empty() && value.text.size() <= config.max_text_bytes);
                fields.emplace_back("text", value.text);
                if (value.reply_markup) {
                    fields.emplace_back("reply_markup", markup(*value.reply_markup));
                }
            } else if constexpr (std::is_same_v<T, data::EditMessageReplyMarkup>) {
                result.method = "editMessageReplyMarkup";
                fields.emplace_back("reply_markup", markup(value.reply_markup));
            } else if constexpr (std::is_same_v<T, data::DeleteMessage>) {
                result.method = "deleteMessage";
            } else if constexpr (std::is_same_v<T, data::GetChat>) {
                result.method = "getChat";
            } else {
                require(value.user_id.value > 0 && value.user_id.value <= max_id);
                fields.emplace_back("user_id", std::to_string(value.user_id.value));
                if constexpr (std::is_same_v<T, data::GetChatMember>) {
                    result.method = "getChatMember";
                } else if constexpr (std::is_same_v<T, data::ApproveChatJoinRequest>) {
                    result.method = "approveChatJoinRequest";
                } else if constexpr (std::is_same_v<T, data::DeclineChatJoinRequest>) {
                    result.method = "declineChatJoinRequest";
                } else if constexpr (std::is_same_v<T, data::BanChatMember>) {
                    result.method = "banChatMember";
                    require(value.until_date >= 0);
                    fields.emplace_back("until_date", std::to_string(value.until_date));
                } else if constexpr (std::is_same_v<T, data::UnbanChatMember>) {
                    result.method = "unbanChatMember";
                    fields.emplace_back("only_if_banned", "true");
                } else {
                    require(value.until_date >= 0);
                    result.method = "restrictChatMember";
                    Json flags = Json::object();
                    for (const auto& permission : data::chat_permission_fields) {
                        flags[permission.field] = value.permissions.*permission.flag;
                    }
                    fields.emplace_back("permissions", flags.dump());
                    fields.emplace_back("use_independent_chat_permissions", "true");
                    fields.emplace_back("until_date", std::to_string(value.until_date));
                }
            }
        }
    }, request);
    return result;
}

} // namespace imtg::telegram_transport::detail
