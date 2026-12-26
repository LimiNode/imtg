#include <imtg/moderation.hpp>

#include "Database.hpp"
#include "puzzle.hpp"

#include <nlohmann/json.hpp>
#include <charconv>
#include <algorithm>
#include <array>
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
    auto value = Json::parse(row.value, [](int depth, Json::parse_event_t event, Json& item) {
        verify(depth <= 8 && (event != Json::parse_event_t::value || !item.is_number_float()));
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
        p.max_challenges_per_user_window, p.window_seconds, p.admin_bypass, p.bot_account_policy,
        p.delivery_timeout, p.overload, p.allow_reset});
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
    value.at(17).get_to(p.delivery_timeout);
    value.at(18).get_to(p.overload);
    value.at(19).get_to(p.allow_reset);
    p.revision = revision;
    verify(revision && value[0].is_number_unsigned() && valid_policy(p) && policy_value(p) == value);
    return p;
}

Json permissions_value(const telegram::data::ChatPermissions& p)
{
    auto result = Json::array();
    for (const auto& descriptor : telegram::data::chat_permission_fields) {
        result.push_back(p.*descriptor.flag);
    }
    return result;
}

telegram::data::ChatPermissions permissions_record(const Json& value)
{
    telegram::data::ChatPermissions p;
    std::size_t index = 0;
    for (const auto& descriptor : telegram::data::chat_permission_fields) {
        value.at(index++).get_to(p.*descriptor.flag);
    }
    verify(index == value.size());
    return p;
}

Json challenge_value(const NewcomerChallengeRecord& c)
{
    return Json::array({c.id, policy_value(c.policy), c.policy.revision, c.user.value,
        c.source_update_id, c.source, c.status, c.puzzle.type, c.puzzle.expected_sequence,
        c.puzzle.permutation, c.puzzle.progress, c.puzzle.attempts, c.puzzle.generation,
        c.created_at, c.expires_at, c.message_chat_id.value, c.message_id,
        permissions_value(c.previous_permissions), c.previous_until, c.restriction_until, c.grant_trust,
        c.restricted, c.arrival_at, c.delivery_until, c.displayed_at, c.contact_until,
        c.removal_until, c.finished_at, c.obsolete, c.removal_verified, c.prior_restriction,
        c.last_confirmed ? static_cast<int>(*c.last_confirmed) : -1});
}

void validate_record(const NewcomerChallengeRecord& c)
{
    const bool request = c.source == SourceKind::JoinRequest;
    verify(valid_id(c.id) && c.user.value && c.source_update_id > 0
        && c.status >= ChallengeStatus::RestrictionPlanned && c.status <= ChallengeStatus::Departed
        && (request || c.source == SourceKind::PostJoin)
        && valid_policy(c.policy) && c.policy.revision
        && c.arrival_at > 0 && c.arrival_at <= c.created_at && c.created_at <= 253402300799LL
        && c.contact_until == (request ? c.arrival_at + 300 : 0)
        && c.delivery_until == c.arrival_at + (request
            ? (std::min)(c.policy.delivery_timeout, 300U - c.policy.timeout) : c.policy.delivery_timeout)
        && c.delivery_until > c.created_at
        && (c.displayed_at ? c.displayed_at >= c.created_at && c.displayed_at < c.delivery_until
            && c.expires_at == c.displayed_at + c.policy.timeout && c.message_id : !c.expires_at)
        && (request ? c.message_chat_id.value > 0 && !c.restricted && !c.restriction_until
                        && !c.removal_until && !c.prior_restriction
                    : c.message_chat_id == c.policy.scope.chat)
        && c.message_id >= 0 && c.previous_until >= 0 && c.previous_until <= c.created_at + 365 * 86400
        && c.restriction_until >= 0 && c.restriction_until <= c.created_at + 365 * 86400
        && (!c.removal_until || (c.removal_until > c.created_at && c.removal_until <= 253402301099LL
            && c.policy.failure_action == FailureAction::Remove))
        && (!c.removal_verified || c.removal_until)
        && (!c.finished_at || (c.finished_at >= c.created_at && c.finished_at <= 253402300799LL))
        && (!c.last_confirmed || (*c.last_confirmed >= Operation::Send && *c.last_confirmed <= Operation::Unban))
        && (c.puzzle.type == ChallengeType::Digits || c.puzzle.type == ChallengeType::Word)
        && valid_puzzle(c.puzzle, c.policy.locale)
        && (c.status != ChallengeStatus::AwaitingInput
            || (c.displayed_at && c.puzzle.progress < c.puzzle.expected_sequence.size()))
        && (c.status != ChallengeStatus::ReleasePlanned || c.restricted)
        && (c.status != ChallengeStatus::UnbanPlanned || c.removal_until)
        && (!c.grant_trust || c.puzzle.progress == c.puzzle.expected_sequence.size())
        && c.puzzle.attempts <= c.policy.max_attempts);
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
    value.at(22).get_to(c.arrival_at);
    value.at(23).get_to(c.delivery_until);
    value.at(24).get_to(c.displayed_at);
    value.at(25).get_to(c.contact_until);
    value.at(26).get_to(c.removal_until);
    value.at(27).get_to(c.finished_at);
    value.at(28).get_to(c.obsolete);
    value.at(29).get_to(c.removal_verified);
    value.at(30).get_to(c.prior_restriction);
    const auto last = value.at(31).get<int>();
    if (last != -1) c.last_confirmed = static_cast<Operation>(last);
    validate_record(c);
    verify(value[2].is_number_unsigned() && value[3].is_number_unsigned() && challenge_value(c) == value);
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
        && (p.overload == OverloadPolicy::ObserveOnly || p.overload == OverloadPolicy::ManualReview)
        && p.delivery_timeout >= 5 && p.delivery_timeout <= 240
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
    // A missing retained row may have a nonzero tombstone generation. Creation
    // uses create_if_absent; every trust mutation also advances the journal.
    // Watch its sequence for a missing trust grant used only as a predicate.
    const bool retained = key.compare(0, 6, "trust:") == 0 || key.compare(0, 7, "window:") == 0
        || key.compare(0, 10, "challenge:") == 0;
    if (m_tx.mode() == TransactionMode::ReadWrite && !row && key.compare(0, 6, "trust:") == 0) {
        (void)read("sequence");
    }
    if (m_tx.mode() == TransactionMode::ReadWrite && (row || (!outbox && !retained))) {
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

Active& Database::active()
{
    if (m_active) return *m_active;
    const auto row = read("active");
    if (!row) return m_active.emplace();
    m_active = decode<Active>(*row, [&row](const Json& value) {
        Active result;
        result.revision = row->revision;
        verify(value.size() <= 256);
        std::uint64_t previous{};
        for (const auto& entry : value) {
            verify(entry.is_array() && entry.size() == 2 && entry[0].is_number_unsigned());
            const auto user = entry[0].get<std::uint64_t>();
            const auto& id = entry[1].get_ref<const std::string&>();
            verify(user > previous && valid_id(id));
            result.users.emplace_hint(result.users.end(), user, id);
            previous = user;
        }
        return result;
    });
    return *m_active;
}

void Database::flush()
{
    if (m_active_dirty) {
        require(m_active && m_active->users.size() <= 256);
        put("active", Json(m_active->users).dump(), m_active->revision);
    }
    for (char prefix : {'!', '#'}) {
        const auto& q = prefix == '!' ? m_answer : m_cleanup;
        if (q && q->dirty) {
            put(std::string("queue:") + prefix, Json::array({q->cursor, q->ids}).dump(), q->revision);
        }
    }
    if (m_counters_dirty) {
        const auto& c = *m_counters;
        put("counters", Json::array({c.at_capacity, c.rate_limited, c.unprotected,
            c.manual_reviews, c.answers_dropped, c.cleanups_dropped}).dump(), m_counters_revision);
    }
}

static Json encode_window(const Window& record)
{
    auto encoded = Json::array({record.start, record.count, record.expires,
                                record.joined_at, record.join_update});
    if (record.approved_at) encoded.push_back(record.approved_at);
    return encoded;
}

Window Database::window(UserId user)
{
    const auto row = read("window:" + std::to_string(user.value));
    if (!row) {
        return {};
    }
    return decode<Window>(*row, [&row](const Json& value) {
        Window result{value.at(0).get<std::int64_t>(), value.at(1).get<std::uint32_t>(), row->revision,
                      value.at(2).get<std::int64_t>(), value.at(3).get<std::int64_t>(),
                      value.at(4).get<std::int64_t>(), value.size() == 6 ? value.at(5).get<std::int64_t>() : 0};
        verify(result.start > 0 && result.start <= 253402300799LL
               && result.expires > result.start && result.expires <= result.start + 86400
               && result.count > 0 && result.count <= 100
               && result.joined_at >= 0 && result.joined_at <= 253402300799LL
               && result.join_update >= 0 && ((result.joined_at == 0) == (result.join_update == 0))
               && (!result.approved_at || (result.joined_at && result.approved_at >= result.joined_at
                   && result.approved_at <= 253402300799LL))
               && encode_window(result).dump() == value.dump());
        return result;
    });
}

void Database::save(UserId user, const Window& record)
{
    put("window:" + std::to_string(user.value), encode_window(record).dump(), record.revision);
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
    validate_record(record);
    record.revision = put("challenge:" + record.id, challenge_value(record).dump(), record.revision);
}

std::optional<Work> Database::work(std::string_view id)
{
    require(!id.empty() && id.size() <= 25);
    const auto key = work_key(id);
    if (key.empty()) return {};
    const auto row = read(key, true);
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
               && (work.state == OutboxEffectState::Pending || work.state == OutboxEffectState::Superseded
                   || work.state == OutboxEffectState::Failed
                   || (work.attempts && work.token.value))
               && ((work.state != OutboxEffectState::DispatchAdmitted
                    && work.state != OutboxEffectState::ClaimedBeforeDispatch) || work.lease > 0)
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
    const auto key = work_key(work.id);
    require(!key.empty(), ErrorCode::StorageSerializationFailure);
    work.revision = put(key, work_value(work).dump(), work.revision, true);
}

void Database::erase(const Work& work)
{
    const auto key = work_key(work.id);
    require(!key.empty(), ErrorCode::StorageSerializationFailure);
    if (work.id[0] == '!' || work.id[0] == '#') {
        auto& q = queue(work.id[0]);
        std::find(q.ids.begin(), q.ids.end(), work.id)->clear();
        q.dirty = true;
    }
    const auto removed = m_tx.erase("outbox", m_prefix + key, work.revision);
    if (!removed) {
        throw Failure{removed.error()};
    }
}

Queue& Database::queue(char prefix)
{
    require(prefix == '!' || prefix == '#');
    auto& cache = prefix == '!' ? m_answer : m_cleanup;
    if (cache) return *cache;
    const auto row = read(std::string("queue:") + prefix);
    if (!row) return cache.emplace();
    cache = decode<Queue>(*row, [&row, prefix](const Json& value) {
        Queue q;
        value.at(0).get_to(q.cursor);
        value.at(1).get_to(q.ids);
        verify(q.ids.size() <= 256 && q.cursor < q.ids.size()
            && Json::array({q.cursor, q.ids}).dump() == value.dump());
        for (const auto& id : q.ids) {
            verify(id.empty() || (id[0] == prefix && id.size() > 1 && id.size() <= 25
                && (prefix == '#' ? valid_id(std::string_view(id).substr(1))
                                  : id.find_first_not_of("0123456789", 1) == std::string::npos)));
        }
        q.revision = row->revision;
        return q;
    });
    return *cache;
}

std::string Database::work_key(std::string_view id)
{
    if (id.front() != '!' && id.front() != '#') {
        require(valid_id(id));
        return "work:" + std::string(id);
    }
    const auto& ids = queue(id.front()).ids;
    const auto it = std::find(ids.begin(), ids.end(), id);
    if (it == ids.end()) return {};
    return std::string("slot:") + id.front() + std::to_string(it - ids.begin());
}

bool Database::enqueue(Work& work)
{
    const char prefix = work.id.at(0);
    auto& q = queue(prefix);
    const auto empty = std::find(q.ids.begin(), q.ids.end(), std::string{});
    if (empty == q.ids.end() && q.ids.size() == 256) {
        increment(prefix == '!' ? &ModerationCounters::answers_dropped : &ModerationCounters::cleanups_dropped);
        return false;
    }
    require(std::find(q.ids.begin(), q.ids.end(), work.id) == q.ids.end(), ErrorCode::StorageConflict);
    if (empty == q.ids.end()) q.ids.push_back(work.id);
    else *empty = work.id;
    q.dirty = true;
    save(work);
    return true;
}

std::vector<std::string> Database::auxiliary(char prefix, std::size_t limit)
{
    auto& q = queue(prefix);
    std::vector<std::string> result;
    if (q.ids.empty()) return result;
    const auto start = q.cursor;
    do {
        if (!q.ids[q.cursor].empty()) result.push_back(q.ids[q.cursor]);
        q.cursor = (q.cursor + 1) % q.ids.size();
    } while (q.cursor != start && result.size() < limit);
    if (q.cursor != start) q.dirty = true;
    return result;
}

// A bounded ring of first subjects, plus at most one overflow row per slot
// for service messages. A later update never certifies an unobserved gap.
bool Database::consume(std::int64_t update, UserId user, std::int64_t now, bool reserve)
{
    check_time(now);
    require(update > 0 && user.value < (std::numeric_limits<std::uint64_t>::max)());
    constexpr std::size_t width = 2048;
    static constexpr std::size_t stride = sizeof(std::uint64_t);
    constexpr std::size_t bytes = 3 + (width + 3) * stride;
    auto row = read("replay");
    if (!row && !reserve) return true;
    std::string ledger = row ? std::move(row->value) : std::string("GR1").append(bytes - 3, '\0');
    verify(ledger.size() == bytes && ledger.compare(0, 3, "GR1") == 0);
    auto load = [&ledger](std::size_t pos) {
        std::uint64_t result = 0;
        for (std::size_t j = 0; j < stride; ++j) {
            result = (result << 8) | static_cast<unsigned char>(ledger[3 + pos * stride + j]);
        }
        return result;
    };
    auto store = [&ledger](std::size_t pos, std::uint64_t value) {
        for (std::size_t j = stride; j != 0; --j) {
            ledger[3 + pos * stride + j - 1] = static_cast<char>(value & 255U);
            value >>= 8;
        }
    };
    const auto id = static_cast<std::uint64_t>(update);
    const auto time = static_cast<std::uint64_t>(now);
    auto high = load(0);
    const auto last = load(1);
    verify(!row || (high > 0 && high <= 9223372036854775807ULL && last > 0 && last <= 253402300799ULL));
    // Telegram can choose a fresh starting ID after a week without updates.
    if (!high || time >= last + 7 * 86400) {
        if (!reserve) return true;
        ledger.resize(3);
        ledger.resize(bytes);
        high = 0;
        store(2, time);
    }
    const auto epoch = load(2);
    verify(epoch && epoch <= (std::max)(time, last));
    if (id <= high && high - id >= width) {
        throw Failure{Error{ErrorCode::ExpiredAction, "outside guardian replay horizon; inspect polling gap"}};
    }
    if (id > high) {
        if (!reserve) return true;
        if (id - high >= width) {
            std::fill(ledger.begin() + 3 + 3 * stride, ledger.end(), '\0');
        } else {
            for (auto next = high + 1; next <= id; ++next) store(3 + next % width, 0);
        }
        store(0, id);
    }
    const auto slot = static_cast<std::size_t>(id % width);
    const auto first = load(3 + slot);
    if (first == user.value + 1) return false;
    if (!first) {
        if (!reserve) return true;
        store(3 + slot, user.value + 1);
    } else {
        require(user.value && first > 1, ErrorCode::StorageConflict);
        const auto overflow = "group:" + std::to_string(slot);
        const auto group = read(overflow);
        auto members = group ? decode<Json>(*group, [](const Json& value) {
            verify(value.size() >= 4 && value.size() <= 102);
            for (const auto& field : value) verify(field.is_number_unsigned());
            return value;
        }) : Json::array();
        if (members.empty() || members.at(0).get<std::uint64_t>() != id
            || members.at(1).get<std::uint64_t>() != first || members.at(2).get<std::uint64_t>() != epoch) {
            members = Json::array({id, first, epoch});
        }
        for (std::size_t i = 3; i < members.size(); ++i) {
            if (members[i].get<std::uint64_t>() == user.value) return false;
        }
        require(members.size() < 102, ErrorCode::StorageRecordTooLarge);
        if (!reserve) return true;
        members.push_back(user.value);
        put(overflow, members.dump(), group ? group->revision : 0);
    }
    store(1, (std::max)(time, last));
    put("replay", ledger, row ? row->revision : 0);
    return true;
}

ModerationCounters& Database::counters()
{
    if (m_counters) return *m_counters;
    const auto row = read("counters");
    if (!row) return m_counters.emplace();
    m_counters_revision = row->revision;
    m_counters = decode<ModerationCounters>(*row, [](const Json& value) {
        verify(value.size() == 6);
        for (const auto& field : value) verify(field.is_number_unsigned());
        return ModerationCounters{value[0], value[1], value[2], value[3], value[4], value[5]};
    });
    return *m_counters;
}

void Database::increment(std::uint64_t ModerationCounters::*field)
{
    auto& count = counters().*field;
    if (count != (std::numeric_limits<std::uint64_t>::max)()) ++count;
    m_counters_dirty = true;
}

void Database::validate_recovery(const NewcomerChallengeRecord& record, const Work& work)
{
    const auto& users = active().users;
    const auto owner = users.find(record.user.value);
    verify(owner != users.end() && owner->second == record.id && !record.finished_at
        && work.id == record.id && work.challenge_revision == record.revision);
    if (record.status == ChallengeStatus::UnknownOutcome) {
        verify(work.state == OutboxEffectState::UnknownOutcome);
    } else if (record.status == ChallengeStatus::ReviewRequired) {
        verify(work.state == OutboxEffectState::Failed);
    } else {
        verify((record.status == ChallengeStatus::ReleasePlanned && work.operation == Operation::Restore)
            || (record.status == ChallengeStatus::UnbanPlanned && work.operation == Operation::Unban));
        verify(work.state == OutboxEffectState::Pending || work.state == OutboxEffectState::RetryableFailure
            || work.state == OutboxEffectState::ClaimedBeforeDispatch || work.state == OutboxEffectState::DispatchAdmitted);
    }
}

std::vector<RecoveryEntry> Database::recovery()
{
    std::vector<RecoveryEntry> result;
    for (const auto& entry : active().users) {
        auto record = challenge(entry.second);
        verify(record.user.value == entry.first && !record.finished_at);
        if (record.status != ChallengeStatus::UnknownOutcome
            && record.status != ChallengeStatus::ReviewRequired
            && record.status != ChallengeStatus::UnbanPlanned
            && record.status != ChallengeStatus::ReleasePlanned) continue;
        auto work_item = work(record.id);
        verify(work_item.has_value());
        validate_recovery(record, *work_item);
        result.push_back({std::move(record), work_item->operation, work_item->revision, work_item->token});
    }
    return result;
}

constexpr std::uint64_t journal_capacity = 4096;

std::uint64_t sequence_number(const std::optional<StorageRecord>& row)
{
    return row ? decode<std::uint64_t>(*row, [](const Json& value) {
        verify(value.size() == 1 && value.at(0).is_number_unsigned());
        return value.at(0).get<std::uint64_t>();
    }) : 0;
}

void Database::log(JournalEvent event, std::int64_t time, UserId user,
                   std::string_view id, std::optional<Operation> operation, UserId actor,
                   std::uint64_t evidence)
{
    const auto row = read("sequence");
    const auto sequence = take(next_storage_revision(sequence_number(row)));
    put("sequence", Json::array({sequence}).dump(), row ? row->revision : 0);
    const auto key = "journal:" + suffix(sequence % journal_capacity);
    const auto old = sequence > journal_capacity ? read(key) : std::optional<StorageRecord>{};
    put(key, Json::array({sequence, time, event, user.value, actor.value, std::string(id),
        operation ? static_cast<int>(*operation) : -1, evidence}).dump(), old ? old->revision : 0);
}

std::vector<ModerationJournalRecord> Database::journal(std::uint64_t after, std::size_t limit)
{
    require(limit && limit <= 256);
    const auto last = sequence_number(read("sequence"));
    if (last > journal_capacity) after = (std::max)(after, last - journal_capacity);
    std::vector<ModerationJournalRecord> result;
    while (after < last && result.size() < limit) {
        ++after;
        const auto row = read("journal:" + suffix(after % journal_capacity));
        verify(row.has_value());
        result.push_back(decode<ModerationJournalRecord>(*row, [this, after](const Json& v) {
            verify(v.size() == 8 && v.at(7).is_number_unsigned());
            ModerationJournalRecord record{m_scope, v.at(0).get<std::uint64_t>(), v.at(1).get<std::int64_t>(),
                v.at(2).get<JournalEvent>(), UserId{v.at(3).get<std::uint64_t>()},
                UserId{v.at(4).get<std::uint64_t>()}, v.at(5).get<std::string>(), {}, v.at(7).get<std::uint64_t>()};
            const auto operation = v.at(6).get<int>();
            verify(record.sequence == after && operation >= -1
                   && operation <= static_cast<int>(Operation::Delete)
                   && record.event >= JournalEvent::PolicyChanged && record.event <= JournalEvent::Reset);
            if (operation >= 0) record.operation = static_cast<Operation>(operation);
            return record;
        }));
    }
    return result;
}

// The physical budget belongs to the whole transaction. Save the exclusive
// cursor even on tombstone-only pages, and rotate the first kind on a stop.
void Database::prune(std::int64_t now, std::size_t limit)
{
    constexpr std::array<std::string_view, 3> kinds{"challenge:", "window:", "trust:"};
    const auto turn = read("prune:next");
    const auto first = turn ? std::find(kinds.begin(), kinds.end(), turn->value) : kinds.begin();
    verify(first != kinds.end());
    const auto index = static_cast<std::size_t>(first - kinds.begin());
    const auto rotate = [&](std::size_t offset) {
        const auto next = kinds[(index + offset) % kinds.size()];
        if (next != *first) put("prune:next", std::string(next), turn ? turn->revision : 0);
    };
    for (std::size_t offset = 0; offset < kinds.size(); ++offset) {
        const std::string kind(kinds[(index + offset) % kinds.size()]);
        const auto key = "prune:" + kind;
        const auto cursor = read(key);
        const auto prefix = m_prefix + kind;
        const auto start = cursor ? cursor->value : prefix;
        verify(start.compare(0, prefix.size(), prefix) == 0 && start.size() <= prefix.size() + 24);
        // Challenge IDs are hex and user IDs decimal. This inclusive fence
        // covers both without admitting the bare successor of the prefix.
        auto scanned = m_tx.scan_range_page("event_journal", start, prefix + '\xff', limit);
        if (!scanned && offset && scanned.error().code == ErrorCode::StorageReadLimitExceeded) {
            // Retry this kind with a fresh budget. No progress on the first
            // kind is a real configuration/record error, never end of range.
            rotate(offset);
            return;
        }
        const auto page = take(std::move(scanned));
        std::string next = prefix;
        for (const auto& entry : page.entries) {
            verify(entry.key.compare(0, prefix.size(), prefix) == 0 && entry.key > next);
            next = entry.key;
            const auto id = entry.key.substr(prefix.size());
            if (kind == "challenge:") {
                const auto record = decode<NewcomerChallengeRecord>(entry.record, challenge_record);
                verify(record.id == id && same(m_scope, record.policy.scope));
                if (!record.finished_at || record.finished_at + 86400 > now) continue;
                if (active().users.count(record.user.value) && active().users.at(record.user.value) == id) continue;
                if (work("#" + id)) continue;
                const auto delivery = work(id);
                if (delivery) {
                    if (delivery->state != OutboxEffectState::Succeeded
                        && delivery->state != OutboxEffectState::Failed
                        && delivery->state != OutboxEffectState::Superseded) continue;
                    erase(*delivery);
                }
            } else {
                std::uint64_t user{};
                const auto parsed = std::from_chars(id.data(), id.data() + id.size(), user);
                verify(parsed.ec == std::errc{} && parsed.ptr == id.data() + id.size()
                    && user && id == std::to_string(user));
                if (kind == "window:") {
                    const auto admission = window(UserId{user});
                    if (admission.expires > now || active().users.count(user)
                        || (admission.joined_at && (std::max)(admission.joined_at, admission.approved_at)
                            + 240 > now)) continue;
                } else {
                    const auto grant = trust(UserId{user});
                    if (!grant || grant->expires_at > now) continue;
                }
            }
            const auto removed = m_tx.erase("event_journal", entry.key, entry.record.revision);
            if (!removed) throw Failure{removed.error()};
        }
        if (page.resume_after) {
            const auto& last = *page.resume_after;
            verify(last > start && last.compare(0, prefix.size(), prefix) == 0);
            next = last;
            verify(next.size() <= prefix.size() + 24);
        } else if (page.entries.size() < limit) {
            next = prefix;
        }
        if (next != start) put(key, next, cursor ? cursor->revision : 0);
        if (page.resume_after) {
            rotate(offset + 1);
            return;
        }
    }
}

} // namespace imtg::moderation::detail
