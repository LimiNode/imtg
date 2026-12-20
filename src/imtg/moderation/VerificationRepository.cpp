#include <imtg/moderation.hpp>

#include "detail/Database.hpp"
#include "detail/Puzzle.hpp"

#include <nlohmann/json.hpp>

#include <limits>
#include <stdexcept>

namespace imtg::moderation::detail {
namespace {

using Json = nlohmann::json;

void verify(bool ok)
{
    require(ok, ErrorCode::StorageSerializationFailure);
}

Json unpack(const StorageRecord& row)
{
    verify(row.value.size() <= 32768);
    auto value = Json::parse(row.value, [](int depth, Json::parse_event_t, Json&) {
        verify(depth <= 8);
        return true;
    }, false);
    verify(value.is_array() && value.dump() == row.value);
    return value;
}

template<typename T, typename Decode>
T decode(const StorageRecord& row, Decode function)
{
    try {
        return function(unpack(row));
    } catch (const Json::exception&) {
        throw Failure{Error{ErrorCode::StorageSerializationFailure, "invalid guardian record"}};
    }
}

std::string suffix(std::uint64_t number)
{
    auto text = std::to_string(number);
    return std::string(20 - text.size(), '0') + text;
}

Json policy_value(const ModerationPolicyRecord& p)
{
    return Json::array({p.scope.bot.value, p.scope.chat.value, p.enabled, p.dry_run,
        p.verification_mode, p.enabled_challenge_types, p.locale, p.timeout, p.max_attempts,
        p.reset_policy, p.failure_action, p.trust_ttl, p.max_active_challenges,
        p.max_challenges_per_user_window, p.window_seconds, p.admin_bypass, p.bot_account_policy});
}
ModerationPolicyRecord policy_record(const Json& value, StorageRevision revision)
{
    ModerationPolicyRecord p;
    value.at(0).get_to(p.scope.bot.value);
    value.at(1).get_to(p.scope.chat.value);
    value.at(2).get_to(p.enabled);
    value.at(3).get_to(p.dry_run);
    value.at(4).get_to(p.verification_mode);
    value.at(5).get_to(p.enabled_challenge_types);
    value.at(6).get_to(p.locale);
    value.at(7).get_to(p.timeout);
    value.at(8).get_to(p.max_attempts);
    value.at(9).get_to(p.reset_policy);
    value.at(10).get_to(p.failure_action);
    value.at(11).get_to(p.trust_ttl);
    value.at(12).get_to(p.max_active_challenges);
    value.at(13).get_to(p.max_challenges_per_user_window);
    value.at(14).get_to(p.window_seconds);
    value.at(15).get_to(p.admin_bypass);
    value.at(16).get_to(p.bot_account_policy);
    p.revision = revision;
    verify(revision && valid_policy(p) && policy_value(p).dump() == value.dump());
    return p;
}

Json permissions_value(const telegram::data::ChatPermissions& p)
{
    return Json::array({
        p.can_send_messages,
        p.can_send_audios,
        p.can_send_documents,
        p.can_send_photos,
        p.can_send_videos,
        p.can_send_video_notes,
        p.can_send_voice_notes,
        p.can_send_polls,
        p.can_send_other_messages,
        p.can_add_web_page_previews,
        p.can_react_to_messages,
        p.can_edit_tag,
        p.can_change_info,
        p.can_invite_users,
        p.can_pin_messages,
        p.can_manage_topics});
}

telegram::data::ChatPermissions permissions_record(const Json& value)
{
    telegram::data::ChatPermissions p;
    value.at(0).get_to(p.can_send_messages);
    value.at(1).get_to(p.can_send_audios);
    value.at(2).get_to(p.can_send_documents);
    value.at(3).get_to(p.can_send_photos);
    value.at(4).get_to(p.can_send_videos);
    value.at(5).get_to(p.can_send_video_notes);
    value.at(6).get_to(p.can_send_voice_notes);
    value.at(7).get_to(p.can_send_polls);
    value.at(8).get_to(p.can_send_other_messages);
    value.at(9).get_to(p.can_add_web_page_previews);
    value.at(10).get_to(p.can_react_to_messages);
    value.at(11).get_to(p.can_edit_tag);
    value.at(12).get_to(p.can_change_info);
    value.at(13).get_to(p.can_invite_users);
    value.at(14).get_to(p.can_pin_messages);
    value.at(15).get_to(p.can_manage_topics);
    return p;
}

Json challenge_value(const NewcomerChallengeRecord& c)
{
    return Json::array({c.id, policy_value(c.policy), c.policy.revision, c.user.value,
        c.source_update_id, c.source, c.status, c.puzzle.type, c.puzzle.expected_sequence,
        c.puzzle.permutation, c.puzzle.progress, c.puzzle.attempts, c.puzzle.generation,
        c.created_at, c.expires_at, c.message_chat_id.value, c.message_id,
        permissions_value(c.previous_permissions), c.previous_until, c.restriction_until, c.grant_trust,
        c.restricted});
}

NewcomerChallengeRecord challenge_record(const Json& value)
{
    NewcomerChallengeRecord c;
    value.at(0).get_to(c.id);
    c.policy = policy_record(value.at(1), value.at(2).get<StorageRevision>());
    value.at(3).get_to(c.user.value);
    value.at(4).get_to(c.source_update_id);
    value.at(5).get_to(c.source);
    value.at(6).get_to(c.status);
    value.at(7).get_to(c.puzzle.type);
    value.at(8).get_to(c.puzzle.expected_sequence);
    value.at(9).get_to(c.puzzle.permutation);
    value.at(10).get_to(c.puzzle.progress);
    value.at(11).get_to(c.puzzle.attempts);
    value.at(12).get_to(c.puzzle.generation);
    value.at(13).get_to(c.created_at);
    value.at(14).get_to(c.expires_at);
    value.at(15).get_to(c.message_chat_id.value);
    value.at(16).get_to(c.message_id);
    c.previous_permissions = permissions_record(value.at(17));
    value.at(18).get_to(c.previous_until);
    value.at(19).get_to(c.restriction_until);
    value.at(20).get_to(c.grant_trust);
    value.at(21).get_to(c.restricted);
    verify(valid_id(c.id) && c.user.value && c.source_update_id > 0
        && c.status >= ChallengeStatus::RestrictionPlanned && c.status <= ChallengeStatus::UnknownOutcome
        && (c.source == SourceKind::JoinRequest || c.source == SourceKind::PostJoin)
        && (c.source == SourceKind::JoinRequest ? c.message_chat_id.value > 0
                                                : c.message_chat_id == c.policy.scope.chat)
        && c.created_at > 0 && c.created_at <= 253402300799LL
        && c.expires_at > c.created_at && c.expires_at <= c.created_at + c.policy.timeout
        && c.message_id >= 0
        && c.previous_until >= 0 && c.restriction_until >= 0
        && (c.puzzle.type == ChallengeType::Digits || c.puzzle.type == ChallengeType::Word)
        && valid_puzzle(c.puzzle, c.policy.locale)
        && (c.status != ChallengeStatus::AwaitingInput
            || (c.message_id && c.puzzle.progress < c.puzzle.expected_sequence.size()))
        && (c.status != ChallengeStatus::ReleasePlanned || c.restricted)
        && (!c.restricted || c.source == SourceKind::PostJoin)
        && (!c.grant_trust || c.puzzle.progress == c.puzzle.expected_sequence.size())
        && c.puzzle.attempts <= c.policy.max_attempts
        && challenge_value(c).dump() == value.dump());
    return c;
}

Json work_value(const Work& work)
{
    return Json::array({work.id, work.operation, work.challenge_revision, work.state,
        work.token.value, work.attempts, work.lease, work.due, work.deadline, work.query, work.notification});
}

Json trust_value(const NewcomerTrustRecord& t)
{
    return Json::array({t.scope.bot.value, t.scope.chat.value, t.user.value, t.trusted,
                        t.passed_at, t.expires_at, t.type, t.administrative});
}

} // namespace

bool same(Scope left, Scope right) noexcept
{
    return left.bot == right.bot && left.chat == right.chat;
}

bool valid_policy(const ModerationPolicyRecord& p) noexcept
{
    return p.scope.bot.value && p.scope.chat.value < 0
        && p.verification_mode >= VerificationMode::JoinRequest && p.verification_mode <= VerificationMode::Both
        && p.enabled_challenge_types >= Presets::Digits && p.enabled_challenge_types <= Presets::Both
        && (p.locale == Locale::English || p.locale == Locale::Russian)
        && (p.reset_policy == ResetPolicy::KeepProgress || p.reset_policy == ResetPolicy::Restart)
        && (p.failure_action == FailureAction::Ban || p.failure_action == FailureAction::Remove)
        && (p.bot_account_policy == BotAccountPolicy::Ignore || p.bot_account_policy == BotAccountPolicy::Reject)
        && p.timeout >= 5 && p.timeout <= 240 && p.max_attempts && p.max_attempts <= 10
        && p.trust_ttl <= 31536000 && p.max_active_challenges && p.max_active_challenges <= 256
        && p.max_challenges_per_user_window && p.max_challenges_per_user_window <= 100
        && p.window_seconds >= 1 && p.window_seconds <= 86400;
}

Database::Database(ITransaction& transaction, Scope scope)
    : m_tx(transaction), m_scope(scope),
      m_prefix("GM1:" + std::to_string(scope.bot.value) + ":" + std::to_string(scope.chat.value) + ":")
{
}

std::optional<StorageRecord> Database::read(const std::string& key, bool outbox)
{
    const auto space = outbox ? "outbox" : "event_journal";
    const auto full = m_prefix + key;
    auto row = take(m_tx.read(space, full));
    if (m_tx.mode() == TransactionMode::ReadWrite && (row || !outbox)) {
        const auto watched = m_tx.watch(space, full, row ? row->revision : 0);
        if (!watched) {
            throw Failure{watched.error()};
        }
    }
    return row;
}

StorageRevision Database::put(const std::string& key, const std::string& bytes,
                              StorageRevision revision, bool outbox)
{
    require(bytes.size() <= 32768, ErrorCode::StorageRecordTooLarge);
    const auto space = outbox ? "outbox" : "event_journal";
    const auto full = m_prefix + key;
    return take(revision ? m_tx.write(space, full, bytes, revision)
                         : m_tx.create_if_absent(space, full, bytes));
}

std::optional<ModerationPolicyRecord> Database::policy()
{
    const auto row = read("policy");
    if (!row) {
        return {};
    }
    return decode<ModerationPolicyRecord>(*row, [this, &row](const Json& value) {
        auto result = policy_record(value, row->revision);
        verify(same(m_scope, result.scope));
        return result;
    });
}

void Database::save(const ModerationPolicyRecord& record)
{
    require(valid_policy(record) && same(m_scope, record.scope));
    put("policy", policy_value(record).dump(), record.revision);
}

Active Database::active()
{
    const auto row = read("active");
    if (!row) {
        return {};
    }
    return decode<Active>(*row, [&row](const Json& value) {
        Active result;
        result.revision = row->revision;
        value.get_to(result.users);
        verify(result.users.size() <= 256 && Json(result.users).dump() == value.dump());
        for (const auto& entry : result.users) {
            verify(entry.first && valid_id(entry.second));
        }
        return result;
    });
}

void Database::save(Active& record)
{
    require(record.users.size() <= 256);
    record.revision = put("active", Json(record.users).dump(), record.revision);
}

Window Database::window(UserId user)
{
    const auto row = read("window:" + std::to_string(user.value));
    if (!row) {
        return {};
    }
    return decode<Window>(*row, [&row](const Json& value) {
        Window result{value.at(0).get<std::int64_t>(), value.at(1).get<std::uint32_t>(), row->revision};
        verify(result.start > 0 && result.count > 0 && result.count <= 100
               && Json::array({result.start, result.count}).dump() == value.dump());
        return result;
    });
}

void Database::save(UserId user, const Window& record)
{
    put("window:" + std::to_string(user.value), Json::array({record.start, record.count}).dump(),
        record.revision);
}

std::optional<NewcomerTrustRecord> Database::trust(UserId user)
{
    const auto row = read("trust:" + std::to_string(user.value));
    if (!row) {
        return {};
    }
    return decode<NewcomerTrustRecord>(*row, [this, &row, user](const Json& value) {
        NewcomerTrustRecord t{m_scope, user, value.at(3).get<bool>(), value.at(4).get<std::int64_t>(),
            value.at(5).get<std::int64_t>(), value.at(6).get<ChallengeType>(), value.at(7).get<bool>(),
            row->revision};
        verify(t.passed_at > 0 && t.expires_at >= t.passed_at
               && (t.type == ChallengeType::Digits || t.type == ChallengeType::Word)
               && trust_value(t).dump() == value.dump());
        return t;
    });
}

void Database::save(const NewcomerTrustRecord& record)
{
    require(same(m_scope, record.scope) && record.user.value);
    put("trust:" + std::to_string(record.user.value), trust_value(record).dump(), record.revision);
}

std::optional<NewcomerChallengeRecord> Database::find(std::string_view id)
{
    require(valid_id(id));
    const auto row = read("challenge:" + std::string(id));
    if (!row) {
        return {};
    }
    auto result = decode<NewcomerChallengeRecord>(*row, challenge_record);
    verify(result.id == id && same(result.policy.scope, m_scope));
    result.revision = row->revision;
    return result;
}

NewcomerChallengeRecord Database::challenge(std::string_view id)
{
    auto result = find(id);
    require(result.has_value(), ErrorCode::StorageNotFound);
    return std::move(*result);
}

void Database::save(NewcomerChallengeRecord& record)
{
    require(same(m_scope, record.policy.scope));
    const auto value = challenge_value(record);
    (void)challenge_record(value);
    record.revision = put("challenge:" + record.id, value.dump(), record.revision);
}

std::optional<Work> Database::work(std::string_view id)
{
    require(!id.empty() && id.size() <= 25);
    const auto row = read("work:" + std::string(id), true);
    if (!row) {
        return {};
    }
    return decode<Work>(*row, [id, &row](const Json& value) {
        Work work;
        value.at(0).get_to(work.id);
        value.at(1).get_to(work.operation);
        value.at(2).get_to(work.challenge_revision);
        value.at(3).get_to(work.state);
        value.at(4).get_to(work.token.value);
        value.at(5).get_to(work.attempts);
        value.at(6).get_to(work.lease);
        value.at(7).get_to(work.due);
        value.at(8).get_to(work.deadline);
        value.at(9).get_to(work.query);
        value.at(10).get_to(work.notification);
        work.revision = row->revision;
        verify(work.id == id && work.operation >= Operation::Send && work.operation <= Operation::Delete
               && work.state <= OutboxEffectState::Superseded && work.attempts <= 5
               && work.due >= 0 && work.lease >= 0 && work.deadline >= 0
               && (work.operation == Operation::Answer
                   ? id.front() == '!' && !work.query.empty() && work.query.size() <= 256
                       && work.notification.size() <= 200
                   : work.challenge_revision != 0 && (work.operation == Operation::Delete
                       ? id.front() == '#' && valid_id(id.substr(1)) : valid_id(id)))
               && work_value(work).dump() == value.dump());
        return work;
    });
}

void Database::save(Work& work)
{
    work.revision = put("work:" + work.id, work_value(work).dump(), work.revision, true);
}

void Database::erase(const Work& work)
{
    const auto removed = m_tx.erase("outbox", m_prefix + "work:" + work.id, work.revision);
    if (!removed) {
        throw Failure{removed.error()};
    }
}

std::vector<std::string> Database::auxiliary(char prefix, std::size_t limit)
{
    const auto start = m_prefix + "work:";
    const auto key = start + prefix;
    const auto rows = take(m_tx.scan("outbox", key, limit));
    std::vector<std::string> result;
    for (const auto& entry : rows) {
        if (entry.key.compare(0, key.size(), key) != 0) {
            break;
        }
        result.push_back(entry.key.substr(start.size()));
    }
    return result;
}

bool Database::seen(std::int64_t update, UserId user)
{
    require(update > 0);
    return read("seen:" + std::to_string(update) + ":" + std::to_string(user.value)).has_value();
}

void Database::remember(std::int64_t update, UserId user)
{
    require(update > 0);
    put("seen:" + std::to_string(update) + ":" + std::to_string(user.value), "1", 0);
}

void Database::log(JournalEvent event, std::int64_t time, UserId user,
                   std::string_view id, std::optional<Operation> operation, UserId actor)
{
    const auto row = read("sequence");
    const auto previous = row ? decode<std::uint64_t>(*row, [](const Json& value) {
        verify(value.size() == 1 && value.at(0).is_number_unsigned());
        return value.at(0).get<std::uint64_t>();
    }) : 0;
    const auto sequence = take(next_storage_revision(previous));
    put("sequence", Json::array({sequence}).dump(), row ? row->revision : 0);
    put("journal:" + suffix(sequence), Json::array({sequence, time, event, user.value,
        actor.value, std::string(id), operation ? static_cast<int>(*operation) : -1}).dump(), 0);
}

std::vector<ModerationJournalRecord> Database::journal(std::uint64_t after, std::size_t limit)
{
    require(limit && limit <= 256);
    const auto prefix = m_prefix + "journal:";
    const auto page = take(m_tx.scan("event_journal", prefix + suffix(after), limit));
    std::vector<ModerationJournalRecord> result;
    for (const auto& entry : page) {
        if (entry.key.compare(0, prefix.size(), prefix) != 0) {
            break;
        }
        result.push_back(decode<ModerationJournalRecord>(entry.record, [this, &entry, &prefix](const Json& v) {
            ModerationJournalRecord record{m_scope, v.at(0).get<std::uint64_t>(), v.at(1).get<std::int64_t>(),
                v.at(2).get<JournalEvent>(), UserId{v.at(3).get<std::uint64_t>()},
                UserId{v.at(4).get<std::uint64_t>()}, v.at(5).get<std::string>(), {}};
            const auto operation = v.at(6).get<int>();
            verify(entry.key == prefix + suffix(record.sequence) && operation >= -1
                   && operation <= static_cast<int>(Operation::Delete)
                   && record.event >= JournalEvent::PolicyChanged && record.event <= JournalEvent::MissingRights);
            if (operation >= 0) {
                record.operation = static_cast<Operation>(operation);
            }
            return record;
        }));
    }
    return result;
}

} // namespace imtg::moderation::detail

namespace imtg::moderation {

VerificationRepository::VerificationRepository(IStorageBackend& backend, Scope scope)
    : m_backend(backend), m_scope(scope)
{
    if (!scope.bot.value || scope.chat.value >= 0) {
        throw std::invalid_argument("invalid guardian scope");
    }
}

Result<std::optional<ModerationPolicyRecord>> VerificationRepository::policy() const
{
    return detail::transaction<std::optional<ModerationPolicyRecord>>(m_backend, m_scope,
        [](detail::Database& db) {
            return db.policy();
        }, TransactionMode::ReadOnly);
}

Result<std::optional<NewcomerChallengeRecord>> VerificationRepository::challenge(std::string_view id) const
{
    return detail::transaction<std::optional<NewcomerChallengeRecord>>(m_backend, m_scope,
        [id](detail::Database& db) {
            return db.find(id);
        }, TransactionMode::ReadOnly);
}

Result<std::optional<NewcomerChallengeRecord>> VerificationRepository::active(UserId user) const
{
    return detail::transaction<std::optional<NewcomerChallengeRecord>>(m_backend, m_scope,
        [user](detail::Database& db) {
            const auto active = db.active();
            const auto found = active.users.find(user.value);
            if (found == active.users.end()) {
                return std::optional<NewcomerChallengeRecord>{};
            }
            auto record = db.challenge(found->second);
            detail::require(record.user == user, ErrorCode::StorageSerializationFailure);
            return std::optional<NewcomerChallengeRecord>{std::move(record)};
        }, TransactionMode::ReadOnly);
}

Result<std::optional<NewcomerTrustRecord>> VerificationRepository::trust(UserId user) const
{
    return detail::transaction<std::optional<NewcomerTrustRecord>>(m_backend, m_scope,
        [user](detail::Database& db) {
            return db.trust(user);
        }, TransactionMode::ReadOnly);
}

Result<std::vector<ModerationJournalRecord>> VerificationRepository::journal(std::uint64_t after, std::size_t limit) const
{
    return detail::transaction<std::vector<ModerationJournalRecord>>(m_backend, m_scope,
        [after, limit](detail::Database& db) {
            return db.journal(after, limit);
        }, TransactionMode::ReadOnly);
}

} // namespace imtg::moderation
