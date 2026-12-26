#include <imtg/moderation.hpp>

#include "detail/Database.hpp"
#include "detail/transitions.hpp"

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
    return delivery_eligibility(work.state, work.due <= now, now < work.lease)
        == DeliveryEligibility::Claim;
}

Work fenced(Database& db, Scope scope, const DeliveryTicket& ticket, OutboxEffectState state, std::int64_t now)
{
    detail::check_time(now);
    auto work = db.work(ticket.id);
    require(detail::same(scope, ticket.scope) && work && work->operation == ticket.operation
            && work->state == state && work->revision == ticket.revision
            && work->token == ticket.token && work->lease > now, ErrorCode::StorageStaleClaim);
    return std::move(*work);
}

NewcomerChallengeRecord owner(Database& db, const Work& work)
{
    auto record = db.challenge(work.operation == Operation::Delete
        ? std::string_view(work.id).substr(1) : std::string_view(work.id));
    require(record.revision == work.challenge_revision, ErrorCode::StorageStaleClaim);
    if (work.operation != Operation::Delete) {
        const auto& active = db.active();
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
        const auto deadline = record.displayed_at ? record.expires_at : record.delivery_until;
        require(now >= record.created_at && now < deadline, ErrorCode::ExpiredAction);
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
        require(record.source == SourceKind::PostJoin && !record.prior_restriction);
        if (record.policy.failure_action == FailureAction::Remove) {
            require(record.removal_until >= now + 60 && record.removal_until <= now + 300,
                    ErrorCode::ExpiredAction);
        } else {
            require(!record.removal_until, ErrorCode::InvalidState);
        }
        return data::BanChatMember{chat, user, record.removal_until};
    case Operation::Unban:
        require(record.source == SourceKind::PostJoin && record.removal_verified
                && record.removal_until > now, ErrorCode::StoragePermissionDenied);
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
    record.last_confirmed = operation;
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
        if (now < record.created_at || now >= (record.displayed_at ? record.expires_at : record.delivery_until)) {
            detail::stop_delivery(db, record, now);
            break;
        }
        if (!record.displayed_at) {
            record.displayed_at = now;
            record.expires_at = now + record.policy.timeout;
        }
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
        if (operation == Operation::Approve) {
            auto window = db.window(record.user);
            require(window.start && record.arrival_at <= now, ErrorCode::StorageSerializationFailure);
            window.joined_at = record.arrival_at;
            window.join_update = record.source_update_id;
            window.approved_at = now;
            db.save(record.user, window);
        }
        detail::finish(db, record, operation == Operation::Approve
            ? ChallengeStatus::Approved : (passed ? ChallengeStatus::Trusted : ChallengeStatus::Restored), now);
        break;
    }
    case Operation::Decline:
        detail::finish(db, record, ChallengeStatus::Declined, now);
        break;
    case Operation::Ban:
        record.restricted = false;
        if (record.policy.failure_action == FailureAction::Remove && !record.grant_trust) {
            detail::plan(db, record, ChallengeStatus::UnbanPlanned);
        } else {
            detail::finish(db, record, ChallengeStatus::Banned, now);
        }
        break;
    case Operation::Unban:
        detail::finish(db, record, ChallengeStatus::Removed, now);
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
    detail::hold(db, record, work, now);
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
    db.log(JournalEvent::Rejected, now, record.user, record.id, work.operation);
    if (work.operation == Operation::Restore || work.operation == Operation::Unban) {
        detail::hold(db, record, work, now);
        return;
    }
    db.save(work);
    if (work.operation == Operation::Send || work.operation == Operation::Edit
        || (work.operation == Operation::Ban && record.restricted)) {
        detail::stop_delivery(db, record, now);
    } else {
        detail::finish(db, record, ChallengeStatus::Failed, now);
    }
}

bool exhausted(const Work& work, std::int64_t now)
{
    // An expired pre-dispatch claim can renew the same reserved attempt.
    return (work.attempts >= max_attempts && work.state != OutboxEffectState::ClaimedBeforeDispatch)
        || (work.deadline && work.deadline <= now);
}

void release_attempt(Database& db, Work& work, std::int64_t now)
{
    require(work.attempts != 0, ErrorCode::StorageSerializationFailure);
    --work.attempts;
    work.state = OutboxEffectState::Pending;
    work.lease = 0;
    work.due = now + 1;
    db.save(work);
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
            if (exhausted(*work, now)) {
                reject(db, *work, now);
                return {};
            }
            if (!auxiliary(*work)) {
                auto record = owner(db, *work);
                if (work->operation == Operation::Unban) {
                    if (record.removal_until <= now) {
                        detail::hold(db, record, *work, now);
                        return {};
                    }
                    if (!record.removal_verified) return {};
                }
                if (detail::expire_if_due(db, record, now, false)) return {};
                if (work->operation == Operation::Restore && record.previous_until > now
                    && record.previous_until < now + 60) {
                    return {};
                }
            }
            work->token.value = detail::take(next_storage_revision(work->token.value));
            if (work->state != OutboxEffectState::ClaimedBeforeDispatch) ++work->attempts;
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

Result<OutboxEffectState> NewcomerVerificationService::yield_claim(
    const DeliveryTicket& ticket, std::int64_t now)
{
    return detail::transaction<OutboxEffectState>(m_backend, m_scope, [this, &ticket, now](Database& db) {
        auto work = fenced(db, m_scope, ticket, OutboxEffectState::ClaimedBeforeDispatch, now);
        release_attempt(db, work, now);
        return work.state;
    });
}

Result<AdmittedEffect> NewcomerVerificationService::admit(const DeliveryTicket& ticket, std::int64_t now)
{
    bool reserved = false;
    auto prepare = [this, &ticket, now, &reserved](Database& db) {
        auto work = fenced(db, m_scope, ticket, OutboxEffectState::ClaimedBeforeDispatch, now);
        require(!work.deadline || work.deadline > now, ErrorCode::ExpiredAction);
        data::Request request;
        if (work.operation == Operation::Answer) {
            request = data::AnswerCallbackQuery{work.query, work.notification};
        } else {
            const auto record = owner(db, work);
            const auto policy = db.policy();
            const bool cleanup = work.operation == Operation::Restore || work.operation == Operation::Unban
                || work.operation == Operation::Delete;
            require(policy && (cleanup || (policy->enabled && !policy->dry_run
                    && record.policy.revision == policy->revision)),
                    ErrorCode::StoragePermissionDenied);
            request = render(record, work.operation, m_renderer, now);
            db.log(JournalEvent::Admitted, now, record.user, record.id, work.operation);
        }
        work.state = OutboxEffectState::DispatchAdmitted;
        work.lease = now + lease_seconds;
        db.save(work);
        if (!auxiliary(work)) {
            // Register before publishing the admission. No local mutex spans
            // writer acquisition, storage commit, HTTP or user code.
            std::lock_guard<std::mutex> lock(m_repository.m_dispatch_mutex);
            reserved = m_repository.m_dispatches.emplace(work.id, VerificationRepository::Admission{
                work.token, work.revision, work.operation}).second;
            require(reserved, ErrorCode::StorageStaleClaim);
        }
        return AdmittedEffect{{work.id, work.token, work.revision, m_scope, work.operation}, std::move(request)};
    };
    auto cancel = [&] {
        if (!reserved) return;
        std::lock_guard<std::mutex> lock(m_repository.m_dispatch_mutex);
        m_repository.m_dispatches.erase(ticket.id);
    };
    try {
        auto result = detail::transaction<AdmittedEffect>(m_backend, m_scope, prepare);
        if (!result) cancel(); // no authorized external call, including an unknown commit
        return result;
    } catch (...) {
        cancel();
        throw;
    }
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
        detail::finish(db, record, ChallengeStatus::Overridden, now);
        return Decision{Disposition::Overridden, record.id};
    });
}

Result<OutboxEffectState> NewcomerVerificationService::complete(
    const DeliveryTicket& ticket, DeliveryEvidence evidence, std::int64_t now)
{
    // Transport has returned, even if an intervening retirement invalidated
    // the durable ticket. Never release a different generation's dispatch.
    if (detail::same(ticket.scope, m_scope)) {
        std::lock_guard<std::mutex> lock(m_repository.m_dispatch_mutex);
        auto& pending = m_repository.m_dispatches;
        const auto it = pending.find(ticket.id);
        if (it != pending.end() && it->second.token == ticket.token
            && it->second.revision == ticket.revision && it->second.operation == ticket.operation) {
            pending.erase(it);
        }
    }
    return detail::transaction<OutboxEffectState>(m_backend, m_scope, [this, &ticket, evidence, now](Database& db) {
        auto work = fenced(db, m_scope, ticket, OutboxEffectState::DispatchAdmitted, now);
        if (evidence.outcome == DeliveryOutcome::NotStarted) {
            release_attempt(db, work, now);
        } else if (evidence.outcome == DeliveryOutcome::Retryable) {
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
        auto inspect = [now, &db, &result](const std::string& id, std::optional<Work> work) {
            if (!work) {
                return;
            }
            if (delivery_eligibility(work->state, work->due <= now, now < work->lease)
                    == DeliveryEligibility::Quarantine) {
                quarantine(db, *work, now);
                ++result.uncertain;
            } else if (ready(*work, now)) {
                if (exhausted(*work, now)) {
                    reject(db, *work, now);
                } else {
                    result.ready.push_back(id);
                }
            }
        };
        for (const auto& id : db.auxiliary('!', limit)) {
            inspect(id, db.work(id));
        }
        const auto& active = db.active();
        const auto policy = db.policy();
        auto it = active.users.upper_bound(after_user);
        while (it != active.users.end() && result.examined < limit) {
            auto record = db.challenge(it->second);
            require(it->first == record.user.value, ErrorCode::StorageSerializationFailure);
            result.next_user = it->first;
            ++result.examined;
            ++it; // The current reservation may be retired by the transition.
            auto work = db.work(record.id);
            const bool disabled = !policy || !policy->enabled || policy->dry_run
                || policy->revision != record.policy.revision;
            if ((!work || !detail::in_flight(*work))
                && detail::expire_if_due(db, record, now, disabled)) {
                ++result.expired;
                work = db.work(record.id);
            }
            if (record.status == ChallengeStatus::UnbanPlanned && work && !detail::in_flight(*work)) {
                if (record.removal_until <= now) {
                    detail::hold(db, record, *work, now);
                    continue;
                }
                if (!record.removal_verified) continue;
            }
            inspect(record.id, std::move(work));
        }
        if (it == active.users.end()) {
            result.next_user = 0;
        }
        for (const auto& id : db.auxiliary('#', limit)) {
            inspect(id, db.work(id));
        }
        db.prune(now, (std::min)(limit, std::size_t{8}));
        return result;
    });
}

} // namespace imtg::moderation
