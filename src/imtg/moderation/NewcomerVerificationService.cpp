#include <imtg/moderation.hpp>

#include "detail/Database.hpp"
#include "detail/puzzle.hpp"
#include "detail/transitions.hpp"

#include <algorithm>
#include <limits>
#include <utility>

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
    : m_repository(repository), m_backend(repository.m_backend), m_scope(repository.m_scope),
      m_random(random), m_renderer(renderer)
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
            if (!db.consume(admin.update_id, {}, now)) return Decision{Disposition::Duplicate};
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
            if (!db.consume(arrival.update_id, user, now)) return Decision{Disposition::Duplicate};

            // A confirmed approval covers one entry, never a reusable trust grant.
            // The first notice replaces the request fence with the observed join.
            auto window = db.window(user);
            auto& active = db.active();
            const auto prior = active.users.find(user.value);
            if (window.approved_at) {
                if (arrival.date < window.joined_at
                    || (arrival.date == window.joined_at && arrival.update_id <= window.join_update)) {
                    return Decision{Disposition::Stale};
                }
                const bool paired = !request && arrival.date <= window.approved_at + 240;
                window.approved_at = 0;
                window.joined_at = paired ? arrival.date : 0;
                window.join_update = paired ? arrival.update_id : 0;
                db.save(user, window);
                if (paired) return Decision{Disposition::Duplicate};
                window = db.window(user);
            }
            if (!request && prior == active.users.end() && window.joined_at >= arrival.date) {
                return Decision{window.joined_at == arrival.date ? Disposition::Duplicate : Disposition::Stale};
            }
            if (prior != active.users.end()) {
                auto previous = db.challenge(prior->second);
                require(previous.user == user, ErrorCode::StorageSerializationFailure);
                if (!request && previous.source == SourceKind::JoinRequest && window.joined_at >= arrival.date) {
                    return Decision{Disposition::Stale};
                }
                if (arrival.date < previous.arrival_at
                    || (arrival.date == previous.arrival_at && arrival.update_id < previous.source_update_id)) {
                    return Decision{Disposition::Stale};
                }
                if (!request && previous.source == arrival.source && arrival.date == previous.arrival_at
                    && !previous.obsolete) {
                    return Decision{Disposition::Duplicate, previous.id};
                }
                // A distinct request update is not another signal of a completed join.
                // A post-join event while a request is live can be manual approval.
                const bool accepted = !request && previous.source == SourceKind::JoinRequest;
                if (!detail::retire(db, previous, now, false)) {
                    return Decision{Disposition::ManualReview, previous.id, {}, true};
                }
                if (accepted) {
                    require(window.start != 0, ErrorCode::StorageSerializationFailure);
                    window.joined_at = arrival.date;
                    window.join_update = arrival.update_id;
                    db.save(user, window);
                    return Decision{Disposition::Overridden, previous.id};
                }
            }
            const auto current = db.policy();
            if (!current || !accepts(*current, arrival.source)) return Decision{Disposition::Ignored};
            const auto& policy = *current;
            const auto delivery_until = arrival.date + (request
                ? (std::min)(policy.delivery_timeout, 300U - policy.timeout) : policy.delivery_timeout);
            if (now >= delivery_until) return Decision{Disposition::Expired};
            if (policy.dry_run) {
                db.log(JournalEvent::DryRun, now, user);
                return Decision{Disposition::DryRun};
            }
            auto overloaded = [&db, &policy, request, now, user](Disposition why) {
                db.increment(why == Disposition::AtCapacity ? &ModerationCounters::at_capacity
                                                          : &ModerationCounters::rate_limited);
                if (!request) db.increment(&ModerationCounters::unprotected);
                const bool escalate = policy.overload == OverloadPolicy::ManualReview;
                if (escalate) {
                    db.increment(&ModerationCounters::manual_reviews);
                    db.log(JournalEvent::ManualReview, now, user);
                }
                return Decision{why, {}, {}, escalate};
            };
            if (arrival.preflight_limited) return overloaded(Disposition::AtCapacity);
            const auto& bot = arrival.bot;
            const auto& subject = arrival.subject;
            if (bot.user.id.value != m_scope.bot.value || !bot.user.is_bot || !bot.is_admin()
                || (request ? !bot.can_invite_users
                            : !bot.can_restrict_members || arrival.chat.type != telegram::data::ChatType::Supergroup)) {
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

            const auto trust = db.trust(user);
            const bool trusted = !arrival.user.is_bot && trust && trust->trusted
                && trust->passed_at <= now && now < trust->expires_at;
            if (trusted && !request) {
                return Decision{Disposition::Trusted};
            }
            if (active.users.size() >= policy.max_active_challenges) return overloaded(Disposition::AtCapacity);
            if (!window.start || now >= window.expires) {
                window.start = now;
                window.expires = now + policy.window_seconds;
                window.count = 0;
            }
            if (window.count >= policy.max_challenges_per_user_window) return overloaded(Disposition::RateLimited);
            NewcomerChallengeRecord record;
            record.policy = policy;
            record.user = user;
            record.source = arrival.source;
            record.source_update_id = arrival.update_id;
            record.created_at = now;
            record.arrival_at = arrival.date;
            record.delivery_until = delivery_until;
            record.contact_until = request ? arrival.date + 300 : 0;
            record.message_chat_id = arrival.contact;
            record.id = entropy.id();
            record.puzzle = detail::generate(policy.enabled_challenge_types, policy.locale, entropy.seed());
            if (!request) {
                const bool restricted = subject.status == telegram::data::MemberStatus::Restricted;
                if (restricted && (subject.until_date < 0 || subject.until_date > now + 365 * 86400)) {
                    return Decision{Disposition::Ignored};
                }
                record.prior_restriction = restricted;
                record.previous_permissions = restricted ? subject.permissions
                    : telegram::data::ChatPermissions::unrestricted();
                record.previous_until = restricted ? subject.until_date : 0;
                record.restriction_until = restricted && !subject.until_date
                    ? 0 : (std::max)(record.previous_until, delivery_until + policy.timeout + 120);
            }
            ++window.count;
            db.save(user, window);
            active.users.emplace(user.value, record.id);
            db.changed();
            auto status = request ? ChallengeStatus::ChallengePlanned : ChallengeStatus::RestrictionPlanned;
            if (arrival.user.is_bot) {
                if (!request && record.prior_restriction) {
                    active.users.erase(user.value);
                    return Decision{Disposition::Ignored};
                }
                if (!request && policy.failure_action == FailureAction::Remove) record.removal_until = now + 300;
                status = request ? ChallengeStatus::DeclinePlanned : ChallengeStatus::SanctionPlanned;
            } else if (trusted) {
                status = ChallengeStatus::ApprovalPlanned;
            }
            detail::plan(db, record, status);
            db.log(JournalEvent::Created, now, user, record.id);
            return Decision{trusted ? Disposition::Trusted : Disposition::Planned, record.id};
        });
}

Result<Decision> NewcomerVerificationService::skip(
    std::int64_t update_id, UserId user, std::int64_t now)
{
    return detail::transaction<Decision>(m_backend, m_scope, [=](Database& db) {
        return Decision{db.consume(update_id, user, now) ? Disposition::Ignored : Disposition::Duplicate};
    });
}

Result<Decision> NewcomerVerificationService::depart(std::int64_t update_id, ChatId chat,
    const telegram::data::ChatMember& member, UserId actor, std::int64_t date, std::int64_t now)
{
    return detail::transaction<Decision>(m_backend, m_scope, [=, &member](Database& db) {
        const auto user = member.user.id;
        require(chat == m_scope.chat && user.value && date > 0 && date <= now && !member.is_member);
        if (!db.consume(update_id, user, now)) return Decision{Disposition::Duplicate};
        auto window = db.window(user);
        if (window.joined_at && (date > window.joined_at
            || (date == window.joined_at && update_id > window.join_update))) {
            window.joined_at = window.join_update = window.approved_at = 0;
            db.save(user, window);
        }
        const auto& active = db.active().users;
        const auto it = active.find(user.value);
        if (it == active.end()) return Decision{Disposition::Ignored};
        auto record = db.challenge(it->second);
        require(record.user == user, ErrorCode::StorageSerializationFailure);
        if (date < record.arrival_at || (date == record.arrival_at && update_id <= record.source_update_id)) {
            return Decision{Disposition::Stale};
        }
        // A service message does not identify who issued a ban. Wait for
        // authenticated chat_member evidence or a local operator.
        if (record.status == ChallengeStatus::UnbanPlanned) {
            if (member.status == telegram::data::MemberStatus::Left && !actor.value) {
                return Decision{Disposition::Ignored, record.id};
            }
            if (actor.value == m_scope.bot.value && member.status == telegram::data::MemberStatus::Kicked
                && record.removal_until == member.until_date && date >= record.removal_until - 300) {
                auto work = db.work(record.id);
                require(work && work->operation == Operation::Unban, ErrorCode::StorageSerializationFailure);
                if (!record.removal_verified && !detail::in_flight(*work)) {
                    record.removal_verified = true;
                    db.save(record);
                    work->challenge_revision = record.revision;
                    db.save(*work);
                }
                return Decision{Disposition::Planned, record.id};
            }
        }
        if (!detail::retire(db, record, now, true)) {
            return Decision{Disposition::ManualReview, record.id, {}, true};
        }
        return Decision{Disposition::Departed, record.id};
    });
}

Result<Decision> NewcomerVerificationService::resolve(
    VerificationRepository& repository, const RecoveryEntry& expected, RecoveryAction action, UserId operator_id,
    std::uint64_t evidence, std::int64_t now)
{
    const auto scope = repository.scope();
    return detail::transaction<Decision>(repository.m_backend, scope, [=, &expected, &repository](Database& db) {
        detail::check_time(now);
        require(operator_id.value && evidence && detail::same(expected.challenge.policy.scope, scope),
                ErrorCode::StoragePermissionDenied);
        auto record = db.challenge(expected.challenge.id);
        auto work = db.work(record.id);
        require(work && expected.challenge.user == record.user && record.revision == expected.challenge.revision
            && work->revision == expected.work_revision && work->token == expected.token
            && work->operation == expected.operation && work->state != OutboxEffectState::DispatchAdmitted
            && (record.status == ChallengeStatus::UnknownOutcome || record.status == ChallengeStatus::ReviewRequired
                || record.status == ChallengeStatus::ReleasePlanned || record.status == ChallengeStatus::UnbanPlanned),
            ErrorCode::StorageStaleClaim);
        db.validate_recovery(record, *work);
        {
            std::lock_guard<std::mutex> lock(repository.m_dispatch_mutex);
            require(!repository.m_dispatches.count(record.id), ErrorCode::StorageStaleClaim);
        }
        const bool obsolete = action == RecoveryAction::VerifiedObsolete;
        work->state = OutboxEffectState::Superseded;
        db.save(*work);
        record.grant_trust = false;
        db.log(obsolete ? JournalEvent::VerifiedObsolete : JournalEvent::VerifiedCleanup,
               now, record.user, record.id, work->operation, operator_id, evidence);
        if (obsolete) {
            record.obsolete = true;
            detail::finish(db, record, ChallengeStatus::Overridden, now);
            return Decision{Disposition::Overridden, record.id};
        }
        require(!record.obsolete && record.source == SourceKind::PostJoin,
                ErrorCode::StoragePermissionDenied);
        if (action == RecoveryAction::VerifiedRestriction) {
            require((record.restricted || work->operation == Operation::Restrict)
                && work->operation != Operation::Unban && (!record.restriction_until || now < record.restriction_until),
                ErrorCode::StoragePermissionDenied);
            record.restricted = true;
            detail::plan(db, record, ChallengeStatus::ReleasePlanned);
        } else {
            require(action == RecoveryAction::VerifiedRemoval && record.removal_until > now
                && record.policy.failure_action == FailureAction::Remove
                && (work->operation == Operation::Unban || work->operation == Operation::Ban),
                ErrorCode::StoragePermissionDenied);
            record.restricted = false;
            record.removal_verified = true;
            detail::plan(db, record, ChallengeStatus::UnbanPlanned);
        }
        return Decision{Disposition::Planned, record.id};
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
            if (!db.consume(update_id, {}, now)) {
                return Decision{Disposition::Duplicate, {}, db.work(answer.id) ? answer.id : std::string{}};
            }
            answer.operation = Operation::Answer;
            answer.query = query.id;
            answer.deadline = now + 12;
            auto respond = [&answer, &db](Disposition disposition, const std::string& id = {}) {
                if (!db.enqueue(answer)) answer.id.clear();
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
            if (now >= record.expires_at || now < record.displayed_at) {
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
            const bool reset = *position == ChallengeRenderer::reset_position;
            if (reset) {
                puzzle.progress = 0;
                db.log(JournalEvent::Reset, now, record.user, record.id);
            } else if (puzzle.permutation[*position] == puzzle.expected_sequence[puzzle.progress]) {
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
                answer.notification = record.policy.locale == Locale::Russian ? "Проверка пройдена" : "Challenge passed";
                record.grant_trust = true;
                detail::plan(db, record, record.source == SourceKind::JoinRequest
                    ? ChallengeStatus::ApprovalPlanned : ChallengeStatus::ReleasePlanned);
                db.log(JournalEvent::Passed, now, record.user, record.id);
                return respond(Disposition::Passed, record.id);
            }
            if (puzzle.attempts >= record.policy.max_attempts) {
                answer.notification = record.policy.locale == Locale::Russian ? "Попытки закончились" : "No attempts left";
                detail::fail_challenge(db, record, now, JournalEvent::Failed);
                return respond(Disposition::Failed, record.id);
            }
            detail::plan(db, record, ChallengeStatus::KeyboardPlanned);
            return respond(reset ? Disposition::Reset : Disposition::Progress, record.id);
        });
}

Result<Decision> NewcomerVerificationService::set_trust(
    UserId user, bool grant, const Administrator& admin, std::int64_t now)
{
    return detail::transaction<Decision>(m_backend, m_scope, [this, user, grant, &admin, now](Database& db) {
        detail::check_time(now);
        require(user.value && admin.update_id > 0 && authorized(admin, m_scope),
                ErrorCode::StoragePermissionDenied);
        if (!db.consume(admin.update_id, {}, now)) {
            return Decision{Disposition::Duplicate};
        }
        const auto policy = db.policy();
        require(policy && (!grant || policy->trust_ttl), ErrorCode::InvalidState);
        const auto& active = db.active();
        const auto prior = active.users.find(user.value);
        Decision result{Disposition::Overridden};
        if (prior != active.users.end()) {
            auto record = db.challenge(prior->second);
            require(record.user == user, ErrorCode::StorageSerializationFailure);
            result.challenge_id = record.id;
            auto work = db.work(record.id);
            require((!work || !detail::in_flight(*work)) && record.status != ChallengeStatus::ReviewRequired
                && !record.obsolete, ErrorCode::StorageStaleClaim);
            record.grant_trust = false;
            if (record.status == ChallengeStatus::UnbanPlanned || record.status == ChallengeStatus::ReleasePlanned) {
                require(work && work->operation == detail::operation_for(record.status),
                        ErrorCode::StorageSerializationFailure);
                // Invalidate preflight without refunding attempts or shortening a server delay.
                db.save(record);
                work->challenge_revision = record.revision;
                if (work->state == OutboxEffectState::ClaimedBeforeDispatch) {
                    work->state = OutboxEffectState::RetryableFailure;
                    work->lease = 0;
                }
                db.save(*work);
            } else {
                if (record.source == SourceKind::PostJoin && record.restricted) {
                    detail::plan(db, record, ChallengeStatus::ReleasePlanned);
                } else if (grant && record.source == SourceKind::JoinRequest && policy->enabled
                           && !policy->dry_run && policy->revision == record.policy.revision) {
                    detail::plan(db, record, ChallengeStatus::ApprovalPlanned);
                } else {
                    if (work) {
                        work->state = OutboxEffectState::Superseded;
                        db.save(*work);
                    }
                    detail::finish(db, record, ChallengeStatus::Overridden, now);
                }
            }
        }
        detail::grant(db, *policy, user, now, grant, true, ChallengeType::Digits);
        db.log(JournalEvent::AdminOverride, now, user, result.challenge_id, {}, admin.member.user.id);
        return result;
    });
}

bool detail::expire_if_due(Database& db, NewcomerChallengeRecord& record,
                           std::int64_t now, bool disabled)
{
    const auto deadline = record.displayed_at ? record.expires_at : record.delivery_until;
    const bool due = now >= deadline && eligible_for_expiry(record.status);
    const bool too_late = record.status == ChallengeStatus::SanctionPlanned && record.removal_until
        && record.removal_until < now + 60;
    if (!due && !disabled && !too_late) return false;
    const auto work = db.work(record.id);
    if ((work && in_flight(*work)) || record.status == ChallengeStatus::ReleasePlanned
        || record.status == ChallengeStatus::UnbanPlanned || record.status == ChallengeStatus::ReviewRequired
        || record.finished_at) return false;
    if (!disabled && record.status == ChallengeStatus::AwaitingInput && record.displayed_at) {
        fail_challenge(db, record, now, JournalEvent::Expired);
    } else {
        if (work) {
            auto cancelled = *work;
            cancelled.state = OutboxEffectState::Superseded;
            db.save(cancelled);
        }
        stop_delivery(db, record, now);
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
