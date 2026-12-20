#ifndef IMTG_TELEGRAM_DATA_TYPES_HPP
#define IMTG_TELEGRAM_DATA_TYPES_HPP

/// \file imtg/telegram/data/Types.hpp
/// \brief Owned projections of Telegram protocol objects used by headless handlers.

#include <imtg/core/identifiers.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace imtg::telegram::data {

/// \brief Numeric account identity and display metadata; names are not authorization.
struct User {
    UserId id; ///< Positive Telegram user identity.
    bool is_bot{}; ///< True for bot accounts.
    std::string first_name; ///< Display label.
    std::string username; ///< Optional public username, empty if absent.
};

/// \brief Chat categories with distinct moderation capabilities.
enum class ChatType { Private, Group, Supergroup, Channel };

/// \brief Chat identity without implicit permission assumptions.
struct Chat {
    ChatId id; ///< Numeric chat identifier.
    ChatType type{}; ///< Protocol chat type.
};

/// \brief Independent permissions; all true lifts user-specific restrictions.
struct ChatPermissions {
    bool can_send_messages{}; ///< Whether the member may send messages.
    bool can_send_audios{}; ///< Whether the member may send audios.
    bool can_send_documents{}; ///< Whether the member may send documents.
    bool can_send_photos{}; ///< Whether the member may send photos.
    bool can_send_videos{}; ///< Whether the member may send videos.
    bool can_send_video_notes{}; ///< Whether the member may send video notes.
    bool can_send_voice_notes{}; ///< Whether the member may send voice notes.
    bool can_send_polls{}; ///< Whether the member may send polls.
    bool can_send_other_messages{}; ///< Whether the member may send other messages.
    bool can_add_web_page_previews{}; ///< Whether the member may add web page previews.
    bool can_react_to_messages{}; ///< Whether the member may react to messages.
    bool can_edit_tag{}; ///< Whether the member may edit tag.
    bool can_change_info{}; ///< Whether the member may change info.
    bool can_invite_users{}; ///< Whether the member may invite users.
    bool can_pin_messages{}; ///< Whether the member may pin messages.
    bool can_manage_topics{}; ///< Whether the member may manage topics.

    /// \brief Builds the Telegram instruction to remove an individual restriction.
    /// \return All supported permission flags enabled, not a bypass of chat defaults.
    [[nodiscard]] static constexpr ChatPermissions unrestricted() noexcept
    {
        return {true, true, true, true, true, true, true, true,
                true, true, true, true, true, true, true, true};
    }
};

/// \brief Membership state, distinguishing a former member from a restricted participant.
enum class MemberStatus { Creator, Administrator, Member, Restricted, Left, Kicked };

/// \brief Member snapshot; restrictions are populated only for Restricted.
struct ChatMember {
    User user; ///< Membership subject, not the actor.
    MemberStatus status = MemberStatus::Left; ///< Current role.
    bool is_member{}; ///< Actual presence, including the restricted variant.
    bool can_invite_users{}; ///< Administrator may process join requests.
    bool can_restrict_members{}; ///< Administrator may restrict and ban.
    bool can_delete_messages{}; ///< Administrator may remove messages.
    ChatPermissions permissions; ///< Exact restricted-member permission set.
    std::int64_t until_date{}; ///< Unix restriction/ban end; zero means indefinite.

    /// \brief Checks administrator or owner status without granting a particular right.
    /// \return Whether this member has a privileged role.
    [[nodiscard]] bool is_admin() const noexcept
    {
        return status == MemberStatus::Creator || status == MemberStatus::Administrator;
    }
};

/// \brief One membership transition with a separately identified actor.
struct ChatMemberUpdated {
    Chat chat; ///< Affected group.
    User from; ///< Performer of the change.
    std::int64_t date{}; ///< Server Unix seconds.
    ChatMember old_chat_member; ///< Previous state.
    ChatMember new_chat_member; ///< New state for the same subject.
};

/// \brief Ordinary pending request, excluding time-critical join queries.
struct ChatJoinRequest {
    Chat chat; ///< Requested group.
    User from; ///< Applicant.
    ChatId user_chat_id; ///< Temporary private contact, not the applicant identity.
    std::int64_t date{}; ///< Server Unix seconds starting the contact window.
};

/// \brief Supported text or new-members message, also used for callback origins.
struct Message {
    Chat chat; ///< Message namespace.
    std::int64_t message_id{}; ///< Positive number within the chat.
    std::int64_t date{}; ///< Server Unix seconds; zero denotes inaccessible callback origin.
    std::optional<User> from; ///< Absent for anonymous/chat senders.
    std::string text; ///< Plain text if present.
    std::vector<User> new_chat_members; ///< Newly joined subjects, not the inviter.
};

/// \brief Protocol callback including non-actionable variants that still need an answer.
struct CallbackQuery {
    std::string id; ///< Query to answer promptly.
    User from; ///< Numeric clicking account.
    std::string chat_instance; ///< Telegram game context; not a chat identifier.
    std::optional<Message> message; ///< Chat origin when not inline.
    std::string inline_message_id; ///< Alternative inline origin.
    std::string data; ///< Untrusted button bytes, empty for games.
    std::string game_short_name; ///< Alternative game action.
};

/// \brief A well-framed update outside the subscribed protocol projection.
struct UnsupportedUpdate {};

/// \brief One owned Bot API update, distinct from a normalized M3a router event.
struct Update {
    std::int64_t update_id{}; ///< Positive polling identity.
    std::variant<UnsupportedUpdate, ChatJoinRequest, ChatMemberUpdated,
                 Message, CallbackQuery> payload; ///< Exactly one supported shape or explicit skip.
};

/// \brief One callback button, never a URL, payment, game or Web App.
struct InlineKeyboardButton {
    std::string text; ///< Visible UTF-8 label.
    std::string callback_data; ///< Opaque payload, 1–64 bytes.
};

/// \brief Ordered callback rows; empty markup removes buttons on an edit.
struct InlineKeyboardMarkup {
    std::vector<std::vector<InlineKeyboardButton>> inline_keyboard; ///< Visual rows in render order.
};

} // namespace imtg::telegram::data

#endif
