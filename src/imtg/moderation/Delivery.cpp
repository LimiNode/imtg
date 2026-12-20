#include <imtg/moderation.hpp>

#include "detail/Database.hpp"
#include "detail/Transitions.hpp"

#include <algorithm>
#include <limits>
#include <utility>

namespace imtg::moderation {
namespace {

namespace data = telegram::data;
using detail::Database;
using detail::require;
using detail::Work;

constexpr std::int64_t lease_seconds = 30;
constexpr unsigned max_attempts = 5;

bool auxiliary(const Work& work)
{
    return work.operation == Operation::Answer || work.operation == Operation::Delete;
}

bool ready(const Work& work, std::int64_t now)
{
    return (work.state == OutboxEffectState::Pending
            || work.state == OutboxEffectState::RetryableFailure
            || (work.state == OutboxEffectState::ClaimedBeforeDispatch && work.lease <= now))
        && work.due <= now;
}

Work fenced(Database& db, Scope scope, const DeliveryTicket& ticket, OutboxEffectState state, std::int64_t now)
{
    detail::check_time(now);
    const auto work = db.work(ticket.id);
    require(detail::same(scope, ticket.scope) && work && work->operation == ticket.operation
            && work->state == state && work->revision == ticket.revision
            && work->token == ticket.token && work->lease > now, ErrorCode::StorageStaleClaim);
    return *work;
}

NewcomerChallengeRecord owner(Database& db, const Work& work)
{
    const auto record = db.challenge(work.operation == Operation::Delete
        ? std::string_view(work.id).substr(1) : std::string_view(work.id));
    require(record.revision == work.challenge_revision, ErrorCode::StorageStaleClaim);
    if (work.operation != Operation::Delete) {
        const auto active = db.active();
        const auto found = active.users.find(record.user.value);
        require(found != active.users.end() && found->second == record.id
                && detail::operation_for(record.status) == work.operation, ErrorCode::StorageStaleClaim);
    }
    return record;
}

data::Request render(const NewcomerChallengeRecord& record, Operation operation,
                     const ChallengeRenderer& renderer, std::int64_t now)
{
    const auto chat = record.policy.scope.chat;
    const auto user = record.user;
    if (operation == Operation::Send || operation == Operation::Edit || operation == Operation::Restrict) {
        require(now >= record.created_at && now < record.expires_at, ErrorCode::ExpiredAction);
    }
    switch (operation) {
    case Operation::Send:
        return data::SendMessage{record.message_chat_id, renderer.prompt(record), {}};
    case Operation::Edit:
        return data::EditMessageText{record.message_chat_id, record.message_id,
            renderer.prompt(record), detail::take(renderer.keyboard(record))};
    case Operation::Approve:
        require(record.source == SourceKind::JoinRequest);
        return data::ApproveChatJoinRequest{chat, user};
    case Operation::Decline:
        require(record.source == SourceKind::JoinRequest);
        return data::DeclineChatJoinRequest{chat, user};
    case Operation::Restrict:
        require(record.source == SourceKind::PostJoin && (!record.restriction_until
            || record.restriction_until >= now + 60));
        return data::RestrictChatMember{chat, user, {}, record.restriction_until};
    case Operation::Restore:
        require(record.source == SourceKind::PostJoin);
        if (record.previous_until && record.previous_until <= now) {
            return data::RestrictChatMember{chat, user, data::ChatPermissions::unrestricted(), 0};
        }
        // Never translate a short remaining duration into a permanent restriction.
        require(!record.previous_until || record.previous_until >= now + 60, ErrorCode::ExpiredAction);
        return data::RestrictChatMember{chat, user, record.previous_permissions, record.previous_until};
    case Operation::Ban:
        require(record.source == SourceKind::PostJoin);
        return data::BanChatMember{chat, user};
    case Operation::Unban:
        require(record.source == SourceKind::PostJoin);
        return data::UnbanChatMember{chat, user};
    case Operation::Delete:
        return data::DeleteMessage{record.message_chat_id, record.message_id};
    default:
        throw detail::Failure{Error{ErrorCode::InvalidState, "unhandled moderation operation"}};
    }
}

void confirmed(Database& db, NewcomerChallengeRecord& record, Operation operation,
               const DeliveryEvidence& evidence, std::int64_t now)
{
    switch (operation) {
    case Operation::Restrict:
        record.restricted = true;
        detail::plan(db, record, ChallengeStatus::ChallengePlanned);
        break;
    case Operation::Send:
        record.message_id = evidence.message_id;
        detail::plan(db, record, ChallengeStatus::KeyboardPlanned);
        break;
    case Operation::Edit:
        record.status = ChallengeStatus::AwaitingInput;
        db.save(record);
        break;
    case Operation::Approve:
    case Operation::Restore: {
        record.restricted = false;
        const auto policy = db.policy();
        const bool passed = record.grant_trust && policy && policy->enabled && !policy->dry_run
            && policy->revision == record.policy.revision;
        if (passed && record.policy.trust_ttl) {
            detail::grant(db, record.policy, record.user, now, true, false, record.puzzle.type);
        }
        detail::finish(db, record, operation == Operation::Approve
            ? ChallengeStatus::Approved : (passed ? ChallengeStatus::Trusted : ChallengeStatus::Restored));
        break;
    }
    case Operation::Decline:
        detail::finish(db, record, ChallengeStatus::Declined);
        break;
    case Operation::Ban:
        record.restricted = false;
        if (record.policy.failure_action == FailureAction::Remove && !record.grant_trust) {
            detail::plan(db, record, ChallengeStatus::UnbanPlanned);
        } else {
            detail::finish(db, record, ChallengeStatus::Banned);
        }
        break;
    case Operation::Unban:
        detail::finish(db, record, ChallengeStatus::Removed);
        break;
    default:
        throw detail::Failure{Error{ErrorCode::InvalidState, "invalid challenge confirmation"}};
    }
}

void quarantine(Database& db, Work& work, std::int64_t now)
{
    work.state = OutboxEffectState::UnknownOutcome;
    if (auxiliary(work)) {
        db.log(JournalEvent::UnknownOutcome, now, {}, work.id, work.operation);
        db.erase(work);
        return;
    }
    auto record = owner(db, work);
    record.status = ChallengeStatus::UnknownOutcome;
    db.save(record);
    db.log(JournalEvent::UnknownOutcome, now, record.user, record.id, work.operation);
    db.save(work);
}

void reject(Database& db, Work& work, std::int64_t now)
{
    work.state = OutboxEffectState::Failed;
    if (auxiliary(work)) {
        db.log(JournalEvent::Rejected, now, {}, work.id, work.operation);
        db.erase(work);
        return;
    }
    auto record = owner(db, work);
    db.save(work);
    db.log(JournalEvent::Rejected, now, record.user, record.id, work.operation);
    if (work.operation == Operation::Send || work.operation == Operation::Edit) {
        detail::plan(db, record, record.source == SourceKind::PostJoin
            ? ChallengeStatus::ReleasePlanned : ChallengeStatus::DeclinePlanned);
    } else {
        detail::finish(db, record, ChallengeStatus::Failed);
    }
}

void retry(Database& db, Work& work, std::int64_t now, std::uint32_t minimum_delay)
{
    if (work.attempts >= max_attempts) {
        reject(db, work, now);
        return;
    }
    require(work.attempts != 0, ErrorCode::StorageSerializationFailure);
    work.state = OutboxEffectState::RetryableFailure;
    work.due = now + (std::max)(1U << (work.attempts - 1), minimum_delay);
    db.save(work);
    db.log(JournalEvent::Retry, now, {}, work.id, work.operation);
}

} // namespace

Result<std::optional<DeliveryTicket>> NewcomerVerificationService::claim(
    std::string_view id, std::int64_t now)
{
    return detail::transaction<std::optional<DeliveryTicket>>(m_backend, m_scope,
        [this, id, now](Database& db) -> std::optional<DeliveryTicket> {
            detail::check_time(now);
            auto work = db.work(id);
            if (!work || !ready(*work, now)) {
                return {};
            }
            if (work->attempts >= max_attempts || (work->deadline && work->deadline <= now)) {
                reject(db, *work, now);
                return {};
            }
            if (!auxiliary(*work)) {
                const auto record = owner(db, *work);
                if (work->operation == Operation::Restore && record.previous_until > now
                    && record.previous_until < now + 60) {
                    return {};
                }
            }
            work->token.value = detail::take(next_storage_revision(work->token.value));
            ++work->attempts;
            work->state = OutboxEffectState::ClaimedBeforeDispatch;
            work->lease = now + lease_seconds;
            db.save(*work);
            return DeliveryTicket{work->id, work->token, work->revision, m_scope, work->operation};
        });
}

Result<OutboxEffectState> NewcomerVerificationService::defer(
    const DeliveryTicket& ticket, std::int64_t now, std::uint32_t retry_after)
{
    return detail::transaction<OutboxEffectState>(m_backend, m_scope, [this, &ticket, now, retry_after](Database& db) {
        auto work = fenced(db, m_scope, ticket, OutboxEffectState::ClaimedBeforeDispatch, now);
        require(!auxiliary(work));
        (void)owner(db, work);
        retry(db, work, now, retry_after);
        return work.state;
    });
}

Result<AdmittedEffect> NewcomerVerificationService::admit(const DeliveryTicket& ticket, std::int64_t now)
{
    return detail::transaction<AdmittedEffect>(m_backend, m_scope, [this, &ticket, now](Database& db) {
        auto work = fenced(db, m_scope, ticket, OutboxEffectState::ClaimedBeforeDispatch, now);
        require(!work.deadline || work.deadline > now, ErrorCode::ExpiredAction);
        data::Request request;
        if (work.operation == Operation::Answer) {
            request = data::AnswerCallbackQuery{work.query, work.notification};
        } else {
            const auto record = owner(db, work);
            const auto policy = db.policy();
            const bool cleanup = work.operation == Operation::Restore || work.operation == Operation::Unban;
            require(policy && (cleanup || (policy->enabled && !policy->dry_run
                    && record.policy.revision == policy->revision)),
                    ErrorCode::StoragePermissionDenied);
            request = render(record, work.operation, m_renderer, now);
            db.log(JournalEvent::Admitted, now, record.user, record.id, work.operation);
        }
        work.state = OutboxEffectState::DispatchAdmitted;
        work.lease = now + lease_seconds;
        db.save(work);
        return AdmittedEffect{{work.id, work.token, work.revision, m_scope, work.operation}, std::move(request)};
    });
}

Result<Decision> NewcomerVerificationService::supersede(const DeliveryTicket& ticket, std::int64_t now)
{
    return detail::transaction<Decision>(m_backend, m_scope, [this, &ticket, now](Database& db) {
        auto work = fenced(db, m_scope, ticket, OutboxEffectState::ClaimedBeforeDispatch, now);
        require(!auxiliary(work));
        auto record = owner(db, work);
        work.state = OutboxEffectState::Superseded;
        db.save(work);
        db.log(JournalEvent::AdminOverride, now, record.user, record.id, work.operation);
        detail::finish(db, record, ChallengeStatus::Overridden, false);
        return Decision{Disposition::Overridden, record.id};
    });
}

Result<OutboxEffectState> NewcomerVerificationService::complete(
    const DeliveryTicket& ticket, DeliveryEvidence evidence, std::int64_t now)
{
    return detail::transaction<OutboxEffectState>(m_backend, m_scope, [this, &ticket, evidence, now](Database& db) {
        auto work = fenced(db, m_scope, ticket, OutboxEffectState::DispatchAdmitted, now);
        if (evidence.outcome == DeliveryOutcome::Retryable) {
            retry(db, work, now, evidence.retry_after);
        } else if (evidence.outcome == DeliveryOutcome::Rejected) {
            reject(db, work, now);
        } else if (evidence.outcome != DeliveryOutcome::Confirmed) {
            quarantine(db, work, now);
        } else if (auxiliary(work)) {
            db.erase(work);
            work.state = OutboxEffectState::Succeeded;
        } else {
            auto record = owner(db, work);
            if ((work.operation == Operation::Send || work.operation == Operation::Edit)
                && (!(evidence.message_chat == record.message_chat_id) || evidence.message_id <= 0
                    || (work.operation == Operation::Edit && evidence.message_id != record.message_id))) {
                quarantine(db, work, now);
            } else {
                work.state = OutboxEffectState::Succeeded;
                db.save(work);
                db.log(JournalEvent::Confirmed, now, record.user, record.id, work.operation);
                confirmed(db, record, work.operation, evidence, now);
            }
        }
        return work.state;
    });
}

Result<Maintenance> NewcomerVerificationService::maintain(
    std::int64_t now, std::size_t limit, std::uint64_t after_user)
{
    return detail::transaction<Maintenance>(m_backend, m_scope, [now, limit, after_user](Database& db) {
        detail::check_time(now);
        require(limit && limit <= 256);
        Maintenance result;
        auto inspect = [now, &db, &result](const std::string& id) {
            auto work = db.work(id);
            if (!work) {
                return;
            }
            if (work->state == OutboxEffectState::DispatchAdmitted && work->lease <= now) {
                quarantine(db, *work, now);
                ++result.uncertain;
            } else if (ready(*work, now)) {
                if (work->attempts >= max_attempts || (work->deadline && work->deadline <= now)) {
                    reject(db, *work, now);
                } else {
                    result.ready.push_back(id);
                }
            }
        };
        for (const auto& id : db.auxiliary('!', limit)) {
            inspect(id);
        }
        const auto active = db.active();
        const auto policy = db.policy();
        auto it = active.users.upper_bound(after_user);
        while (it != active.users.end() && result.examined < limit) {
            auto record = db.challenge(it->second);
            require(it->first == record.user.value, ErrorCode::StorageSerializationFailure);
            const auto work = db.work(record.id);
            const bool disabled = !policy || !policy->enabled || policy->dry_run
                || policy->revision != record.policy.revision;
            if ((!work || !detail::in_flight(*work))
                && detail::expire_if_due(db, record, now, disabled)) {
                ++result.expired;
            }
            inspect(record.id);
            ++result.examined;
            result.next_user = it->first;
            ++it;
        }
        if (it == active.users.end()) {
            result.next_user = 0;
        }
        for (const auto& id : db.auxiliary('#', limit)) {
            inspect(id);
        }
        return result;
    });
}

} // namespace imtg::moderation
