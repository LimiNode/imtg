#include <imtg/moderation.hpp>

#include "detail/Database.hpp"
#include "detail/Puzzle.hpp"
#include "detail/Transitions.hpp"

#include <algorithm>
#include <limits>
#include <utility>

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

void finish(Database& db, NewcomerChallengeRecord& record, ChallengeStatus status, bool cleanup)
{
    auto active = db.active();
    const auto found = active.users.find(record.user.value);
    require(found != active.users.end() && found->second == record.id, ErrorCode::StorageConflict);
    active.users.erase(found);
    db.save(active);
    record.status = status;
    db.save(record);
    if (cleanup && record.message_id) {
        Work work;
        work.id = "#" + record.id;
        work.operation = Operation::Delete;
        work.challenge_revision = record.revision;
        work.deadline = record.created_at + 86400;
        db.save(work);
    }
}

void fail_challenge(Database& db, NewcomerChallengeRecord& record, std::int64_t now,
                    JournalEvent event)
{
    db.log(event, now, record.user, record.id);
    plan(db, record, record.source == SourceKind::JoinRequest
            ? ChallengeStatus::DeclinePlanned : ChallengeStatus::SanctionPlanned);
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

namespace imtg::moderation {
namespace {

using detail::Database;
using detail::require;
using detail::Work;

bool authorized(const Administrator& admin, Scope scope)
{
    return detail::same(admin.scope, scope) && admin.member.user.id.value
        && !admin.member.user.is_bot && admin.member.is_admin()
        && admin.member.can_restrict_members && admin.member.can_invite_users;
}

bool accepts(const ModerationPolicyRecord& policy, SourceKind source)
{
    return policy.enabled && (policy.verification_mode == VerificationMode::Both
        || (source == SourceKind::JoinRequest && policy.verification_mode == VerificationMode::JoinRequest)
        || (source == SourceKind::PostJoin && policy.verification_mode == VerificationMode::PostJoin));
}

bool eligible_for_expiry(ChallengeStatus status)
{
    return status == ChallengeStatus::AwaitingInput || status == ChallengeStatus::KeyboardPlanned
        || status == ChallengeStatus::ChallengePlanned || status == ChallengeStatus::RestrictionPlanned;
}

} // namespace

NewcomerVerificationService::NewcomerVerificationService(
    VerificationRepository& repository, IRandomSource& random, const ChallengeRenderer& renderer)
    : m_backend(repository.m_backend), m_scope(repository.m_scope), m_random(random), m_renderer(renderer)
{
}

Result<Decision> NewcomerVerificationService::configure(const ModerationPolicyRecord& policy,
                                                        const Administrator& admin,
                                                        std::int64_t now)
{
    return detail::transaction<Decision>(m_backend, m_scope, [this, &policy, &admin, now](Database& db) {
        detail::check_time(now);
        require(detail::same(policy.scope, m_scope) && detail::valid_policy(policy));
        const auto previous = db.policy();
        if (admin.update_id == 0) {
            require(!previous && !policy.revision, ErrorCode::StoragePermissionDenied);
        } else {
            require(authorized(admin, m_scope), ErrorCode::StoragePermissionDenied);
            if (db.seen(admin.update_id, {})) {
                return Decision{Disposition::Duplicate};
            }
            db.remember(admin.update_id, {});
        }
        require(policy.revision == (previous ? previous->revision : 0), ErrorCode::StorageConflict);
        db.save(policy);
        db.log(JournalEvent::PolicyChanged, now, {}, {}, {}, admin.member.user.id);
        return Decision{Disposition::Planned};
    });
}

Result<Decision> NewcomerVerificationService::arrive(const Arrival& arrival, std::int64_t now)
{
    detail::Entropy entropy;
    if (!m_random.fill(entropy.bytes.data(), entropy.bytes.size())) {
        return Error{ErrorCode::InvalidState, "guardian entropy unavailable"};
    }
    return detail::transaction<Decision>(m_backend, m_scope,
        [this, &arrival, now, &entropy](Database& db) {
            detail::check_time(now);
            const auto user = arrival.user.id;
            const bool request = arrival.source == SourceKind::JoinRequest;
            require(arrival.chat.id == m_scope.chat && user.value && arrival.update_id > 0
                    && arrival.date > 0 && arrival.date <= now
                    && (request || arrival.source == SourceKind::PostJoin)
                    && (request ? arrival.contact.value > 0 : arrival.contact == m_scope.chat));
            if (db.seen(arrival.update_id, user)) {
                return Decision{Disposition::Duplicate};
            }
            const auto current = db.policy();
            if (!current || !accepts(*current, arrival.source)) {
                return Decision{Disposition::Ignored};
            }
            const auto& policy = *current;
            if ((request && now >= arrival.date + 300) || (!request && now >= arrival.date + policy.timeout)) {
                return Decision{Disposition::Expired};
            }
            if (policy.dry_run) {
                db.remember(arrival.update_id, user);
                db.log(JournalEvent::DryRun, now, user);
                return Decision{Disposition::DryRun};
            }
            const auto& bot = arrival.bot;
            const auto& subject = arrival.subject;
            if (bot.user.id.value != m_scope.bot.value || !bot.user.is_bot || !bot.is_admin()
                || (request ? !bot.can_invite_users
                            : !bot.can_restrict_members || arrival.chat.type != telegram::data::ChatType::Supergroup)) {
                db.remember(arrival.update_id, user);
                db.log(JournalEvent::MissingRights, now, user);
                return Decision{Disposition::MissingRights};
            }
            require(subject.user.id == user && arrival.user.is_bot == subject.user.is_bot);
            if (subject.is_admin()) {
                return Decision{policy.admin_bypass ? Disposition::Ignored : Disposition::MissingRights};
            }
            if (request == subject.is_member || subject.status == telegram::data::MemberStatus::Kicked
                || (arrival.user.is_bot && policy.bot_account_policy == BotAccountPolicy::Ignore)) {
                return Decision{Disposition::Ignored};
            }

            auto active = db.active();
            const auto prior = active.users.find(user.value);
            if (prior != active.users.end()) {
                // A second source can replay after this reservation is released.
                db.remember(arrival.update_id, user);
                return Decision{Disposition::Duplicate, prior->second};
            }
            const auto trust = db.trust(user);
            const bool trusted = !arrival.user.is_bot && trust && trust->trusted
                && trust->passed_at <= now && now < trust->expires_at;
            if (trusted && !request) {
                db.remember(arrival.update_id, user);
                return Decision{Disposition::Trusted};
            }
            if (active.users.size() >= policy.max_active_challenges) {
                return Decision{Disposition::AtCapacity};
            }
            auto window = db.window(user);
            if (!window.start || now - window.start >= policy.window_seconds) {
                window.start = now;
                window.count = 0;
            }
            if (window.count >= policy.max_challenges_per_user_window) {
                return Decision{Disposition::RateLimited};
            }
            NewcomerChallengeRecord record;
            record.policy = policy;
            record.user = user;
            record.source = arrival.source;
            record.source_update_id = arrival.update_id;
            record.created_at = now;
            record.expires_at = (std::min)(now + policy.timeout,
                arrival.date + (request ? 300 : static_cast<std::int64_t>(policy.timeout)));
            record.message_chat_id = arrival.contact;
            record.id = entropy.id();
            record.puzzle = detail::generate(policy.enabled_challenge_types, policy.locale, entropy.seed());
            if (!request) {
                const bool restricted = subject.status == telegram::data::MemberStatus::Restricted;
                if (restricted && (subject.until_date < 0 || subject.until_date > now + 365 * 86400)) {
                    return Decision{Disposition::Ignored};
                }
                record.previous_permissions = restricted ? subject.permissions
                    : telegram::data::ChatPermissions::unrestricted();
                record.previous_until = restricted ? subject.until_date : 0;
                record.restriction_until = restricted && !subject.until_date
                    ? 0 : (std::max)(record.previous_until, record.expires_at + 120);
            }
            ++window.count;
            db.save(user, window);
            db.remember(arrival.update_id, user);
            active.users.emplace(user.value, record.id);
            db.save(active);
            auto status = request ? ChallengeStatus::ChallengePlanned : ChallengeStatus::RestrictionPlanned;
            if (arrival.user.is_bot) {
                status = request ? ChallengeStatus::DeclinePlanned : ChallengeStatus::SanctionPlanned;
            } else if (trusted) {
                status = ChallengeStatus::ApprovalPlanned;
            }
            detail::plan(db, record, status);
            db.log(JournalEvent::Created, now, user, record.id);
            return Decision{trusted ? Disposition::Trusted : Disposition::Planned, record.id};
        });
}

Result<Decision> NewcomerVerificationService::callback(
    std::int64_t update_id, const telegram::data::CallbackQuery& query, std::int64_t now)
{
    detail::Entropy entropy;
    const bool random_ready = m_random.fill(entropy.bytes.data(), entropy.bytes.size());
    return detail::transaction<Decision>(m_backend, m_scope,
        [this, update_id, &query, now, &entropy, random_ready](Database& db) {
            detail::check_time(now);
            require(!query.id.empty() && query.id.size() <= 256 && query.from.id.value && update_id > 0);
            Work answer;
            answer.id = "!" + std::to_string(update_id);
            if (db.seen(update_id, {})) {
                return Decision{Disposition::Duplicate, {}, answer.id};
            }
            db.remember(update_id, {});
            answer.operation = Operation::Answer;
            answer.query = query.id;
            answer.deadline = now + 12;
            auto respond = [&answer, &db](Disposition disposition, const std::string& id = {}) {
                db.save(answer);
                return Decision{disposition, id, answer.id};
            };
            const auto& data = query.data;
            if (data.size() != 64 || data.compare(0, 2, "G1") != 0 || !query.message
                || !query.message->date || !query.inline_message_id.empty() || !query.game_short_name.empty()
                || !detail::valid_id(std::string_view(data).substr(2, 24))) {
                return respond(Disposition::Invalid);
            }
            auto current = db.find(data.substr(2, 24));
            if (!current) {
                return respond(Disposition::Invalid);
            }
            auto& record = *current;
            if (!(query.from.id == record.user)) {
                answer.notification = record.policy.locale == Locale::Russian
                    ? "Это проверка другого пользователя" : "This challenge belongs to another user";
                return respond(Disposition::Foreign);
            }
            if (!(query.message->chat.id == record.message_chat_id)
                || query.message->message_id != record.message_id || query.from.is_bot) {
                return respond(Disposition::Invalid);
            }

            if (record.status != ChallengeStatus::AwaitingInput) {
                return respond(Disposition::Stale);
            }
            if (now >= record.expires_at || now < record.created_at) {
                return respond(Disposition::Expired);
            }
            const auto position = m_renderer.choice(record, data);
            const auto policy = db.policy();
            if (!position || !random_ready || !policy || !policy->enabled || policy->dry_run
                || policy->revision != record.policy.revision) {
                return respond(Disposition::Invalid);
            }
            auto& puzzle = record.puzzle;
            require(puzzle.progress < puzzle.expected_sequence.size(), ErrorCode::StorageSerializationFailure);
            if (puzzle.permutation[*position] == puzzle.expected_sequence[puzzle.progress]) {
                ++puzzle.progress;
                detail::rearrange(puzzle, entropy.seed());
            } else {
                ++puzzle.attempts;
                if (record.policy.reset_policy == ResetPolicy::Restart) {
                    puzzle.progress = 0;
                }
            }
            require(puzzle.generation < (std::numeric_limits<std::uint16_t>::max)(),
                    ErrorCode::StorageRevisionExhausted);
            ++puzzle.generation;
            if (puzzle.progress == puzzle.expected_sequence.size()) {
                record.grant_trust = true;
                detail::plan(db, record, record.source == SourceKind::JoinRequest
                    ? ChallengeStatus::ApprovalPlanned : ChallengeStatus::ReleasePlanned);
                db.log(JournalEvent::Passed, now, record.user, record.id);
                return respond(Disposition::Passed, record.id);
            }
            if (puzzle.attempts >= record.policy.max_attempts) {
                detail::fail_challenge(db, record, now, JournalEvent::Failed);
                return respond(Disposition::Failed, record.id);
            }
            detail::plan(db, record, ChallengeStatus::KeyboardPlanned);
            return respond(Disposition::Progress, record.id);
        });
}

Result<Decision> NewcomerVerificationService::set_trust(
    UserId user, bool grant, const Administrator& admin, std::int64_t now)
{
    return detail::transaction<Decision>(m_backend, m_scope, [this, user, grant, &admin, now](Database& db) {
        detail::check_time(now);
        require(user.value && admin.update_id > 0 && authorized(admin, m_scope),
                ErrorCode::StoragePermissionDenied);
        if (db.seen(admin.update_id, {})) {
            return Decision{Disposition::Duplicate};
        }
        const auto policy = db.policy();
        require(policy && (!grant || policy->trust_ttl), ErrorCode::InvalidState);
        const auto active = db.active();
        const auto prior = active.users.find(user.value);
        Decision result{Disposition::Overridden};
        if (prior != active.users.end()) {
            auto record = db.challenge(prior->second);
            require(record.user == user, ErrorCode::StorageSerializationFailure);
            result.challenge_id = record.id;
            auto work = db.work(record.id);
            require(!work || !detail::in_flight(*work), ErrorCode::StorageStaleClaim);
            if (work) {
                work->state = OutboxEffectState::Superseded;
                db.save(*work);
            }
            record.grant_trust = false;
            if (record.status == ChallengeStatus::UnbanPlanned) {
                detail::plan(db, record, ChallengeStatus::UnbanPlanned);
            } else if (record.source == SourceKind::PostJoin && record.restricted) {
                detail::plan(db, record, ChallengeStatus::ReleasePlanned);
            } else if (grant && record.source == SourceKind::JoinRequest && policy->enabled
                       && !policy->dry_run && policy->revision == record.policy.revision) {
                detail::plan(db, record, ChallengeStatus::ApprovalPlanned);
            } else {
                detail::finish(db, record, ChallengeStatus::Overridden);
            }
        }
        db.remember(admin.update_id, {});
        detail::grant(db, *policy, user, now, grant, true, ChallengeType::Digits);
        db.log(JournalEvent::AdminOverride, now, user, result.challenge_id, {}, admin.member.user.id);
        return result;
    });
}

bool detail::expire_if_due(Database& db, NewcomerChallengeRecord& record,
                           std::int64_t now, bool disabled)
{
    const bool due = now >= record.expires_at && eligible_for_expiry(record.status);
    if (!due && !disabled) {
        return false;
    }
    const auto work = db.work(record.id);
    if ((work && in_flight(*work)) || record.status == ChallengeStatus::ReleasePlanned
        || record.status == ChallengeStatus::UnbanPlanned) {
        return false;
    }
    if (disabled || record.status == ChallengeStatus::RestrictionPlanned
        || (record.source == SourceKind::PostJoin && record.status != ChallengeStatus::AwaitingInput)) {
        if (work) {
            auto cancelled = *work;
            cancelled.state = OutboxEffectState::Superseded;
            db.save(cancelled);
        }
        db.log(JournalEvent::Expired, now, record.user, record.id);
        if (record.source == SourceKind::PostJoin && record.restricted) {
            record.grant_trust = false;
            plan(db, record, ChallengeStatus::ReleasePlanned);
        } else {
            finish(db, record, ChallengeStatus::Failed);
        }
    } else {
        fail_challenge(db, record, now, JournalEvent::Expired);
    }
    return true;
}

Result<Decision> NewcomerVerificationService::expire(
    std::string_view id, StorageRevision revision, std::int64_t now)
{
    return detail::transaction<Decision>(m_backend, m_scope, [id, revision, now](Database& db) {
        detail::check_time(now);
        auto record = db.challenge(id);
        require(record.revision == revision, ErrorCode::StorageConflict);
        const auto policy = db.policy();
        if (!eligible_for_expiry(record.status) || !detail::expire_if_due(db, record, now,
            !policy || !policy->enabled || policy->dry_run || policy->revision != record.policy.revision)) {
            return Decision{Disposition::Ignored};
        }
        return Decision{Disposition::Expired, record.id};
    });
}

} // namespace imtg::moderation
