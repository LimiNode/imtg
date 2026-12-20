#include "Application.hpp"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <variant>

namespace guardian {
namespace {

bool equal_ascii(std::string_view left, std::string_view right)
{
    const auto lower = [](char value) {
        return value >= 'A' && value <= 'Z' ? value + 'a' - 'A' : value;
    };
    return left.size() == right.size() && std::equal(left.begin(), left.end(), right.begin(),
        [lower](char a, char b) { return lower(a) == lower(b); });
}

bool same_permissions(const data::ChatPermissions& a, const data::ChatPermissions& b)
{
    return a.can_send_messages == b.can_send_messages
        && a.can_send_audios == b.can_send_audios
        && a.can_send_documents == b.can_send_documents
        && a.can_send_photos == b.can_send_photos
        && a.can_send_videos == b.can_send_videos
        && a.can_send_video_notes == b.can_send_video_notes
        && a.can_send_voice_notes == b.can_send_voice_notes
        && a.can_send_polls == b.can_send_polls
        && a.can_send_other_messages == b.can_send_other_messages
        && a.can_add_web_page_previews == b.can_add_web_page_previews
        && a.can_react_to_messages == b.can_react_to_messages
        && a.can_edit_tag == b.can_edit_tag
        && a.can_change_info == b.can_change_info
        && a.can_invite_users == b.can_invite_users
        && a.can_pin_messages == b.can_pin_messages
        && a.can_manage_topics == b.can_manage_topics;
}

bool skip_denied_lookup(const transport::TelegramResult& result)
{
    if (result.outcome == transport::TelegramOutcome::ClientError
        && (result.api_error_code == 400 || result.api_error_code == 403)) {
        std::cerr << "guardian.membership_denied\n";
        return true;
    }
    return false;
}

mod::DeliveryEvidence evidence(const transport::TelegramResult& response)
{
    using transport::TelegramOutcome;
    switch (response.outcome) {
    case TelegramOutcome::Succeeded:
        if (response.message_id) {
            return {mod::DeliveryOutcome::Confirmed, response.message_id->chat_id, response.message_id->value};
        }
        return {mod::DeliveryOutcome::Confirmed};
    case TelegramOutcome::ClientError:
    case TelegramOutcome::InvalidRequest:
        return {mod::DeliveryOutcome::Rejected};
    case TelegramOutcome::RateLimited:
    case TelegramOutcome::Timeout:
    case TelegramOutcome::Cancelled:
    case TelegramOutcome::TransportFailure:
        return {mod::DeliveryOutcome::Retryable, {}, 0, response.retry_after_seconds.value_or(1)};
    default:
        return {}; // Ambiguous 5xx and transport loss are never permission to repeat.
    }
}

} // namespace

Application::Application(transport::TelegramBotApi& api, imtg::IClock& clock,
                         imtg::IStorageBackend& backend, const data::User& identity,
                         const Configuration& config, mod::IRandomSource& random)
    : m_api(api), m_clock(clock), m_bot(identity),
      m_repository(backend, {{identity.id.value}, config.initial.scope.chat}),
      m_renderer(config.key), m_service(m_repository, random, m_renderer)
{
    const auto existing = m_repository.policy();
    if (!m_bot.is_bot || !existing) {
        throw std::runtime_error("guardian startup rejected");
    }
    if (!existing.value()) {
        auto initial = config.initial;
        initial.scope = m_repository.scope();
        initial.enabled = false;
        initial.dry_run = true;
        if (!m_service.configure(initial, {}, now())) {
            throw std::runtime_error("guardian bootstrap failed");
        }
    }
}

std::int64_t Application::now() const
{
    return std::chrono::duration_cast<std::chrono::seconds>(m_clock.now().time_since_epoch()).count();
}

void Application::stop() noexcept
{
    m_cancel.cancel();
}

transport::TelegramResult Application::call(const data::Request& request)
{
    if (now() < retry_at()) {
        transport::TelegramResult paused;
        paused.outcome = transport::TelegramOutcome::RateLimited;
        return paused;
    }
    auto result = m_api.execute(request, m_cancel.token());
    if (result.outcome == transport::TelegramOutcome::RateLimited) {
        const auto due = std::chrono::ceil<std::chrono::seconds>(m_clock.now().time_since_epoch()).count()
            + (std::max)(1U, result.retry_after_seconds.value_or(1));
        auto previous = retry_at();
        while (previous < due && !m_retry_at.compare_exchange_weak(previous, due)) {}
    }
    return result;
}

transport::TelegramResult Application::member(imtg::UserId user)
{
    return call(data::GetChatMember{m_repository.scope().chat, user});
}

bool Application::notify(const std::string& text)
{
    if (!call(data::SendMessage{m_repository.scope().chat, text, {}}).succeeded()) {
        std::cerr << "guardian.command_reply_unconfirmed\n";
    }
    return true;
}

bool Application::command(const data::Update& update, const data::Message& message)
{
    using std::string_view;
    if (!message.from || message.from->is_bot || message.text.compare(0, 10, "/guardian_") != 0) {
        return true;
    }
    const string_view text = message.text;
    const auto space = text.find(' ');
    auto name = text.substr(0, space);
    const auto arg = space == string_view::npos ? string_view{} : text.substr(space + 1);
    const auto at = name.find('@');
    if (at != string_view::npos) {
        if (m_bot.username.empty() || !equal_ascii(name.substr(at + 1), m_bot.username)) {
            return true;
        }
        name = name.substr(0, at);
    }
    const auto lookup = member(message.from->id);
    const auto& sender = lookup.member;
    if (!sender) {
        return skip_denied_lookup(lookup);
    }
    if (!sender->is_admin() || sender->user.is_bot || !sender->can_invite_users
        || !sender->can_restrict_members) {
        return true;
    }
    auto current = m_repository.policy();
    if (!current || !current.value()) {
        return false;
    }
    auto policy = *current.value();
    const mod::Administrator admin{update.update_id, policy.scope, *sender};
    if (name == "/guardian_status" && arg.empty()) {
        return notify(std::string("Guardian: ") + (policy.enabled ? "on" : "off")
            + ", dry-run: " + (policy.dry_run ? "on" : "off")
            + ", revision: " + std::to_string(policy.revision));
    }
    if (name == "/guardian_trust" || name == "/guardian_revoke_trust") {
        const auto subject = numeric_user(arg);
        if (!subject || *subject == m_bot.id) {
            return notify("Expected a numeric user ID.");
        }
        const auto decision = m_service.set_trust(*subject, name == "/guardian_trust", admin, now());
        if (!decision) {
            if (decision.error().code == imtg::ErrorCode::StorageStaleClaim) {
                return notify("Action in flight or uncertain. Inspect the journal first.");
            }
            return false;
        }
        return decision.value().disposition == mod::Disposition::Duplicate || notify("Trust updated.");
    }
    if (name == "/guardian_enable" && arg.empty()) {
        policy.enabled = true;
    } else if (name == "/guardian_disable" && arg.empty()) {
        policy.enabled = false;
    } else if (name == "/guardian_dry_run" && (arg == "on" || arg == "off")) {
        policy.dry_run = arg == "on";
    } else {
        return true;
    }
    const auto decision = m_service.configure(policy, admin, now());
    return decision && (decision.value().disposition == mod::Disposition::Duplicate || notify("Policy updated."));
}

bool Application::arrival(std::int64_t id, const data::Chat& chat, const data::User& subject,
                          std::int64_t date, std::optional<imtg::ChatId> contact)
{
    if (!(chat.id == m_repository.scope().chat) || subject.id == m_bot.id
        || (chat.type != data::ChatType::Group && chat.type != data::ChatType::Supergroup)
        || (!contact && chat.type != data::ChatType::Supergroup)) {
        return true;
    }
    const auto policy = m_repository.policy();
    if (!policy || !policy.value()) {
        return false;
    }
    if (!policy.value()->enabled || date > now()) {
        return true;
    }
    mod::Arrival event;
    event.update_id = id;
    event.source = contact ? mod::SourceKind::JoinRequest : mod::SourceKind::PostJoin;
    event.chat = chat;
    event.contact = contact.value_or(chat.id);
    event.user = subject;
    event.date = date;
    if (!policy.value()->dry_run) {
        const auto lookup = member(m_bot.id);
        const auto& bot = lookup.member;
        if (!bot) {
            return skip_denied_lookup(lookup);
        }
        event.bot = *bot;
        if (bot->is_admin() && (contact ? bot->can_invite_users : bot->can_restrict_members)) {
            const auto applicant = member(subject.id);
            if (!applicant.member) {
                return skip_denied_lookup(applicant);
            }
            event.subject = *applicant.member;
        }
    }
    const auto result = m_service.arrive(event, now());
    if (!result) {
        return false;
    }
    if (result.value().disposition == mod::Disposition::AtCapacity
        || result.value().disposition == mod::Disposition::RateLimited) {
        std::cerr << "guardian.admission_limit\n";
    } else if (result.value().disposition == mod::Disposition::MissingRights) {
        std::cerr << "guardian.missing_rights\n";
    }
    return true;
}

bool Application::process(const data::Update& update)
{
    if (m_cancel.token().is_cancelled()) {
        return false;
    }
    if (const auto* query = std::get_if<data::CallbackQuery>(&update.payload)) {
        const auto result = m_service.callback(update.update_id, *query, now());
        if (!result) {
            return false;
        }
        dispatch(result.value().answer_id);
        return true;
    }
    if (const auto* request = std::get_if<data::ChatJoinRequest>(&update.payload)) {
        return arrival(update.update_id, request->chat, request->from, request->date,
                       request->user_chat_id);
    }
    if (const auto* transition = std::get_if<data::ChatMemberUpdated>(&update.payload)) {
        if (!transition->old_chat_member.is_member && transition->new_chat_member.is_member) {
            return arrival(update.update_id, transition->chat, transition->new_chat_member.user,
                           transition->date, {});
        }
    }
    if (const auto* message = std::get_if<data::Message>(&update.payload)) {
        if (!(message->chat.id == m_repository.scope().chat)
            || (message->chat.type != data::ChatType::Group && message->chat.type != data::ChatType::Supergroup)) {
            return true;
        }
        for (const auto& subject : message->new_chat_members) {
            if (!arrival(update.update_id, message->chat, subject, message->date, {})) {
                return false;
            }
        }
        return command(update, *message);
    }
    return true;
}

Application::Preflight Application::preflight(const mod::DeliveryTicket& ticket)
{
    using mod::Operation;
    if (ticket.operation == Operation::Answer || ticket.operation == Operation::Delete) {
        return Preflight::Ready;
    }
    auto stored = m_repository.challenge(ticket.id);
    if (!stored || !stored.value()) {
        return Preflight::Defer;
    }
    const auto& record = *stored.value();
    const auto bot = member(m_bot.id).member;
    const bool request = record.source == mod::SourceKind::JoinRequest;
    if (!bot || !bot->user.is_bot || !bot->is_admin()
        || !(request ? bot->can_invite_users : bot->can_restrict_members)) {
        return Preflight::Defer;
    }
    const auto subject = member(record.user).member;
    if (!subject) {
        return Preflight::Defer;
    }
    if (subject->is_admin()) {
        return Preflight::Overridden;
    }
    if (request) {
        return subject->is_member || subject->status == data::MemberStatus::Kicked
            ? Preflight::Overridden : Preflight::Ready;
    }
    if (ticket.operation == Operation::Unban) {
        // Our remove operation always bans indefinitely before conditional unban.
        // A timed ban is positive evidence of an intervening administrative change.
        return subject->status == data::MemberStatus::Kicked && subject->until_date == 0
            ? Preflight::Ready : Preflight::Overridden;
    }
    if (!subject->is_member) {
        return Preflight::Overridden;
    }
    if (record.restricted) {
        if (subject->status != data::MemberStatus::Restricted
            || subject->until_date != record.restriction_until
            || !same_permissions(subject->permissions, {})) {
            return Preflight::Overridden;
        }
    } else if (ticket.operation == Operation::Restrict) {
        const auto permissions = subject->status == data::MemberStatus::Restricted
            ? subject->permissions : data::ChatPermissions::unrestricted();
        if (!same_permissions(permissions, record.previous_permissions)
            || subject->until_date != record.previous_until) {
            return Preflight::Overridden;
        }
    }
    return Preflight::Ready;
}

void Application::dispatch(const std::string& id)
{
    if (m_cancel.token().is_cancelled() || now() < retry_at()) {
        return;
    }
    const auto claim = m_service.claim(id, now());
    if (!claim) {
        std::cerr << "guardian.claim_failed\n";
        return;
    }
    if (!claim.value()) {
        return;
    }
    const auto& ticket = *claim.value();
    const auto check = preflight(ticket);
    if (check == Preflight::Overridden) {
        if (!m_service.supersede(ticket, now())) {
            std::cerr << "guardian.override_conflict\n";
        }
        return;
    }
    if (check == Preflight::Defer || m_cancel.token().is_cancelled()) {
        const auto time = now();
        const auto delay = static_cast<std::uint32_t>((std::max)(std::int64_t{0}, retry_at() - time));
        const auto deferred = m_service.defer(ticket, time, delay);
        std::cerr << (deferred && deferred.value() == imtg::OutboxEffectState::RetryableFailure
            ? "guardian.preflight_deferred\n" : "guardian.preflight_failed\n");
        return;
    }
    const auto effect = m_service.admit(ticket, now());
    if (!effect) {
        std::cerr << "guardian.admission_failed\n";
        return;
    }
    const auto result = evidence(call(effect.value().request));
    const auto recorded = m_service.complete(effect.value().ticket, result, now());
    if (!recorded || recorded.value() == imtg::OutboxEffectState::UnknownOutcome) {
        std::cerr << "guardian.delivery_unconfirmed\n";
    } else if (recorded.value() == imtg::OutboxEffectState::Failed) {
        std::cerr << "guardian.delivery_rejected\n";
    }
}

bool Application::maintain(bool allow_delivery)
{
    if (m_cancel.token().is_cancelled()) {
        return false;
    }
    const auto page = m_service.maintain(now(), 8, m_after_user);
    if (!page) {
        std::cerr << "guardian.maintenance_failed\n";
        return false;
    }
    m_after_user = page.value().next_user;
    if (page.value().uncertain) {
        std::cerr << "guardian.review_required\n";
    }
    if (allow_delivery) {
        for (const auto& id : page.value().ready) {
            dispatch(id);
        }
    }
    return true;
}

} // namespace guardian
