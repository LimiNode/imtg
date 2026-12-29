#include "Application.hpp"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <variant>

namespace guardian {
namespace {

template<typename T>
UpdateDecision intake_result(const imtg::Result<T>& result)
{
    if (result) return UpdateDecision::Committed;
    return result.error().code == imtg::ErrorCode::ExpiredAction
        ? UpdateDecision::Blocked : UpdateDecision::Retry;
}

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
    for (const auto& field : data::chat_permission_fields) {
        if (a.*field.flag != b.*field.flag) return false;
    }
    return true;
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

std::optional<data::User> check_scope(transport::TelegramBotApi& api, const Configuration& config)
{
    const auto& scope = config.initial.scope;
    auto identity = api.execute(data::GetMe{});
    if (!identity.me || identity.me->id.value != scope.bot.value
        || (config.skip && config.skip->bot.value != scope.bot.value)) {
        std::cerr << "guardian.identity_unconfirmed: check TLS trust, token and expected bot ID\n";
        return {};
    }
    const auto webhook = api.execute(data::GetWebhookInfo{});
    if (webhook.webhook_active != false) {
        std::cerr << "guardian.webhook_active_or_unconfirmed: polling refused\n";
        return {};
    }
    const auto chat = api.execute(data::GetChat{scope.chat});
    if (!chat.chat || chat.chat->type != data::ChatType::Supergroup) {
        std::cerr << "guardian.supergroup_unconfirmed: check chat ID and membership\n";
        return {};
    }
    const auto mode = config.initial.verification_mode;
    const auto bot = api.execute(data::GetChatMember{scope.chat, identity.me->id});
    if (!bot.member || !bot.member->user.is_bot || !bot.member->is_admin()
        || (mode != mod::VerificationMode::PostJoin && !bot.member->can_invite_users)
        || (mode != mod::VerificationMode::JoinRequest && !bot.member->can_restrict_members)) {
        std::cerr << "guardian.bot_rights_unconfirmed: check invite/restrict rights for this mode\n";
        return {};
    }
    const auto owner = api.execute(data::GetChatMember{scope.chat, config.operator_id});
    if (!owner.member || owner.member->user.is_bot || !owner.member->is_admin()
        || !owner.member->can_invite_users || !owner.member->can_restrict_members) {
        std::cerr << "guardian.operator_unconfirmed: human administrator with both rights required\n";
        return {};
    }
    return std::move(identity.me);
}

// The monotonic clock caps real work even after a wall-clock correction.
// The injected clock also accounts for simulated slow I/O in offline tests.
struct Application::Budget {
    const imtg::IClock& clock;
    unsigned limit;
    unsigned starts{};
    bool reported_overload{};
    std::chrono::steady_clock::time_point begin = std::chrono::steady_clock::now();
    std::chrono::milliseconds initial =
        std::chrono::duration_cast<std::chrono::milliseconds>(clock.now().time_since_epoch());

    std::chrono::milliseconds elapsed() const
    {
        using namespace std::chrono;
        return (std::max)(duration_cast<milliseconds>(steady_clock::now() - begin),
            duration_cast<milliseconds>(clock.now().time_since_epoch()) - initial);
    }

    bool compensation{};
    bool available() const
    {
        return starts < limit && elapsed() < std::chrono::milliseconds(compensation ? 4250 : 2000);
    }
};

Application::Application(transport::TelegramBotApi& api, imtg::IClock& clock,
                         imtg::IStorageBackend& backend, const data::User& identity,
                         const Configuration& config, mod::IRandomSource& random)
    : m_api(api), m_clock(clock), m_bot(identity), m_trial(config.trial), m_metrics(config.metrics),
      m_repository(backend, {{identity.id.value}, config.initial.scope.chat}),
      m_renderer(config.key), m_service(m_repository, random, m_renderer)
{
    const auto existing = m_repository.policy();
    if (!m_bot.is_bot || m_bot.id.value != config.initial.scope.bot.value || !existing) {
        throw std::runtime_error("guardian startup rejected");
    }
    if (existing.value() && (existing.value()->verification_mode != config.initial.verification_mode
        || (m_trial != Trial::Enforce && !existing.value()->dry_run))) {
        std::cerr << "guardian.trial_mismatch: check persisted mode and dry-run setting\n";
        throw std::runtime_error("guardian trial mismatch");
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

transport::TelegramResult Application::call(const data::Request& request, Budget& budget)
{
    if (now() < retry_at()) {
        transport::TelegramResult paused;
        paused.outcome = transport::TelegramOutcome::RateLimited;
        return paused;
    }
    if (!budget.available() || m_cancel.token().is_cancelled()) {
        transport::TelegramResult skipped;
        skipped.outcome = transport::TelegramOutcome::Cancelled; // No transport admission.
        return skipped;
    }
    ++budget.starts;
    auto result = m_api.execute(request, m_cancel.token());
    if (result.outcome == transport::TelegramOutcome::RateLimited) {
        const auto due = std::chrono::ceil<std::chrono::seconds>(m_clock.now().time_since_epoch()).count()
            + (std::max)(1U, result.retry_after_seconds.value_or(1));
        auto previous = retry_at();
        while (previous < due && !m_retry_at.compare_exchange_weak(previous, due)) {}
    }
    return result;
}

transport::TelegramResult Application::member(imtg::UserId user, Budget& budget)
{
    return call(data::GetChatMember{m_repository.scope().chat, user}, budget);
}

UpdateDecision Application::command(const data::Update& update, const data::Message& message)
{
    using std::string_view;
    if (!message.from || message.from->is_bot || message.text.compare(0, 10, "/guardian_") != 0) {
        return UpdateDecision::Committed;
    }
    const string_view text = message.text;
    const auto space = text.find(' ');
    auto name = text.substr(0, space);
    const auto arg = space == string_view::npos ? string_view{} : text.substr(space + 1);
    const auto at = name.find('@');
    if (at != string_view::npos) {
        if (m_bot.username.empty() || !equal_ascii(name.substr(at + 1), m_bot.username)) {
            return UpdateDecision::Committed;
        }
        name = name.substr(0, at);
    }
    const auto processed = m_repository.processed(update.update_id, {}, now());
    if (!processed || processed.value()) return intake_result(processed);
    Budget budget{m_clock, 2};
    const auto notify = [this, &budget](const std::string& text) {
        if (!call(data::SendMessage{m_repository.scope().chat, text, {}}, budget).succeeded()) {
            std::cerr << "guardian.command_reply_unconfirmed\n";
        }
    };
    const auto skip = [this, &update, &notify](const std::string& response = {}) {
        const auto decision = m_service.skip(update.update_id, {}, now());
        if (decision && decision.value().disposition != mod::Disposition::Duplicate && !response.empty()) notify(response);
        return intake_result(decision);
    };
    const auto lookup = member(message.from->id, budget);
    const auto& sender = lookup.member;
    if (!sender) {
        return skip_denied_lookup(lookup) ? skip() : UpdateDecision::Retry;
    }
    if (!(sender->user.id == message.from->id) || !sender->is_admin() || sender->user.is_bot || !sender->can_invite_users
        || !sender->can_restrict_members) {
        return skip();
    }
    auto current = m_repository.policy();
    if (!current || !current.value()) {
        return UpdateDecision::Retry;
    }
    auto& policy = *current.value();
    const mod::Administrator admin{update.update_id, policy.scope, *sender};
    if (name == "/guardian_status" && arg.empty()) {
        return skip(std::string("Guardian: ") + (policy.enabled ? "on" : "off")
            + ", dry-run: " + (policy.dry_run ? "on" : "off")
            + ", revision: " + std::to_string(policy.revision));
    }
    if (m_trial == Trial::Connection || (m_trial == Trial::Observe
        && name != "/guardian_enable" && name != "/guardian_disable"
        && !(name == "/guardian_dry_run" && arg == "on"))) {
        return skip("Command outside the approved trial level.");
    }
    if (name == "/guardian_trust" || name == "/guardian_revoke_trust") {
        const auto subject = numeric_user(arg);
        if (!subject || *subject == m_bot.id) {
            return skip("Expected a numeric user ID.");
        }
        const auto decision = m_service.set_trust(*subject, name == "/guardian_trust", admin, now());
        if (!decision) {
            if (decision.error().code == imtg::ErrorCode::StorageStaleClaim) {
                return skip("Action in flight or uncertain. Inspect the journal first.");
            }
            return intake_result(decision);
        }
        if (decision.value().disposition != mod::Disposition::Duplicate) notify("Trust updated.");
        return UpdateDecision::Committed;
    }
    if (name == "/guardian_enable" && arg.empty()) {
        policy.enabled = true;
    } else if (name == "/guardian_disable" && arg.empty()) {
        policy.enabled = false;
    } else if (name == "/guardian_dry_run" && (arg == "on" || arg == "off")) {
        policy.dry_run = arg == "on";
    } else {
        return skip();
    }
    const auto decision = m_service.configure(policy, admin, now());
    if (decision && decision.value().disposition != mod::Disposition::Duplicate) notify("Policy updated.");
    return intake_result(decision);
}

UpdateDecision Application::arrival(std::int64_t id, const data::Chat& chat, const data::User& subject,
                          std::int64_t date, std::optional<imtg::ChatId> contact, Budget& budget)
{
    if (!(chat.id == m_repository.scope().chat) || subject.id == m_bot.id
        || (chat.type != data::ChatType::Group && chat.type != data::ChatType::Supergroup)
        || (!contact && chat.type != data::ChatType::Supergroup)) {
        return UpdateDecision::Committed;
    }
    if (m_cancel.token().is_cancelled()) return UpdateDecision::Retry;
    const auto processed = m_repository.processed(id, subject.id, now());
    if (!processed) {
        return intake_result(processed);
    }
    if (processed.value()) return UpdateDecision::Committed;
    if (date > now()) return intake_result(m_service.skip(id, subject.id, now()));
    const auto policy = m_repository.policy();
    if (!policy || !policy.value()) return UpdateDecision::Retry;
    const auto& rules = *policy.value();
    mod::Arrival event;
    event.update_id = id;
    event.source = contact ? mod::SourceKind::JoinRequest : mod::SourceKind::PostJoin;
    event.chat = chat;
    event.contact = contact.value_or(chat.id);
    event.user = subject;
    event.date = date;
    if (m_trial != Trial::Enforce && !rules.dry_run) return UpdateDecision::Blocked;
    const bool enabled = rules.enabled && !rules.dry_run
        && (rules.verification_mode == mod::VerificationMode::Both
            || rules.verification_mode == (contact ? mod::VerificationMode::JoinRequest
                                                    : mod::VerificationMode::PostJoin));
    if (enabled && !budget.available()) {
        event.preflight_limited = true;
    } else if (enabled) {
        auto lookup = member(m_bot.id, budget);
        if (!lookup.member) {
            if (!skip_denied_lookup(lookup)) return UpdateDecision::Retry;
        } else {
            event.bot = std::move(*lookup.member);
            if (event.bot.is_admin() && (contact ? event.bot.can_invite_users : event.bot.can_restrict_members)) {
                if (!budget.available()) {
                    event.preflight_limited = true;
                } else {
                    auto applicant = member(subject.id, budget);
                    if (applicant.member) {
                        event.subject = std::move(*applicant.member);
                    } else if (skip_denied_lookup(applicant)) {
                        event.bot = {}; // No authority: still fence an older observed generation.
                    } else {
                        return UpdateDecision::Retry;
                    }
                }
            }
        }
    }
    const auto result = m_service.arrive(event, now());
    if (!result) return intake_result(result);
    if (result.value().disposition == mod::Disposition::AtCapacity
        || result.value().disposition == mod::Disposition::RateLimited) {
        if (!budget.reported_overload) {
            std::cerr << (result.value().manual_review ? "guardian.manual_review\n" : "guardian.admission_limit\n");
            budget.reported_overload = true;
        }
    } else if (result.value().disposition == mod::Disposition::MissingRights) {
        std::cerr << "guardian.missing_rights\n";
    }
    return UpdateDecision::Committed;
}

UpdateDecision Application::process(const data::Update& update)
{
    if (m_cancel.token().is_cancelled()) {
        return UpdateDecision::Retry;
    }
    if (m_trial == Trial::Connection) {
        const auto* message = std::get_if<data::Message>(&update.payload);
        if (!message || !(message->chat.id == m_repository.scope().chat)
            || message->chat.type != data::ChatType::Supergroup) return UpdateDecision::Committed;
        return command(update, *message);
    }
    if (const auto* query = std::get_if<data::CallbackQuery>(&update.payload)) {
        if (m_trial != Trial::Enforce) return UpdateDecision::Committed;
        Budget urgent{m_clock, 1};
        const auto result = m_service.callback(update.update_id, *query, now());
        if (!result) return intake_result(result);
        if (!result.value().answer_id.empty()) dispatch(result.value().answer_id, urgent);
        m_answer_ms.store(urgent.elapsed().count());
        if (m_metrics || !urgent.starts || urgent.elapsed() >= std::chrono::seconds(2)) {
            std::cerr << "guardian.callback_turn_ms " << m_answer_ms.load()
                      << " starts " << urgent.starts << '\n';
        }
        return UpdateDecision::Committed;
    }
    Budget intake{m_clock, 2};
    if (const auto* request = std::get_if<data::ChatJoinRequest>(&update.payload)) {
        return arrival(update.update_id, request->chat, request->from, request->date,
                       request->user_chat_id, intake);
    }
    if (const auto* transition = std::get_if<data::ChatMemberUpdated>(&update.payload)) {
        if (!(transition->chat.id == m_repository.scope().chat)) return UpdateDecision::Committed;
        const auto& current = transition->new_chat_member;
        if (!transition->old_chat_member.is_member && current.is_member) {
            return arrival(update.update_id, transition->chat, current.user, transition->date, {}, intake);
        }
        if (!current.is_member && (transition->old_chat_member.is_member
            || current.status == data::MemberStatus::Kicked || current.status == data::MemberStatus::Left)) {
            return intake_result(m_service.depart(update.update_id, transition->chat.id, current,
                transition->from.id, transition->date, now()));
        }
    }
    if (const auto* message = std::get_if<data::Message>(&update.payload)) {
        if (!(message->chat.id == m_repository.scope().chat)
            || (message->chat.type != data::ChatType::Group && message->chat.type != data::ChatType::Supergroup)) {
            return UpdateDecision::Committed;
        }
        if (message->left_chat_member) {
            data::ChatMember left;
            left.user = *message->left_chat_member;
            left.status = data::MemberStatus::Left;
            return intake_result(m_service.depart(update.update_id, message->chat.id, left, {}, message->date, now()));
        }
        for (const auto& subject : message->new_chat_members) {
            const auto decision = arrival(update.update_id, message->chat, subject, message->date, {}, intake);
            if (decision != UpdateDecision::Committed) return decision;
        }
        return message->new_chat_members.empty() ? command(update, *message) : UpdateDecision::Committed;
    }
    return UpdateDecision::Committed;
}

Application::Preflight Application::preflight(const mod::DeliveryTicket& ticket, Budget& budget)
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
    auto lookup = [&](imtg::UserId id, Preflight& unavailable) {
        const auto started = budget.starts;
        auto result = member(id, budget);
        if (budget.starts == started || result.outcome == transport::TelegramOutcome::Cancelled) {
            unavailable = Preflight::Yield;
        }
        return std::move(result.member);
    };
    auto unavailable = Preflight::Defer;
    const auto bot = lookup(m_bot.id, unavailable);
    const bool request = record.source == mod::SourceKind::JoinRequest;
    if (!bot || !(bot->user.id == m_bot.id) || !bot->user.is_bot || !bot->is_admin()
        || !(request ? bot->can_invite_users : bot->can_restrict_members)) {
        return unavailable;
    }
    const auto subject = lookup(record.user, unavailable);
    if (!subject || !(subject->user.id == record.user)) {
        return unavailable;
    }
    if (subject->is_admin()) {
        return Preflight::Overridden;
    }
    if (request) {
        return subject->is_member || subject->status == data::MemberStatus::Kicked
            ? Preflight::Overridden : Preflight::Ready;
    }
    if (ticket.operation == Operation::Unban) {
        // Require independent provenance and a fresh, still finite matching ban.
        if (!record.removal_verified || record.removal_until <= now()) return Preflight::Defer;
        return subject->status == data::MemberStatus::Kicked && subject->until_date == record.removal_until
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
    } else if (ticket.operation == Operation::Restrict || ticket.operation == Operation::Ban) {
        const auto expected = record.prior_restriction
            ? data::MemberStatus::Restricted : data::MemberStatus::Member;
        if (subject->status != expected) return Preflight::Overridden;
        const auto permissions = subject->status == data::MemberStatus::Restricted
            ? subject->permissions : data::ChatPermissions::unrestricted();
        if (!same_permissions(permissions, record.previous_permissions)
            || subject->until_date != record.previous_until) {
            return Preflight::Overridden;
        }
    }
    return Preflight::Ready;
}

void Application::dispatch(const std::string& id, Budget& budget)
{
    if (m_trial != Trial::Enforce || !budget.available()
        || m_cancel.token().is_cancelled() || now() < retry_at()) {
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
    // Reserve room for two fresh lookups on required compensation only.
    // The global five-start ceiling is unchanged. No old snapshots carry over.
    budget.compensation = ticket.operation == mod::Operation::Restore || ticket.operation == mod::Operation::Unban;
    const auto check = preflight(ticket, budget);
    if (check == Preflight::Overridden) {
        if (!m_service.supersede(ticket, now())) {
            std::cerr << "guardian.override_conflict\n";
        }
        return;
    }
    if (check == Preflight::Defer) {
        const auto time = now();
        const auto delay = static_cast<std::uint32_t>(std::clamp<std::int64_t>(
            retry_at() - time, 0, (std::numeric_limits<std::uint32_t>::max)()));
        const auto deferred = m_service.defer(ticket, time, delay);
        std::cerr << (deferred && deferred.value() == imtg::OutboxEffectState::RetryableFailure
            ? "guardian.preflight_deferred\n" : "guardian.preflight_failed\n");
        return;
    }
    if (check == Preflight::Yield || !budget.available() || m_cancel.token().is_cancelled() || now() < retry_at()) {
        if (!m_service.yield_claim(ticket, now())) std::cerr << "guardian.yield_stale\n";
        return;
    }
    const auto effect = m_service.admit(ticket, now());
    if (!effect) {
        std::cerr << "guardian.admission_failed\n";
        return;
    }
    const auto started = budget.starts;
    const auto before = budget.elapsed();
    const auto response = call(effect.value().request, budget);
    const auto duration = budget.elapsed() - before;
    const auto result = started == budget.starts
        ? mod::DeliveryEvidence{mod::DeliveryOutcome::NotStarted} : evidence(response);
    const auto recorded = m_service.complete(effect.value().ticket, result, now());
    if (m_metrics && started != budget.starts) {
        std::cerr << "guardian.delivery operation=" << operation(ticket.operation)
                  << " http_ms=" << duration.count() << " confirmed=" << response.succeeded()
                  << " recorded=" << static_cast<bool>(recorded) << '\n';
    }
    if (!recorded || recorded.value() == imtg::OutboxEffectState::UnknownOutcome) {
        std::cerr << "guardian.delivery_unconfirmed\n";
    } else if (recorded.value() == imtg::OutboxEffectState::Failed) {
        std::cerr << "guardian.delivery_rejected\n";
    }
}

bool Application::recover_poll(transport::LongPoller& poller, const transport::PollReport& report,
                               std::optional<SkipPermit>& permit)
{
    const auto once = std::exchange(permit, std::nullopt);
    if (report.outcome != transport::PollOutcome::Blocked || !report.blocked) return false;
    const auto& barrier = *report.blocked;
    const auto reason = barrier.reason == transport::BlockedReason::ResponseTooLarge ? "oversize"
        : barrier.reason == transport::BlockedReason::Application ? "replay_horizon"
        : barrier.reason == transport::BlockedReason::Unsupported ? "unsupported" : "malformed";
    std::cerr << "guardian.poll_blocked " << reason << " update=" << barrier.update_id.value_or(0) << '\n';
    if (!once || once->bot.value != m_bot.id.value || !(once->chat == m_repository.scope().chat)
        || !once->actor.value || !once->evidence
        || barrier.update_id != once->update) return false;
    std::cerr << "guardian.skip_authorized bot=" << once->bot.value << " chat=" << m_repository.scope().chat.value
              << " update=" << once->update << " actor=" << once->actor.value
              << " evidence=" << once->evidence << std::endl;
    return std::cerr.good() && poller.skip_blocked(once->update);
}

bool Application::maintain(bool allow_delivery)
{
    if (m_cancel.token().is_cancelled()) {
        return false;
    }
    Budget budget{m_clock, 5};
    // Inspect the entire bounded active set even during a transport pause.
    const auto page = m_service.maintain(now(), 256);
    if (!page) {
        std::cerr << "guardian.maintenance_failed\n";
        return false;
    }
    if (page.value().uncertain) {
        std::cerr << "guardian.review_required\n";
    }
    if (m_trial == Trial::Enforce && allow_delivery && now() >= retry_at()) {
        // Rotate both the first class and the exclusive ID within each class.
        // One answer, one guarded operation (two lookups + effect) and one deletion.
        std::array<const std::string*, 3> next{};
        for (const auto& id : page.value().ready) {
            const auto group = id.front() == '!' ? 0U : id.front() == '#' ? 2U : 1U;
            const auto& cursor = m_after[group];
            const auto* best = next[group];
            if (!best || (id > cursor && *best <= cursor)
                || ((id > cursor) == (*best > cursor) && id < *best)) {
                next[group] = &id;
            }
        }
        for (std::size_t n = 0; n < next.size() && budget.available() && now() >= retry_at(); ++n) {
            const auto group = (m_first + n) % next.size();
            if (!next[group]) continue;
            m_after[group] = *next[group];
            auto attempt = budget;
            dispatch(m_after[group], attempt);
            budget.starts = attempt.starts; // Only the start count carries to the next class.
        }
        m_first = (m_first + 1) % next.size();
    }
    m_last_turn = {page.value().examined, page.value().expired, budget.starts, budget.elapsed()};
    if (m_metrics || m_last_turn.expired || m_last_turn.elapsed >= std::chrono::seconds(2)) {
        std::cerr << "guardian.maintenance_ms " << m_last_turn.elapsed.count() << " starts " << budget.starts
                  << " examined " << m_last_turn.examined << " expired " << m_last_turn.expired << '\n';
    }
    return true;
}

} // namespace guardian
