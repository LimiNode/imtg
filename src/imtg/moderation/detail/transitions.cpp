#include <imtg/moderation.hpp>

#include "Database.hpp"
#include "transitions.hpp"

#include <algorithm>

namespace imtg::moderation::detail {

std::optional<Operation> operation_for(ChallengeStatus status)
{
    switch (status) {
    case ChallengeStatus::RestrictionPlanned: return Operation::Restrict;
    case ChallengeStatus::ChallengePlanned: return Operation::Send;
    case ChallengeStatus::KeyboardPlanned: return Operation::Edit;
    case ChallengeStatus::ApprovalPlanned: return Operation::Approve;
    case ChallengeStatus::DeclinePlanned: return Operation::Decline;
    case ChallengeStatus::ReleasePlanned: return Operation::Restore;
    case ChallengeStatus::SanctionPlanned: return Operation::Ban;
    case ChallengeStatus::UnbanPlanned: return Operation::Unban;
    default: return {};
    }
}

bool in_flight(const Work& work) noexcept
{
    return work.state == OutboxEffectState::DispatchAdmitted
        || work.state == OutboxEffectState::UnknownOutcome;
}

void plan(Database& db, NewcomerChallengeRecord& record, ChallengeStatus status)
{
    record.status = status;
    db.save(record);
    const auto previous = db.work(record.id);
    require(!previous || !in_flight(*previous), ErrorCode::StorageStaleClaim);
    Work next;
    next.id = record.id;
    next.operation = operation_for(status).value();
    next.challenge_revision = record.revision;
    if (previous) {
        next.revision = previous->revision;
        next.token = previous->token;
    }
    db.save(next);
}

void finish(Database& db, NewcomerChallengeRecord& record, ChallengeStatus status,
            std::int64_t now, bool cleanup)
{
    auto& active = db.active();
    const auto found = active.users.find(record.user.value);
    require(found != active.users.end() && found->second == record.id, ErrorCode::StorageConflict);
    active.users.erase(found);
    db.changed();
    record.status = status;
    record.finished_at = (std::max)(now, record.created_at);
    db.save(record);
    if (cleanup && record.message_id) {
        Work work;
        work.id = "#" + record.id;
        work.operation = Operation::Delete;
        work.challenge_revision = record.revision;
        work.deadline = record.created_at + 86400;
        if (now < work.deadline) (void)db.enqueue(work);
    }
}

void stop_delivery(Database& db, NewcomerChallengeRecord& record, std::int64_t now)
{
    record.grant_trust = false;
    db.log(JournalEvent::Undelivered, now, record.user, record.id);
    if (record.restricted) {
        plan(db, record, ChallengeStatus::ReleasePlanned);
    } else {
        finish(db, record, ChallengeStatus::Undelivered, now);
    }
}

void fail_challenge(Database& db, NewcomerChallengeRecord& record, std::int64_t now,
                    JournalEvent event)
{
    require(record.status == ChallengeStatus::AwaitingInput && record.displayed_at > 0);
    db.log(event, now, record.user, record.id);
    if (record.prior_restriction) {
        // Never replace a previous administrator sanction with our own ban.
        plan(db, record, ChallengeStatus::ReleasePlanned);
        return;
    }
    if (record.source == SourceKind::PostJoin && record.policy.failure_action == FailureAction::Remove) {
        record.removal_until = now + 300;
    }
    plan(db, record, record.source == SourceKind::JoinRequest
            ? ChallengeStatus::DeclinePlanned : ChallengeStatus::SanctionPlanned);
}

void hold(Database& db, NewcomerChallengeRecord& record, Work& work, std::int64_t now)
{
    const bool unknown = in_flight(work);
    work.state = unknown ? OutboxEffectState::UnknownOutcome : OutboxEffectState::Failed;
    record.status = unknown ? ChallengeStatus::UnknownOutcome : ChallengeStatus::ReviewRequired;
    record.grant_trust = false;
    db.save(record);
    work.challenge_revision = record.revision;
    db.save(work);
    db.increment(&ModerationCounters::manual_reviews);
    db.log(unknown ? JournalEvent::UnknownOutcome : JournalEvent::ReviewRequired,
           now, record.user, record.id, work.operation);
}

bool retire(Database& db, NewcomerChallengeRecord& record, std::int64_t now,
            bool observed_departure)
{
    auto work = db.work(record.id);
    // Do not repurpose the old slot when the remote effect is still uncertain.
    if (work && (in_flight(*work) || record.status == ChallengeStatus::ReviewRequired
                 || record.status == ChallengeStatus::UnbanPlanned
                 || (record.restricted && !observed_departure))) {
        if (!record.obsolete) {
            record.obsolete = true;
            hold(db, record, *work, now);
        }
        return false;
    }
    if (work) {
        work->state = OutboxEffectState::Superseded;
        db.save(*work);
    }
    record.obsolete = true;
    record.grant_trust = false;
    db.log(JournalEvent::Departed, now, record.user, record.id);
    finish(db, record, ChallengeStatus::Departed, now);
    return true;
}

void grant(Database& db, const ModerationPolicyRecord& policy, UserId user,
           std::int64_t now, bool trusted, bool administrative, ChallengeType type)
{
    const auto previous = db.trust(user);
    db.save(NewcomerTrustRecord{policy.scope, user, trusted, now,
        now + (trusted ? policy.trust_ttl : 0), type, administrative,
        previous ? previous->revision : 0});
}

} // namespace imtg::moderation::detail
