#ifndef IMTG_TELEGRAM_DATA_REQUESTS_HPP
#define IMTG_TELEGRAM_DATA_REQUESTS_HPP

/// \file imtg/telegram/data/requests.hpp
/// \brief Typed requests for the bounded, numeric-chat Bot API profile.

#include "types.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <variant>

namespace imtg::telegram::data {

/// \brief Retrieves the authenticated bot identity.
struct GetMe {};

/// \brief Checks the numeric chat identity and type before application startup.
struct GetChat {
    ChatId chat_id; ///< Expected destination; a different returned ID is not a match.
};

/// \brief Reads webhook presence without exposing the URL or changing pending updates.
struct GetWebhookInfo {};

/// \brief Explicit subscriptions with decoders, defaulting to the Guardian profile.
struct UpdateSubscriptions {
    bool chat_join_request = true; ///< Ordinary pending join requests.
    bool chat_member = true; ///< Membership changes, including departures.
    bool callback_query = true; ///< Button events.
    bool message = true; ///< Messages including service reports.
};

/// \brief Polls a nonempty selection of supported update classes on every call.
struct GetUpdates {
    std::int64_t offset{}; ///< First unconfirmed update, zero starts at the oldest.
    unsigned limit = 16; ///< Maximum updates, 1–100.
    unsigned timeout = 5; ///< Long-poll time in seconds, below the HTTP timeout.
    UpdateSubscriptions allowed_updates{}; ///< Sent explicitly, never inherited from Telegram.
};

/// \brief Sends plain text and optionally a callback keyboard.
struct SendMessage {
    ChatId chat_id; ///< Numeric destination.
    std::string text; ///< Plain UTF-8 prompt.
    std::optional<InlineKeyboardMarkup> reply_markup; ///< Optional keyboard.
};

/// \brief Replaces a known non-inline prompt.
struct EditMessageText {
    ChatId chat_id; ///< Message namespace.
    std::int64_t message_id{}; ///< Confirmed message number.
    std::string text; ///< Replacement text.
    std::optional<InlineKeyboardMarkup> reply_markup; ///< Optional replacement keyboard.
};

/// \brief Replaces or clears buttons on a confirmed message.
struct EditMessageReplyMarkup {
    ChatId chat_id; ///< Message namespace.
    std::int64_t message_id{}; ///< Confirmed message number.
    InlineKeyboardMarkup reply_markup; ///< New keyboard, empty to remove.
};

/// \brief Stops a callback progress indicator, optionally notifying the sender.
struct AnswerCallbackQuery {
    std::string callback_query_id; ///< Received query identifier.
    std::string text; ///< Optional short notification.
};

/// \brief Reads a particular subject's membership.
struct GetChatMember {
    ChatId chat_id; ///< Moderated chat.
    UserId user_id; ///< Numeric subject.
};

/// \brief Accepts a pending ordinary join request.
struct ApproveChatJoinRequest {
    ChatId chat_id; ///< Moderated chat.
    UserId user_id; ///< Numeric subject.
};

/// \brief Declines a pending ordinary join request.
struct DeclineChatJoinRequest {
    ChatId chat_id; ///< Moderated chat.
    UserId user_id; ///< Numeric subject.
};

/// \brief Bans a member; the caller must check Telegram's finite-window rules before dispatch.
struct BanChatMember {
    ChatId chat_id; ///< Moderated chat.
    UserId user_id; ///< Numeric subject.
    std::int64_t until_date{}; ///< Unix seconds for supergroups/channels, zero for permanent.
};

/// \brief Unbans only if banned, avoiding removal of a current participant.
struct UnbanChatMember {
    ChatId chat_id; ///< Moderated chat.
    UserId user_id; ///< Numeric subject.
};

/// \brief Sets independent restrictions or restores a previous snapshot.
struct RestrictChatMember {
    ChatId chat_id; ///< Supergroup.
    UserId user_id; ///< Numeric subject.
    ChatPermissions permissions; ///< Explicit independent permissions.
    std::int64_t until_date{}; ///< Absolute Unix seconds; zero is indefinite.
};

/// \brief Deletes one message in its original chat.
struct DeleteMessage {
    ChatId chat_id; ///< Message namespace.
    std::int64_t message_id{}; ///< Positive message number.
};

/// \brief Closed set of supported requests; arbitrary methods cannot be injected.
using Request = std::variant<GetMe, GetUpdates, SendMessage, EditMessageText,
    EditMessageReplyMarkup, AnswerCallbackQuery, GetChatMember, ApproveChatJoinRequest,
    DeclineChatJoinRequest, RestrictChatMember, BanChatMember, UnbanChatMember, DeleteMessage,
    GetChat, GetWebhookInfo>;

} // namespace imtg::telegram::data

#endif
