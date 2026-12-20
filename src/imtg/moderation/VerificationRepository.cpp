#include <imtg/moderation.hpp>

#include "detail/Database.hpp"

#include <stdexcept>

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
            const auto& active = db.active();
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

Result<bool> VerificationRepository::processed(std::int64_t update_id, UserId user, std::int64_t now) const
{
    return detail::transaction<bool>(m_backend, m_scope, [=](detail::Database& db) {
        return !db.consume(update_id, user, now, false);
    }, TransactionMode::ReadOnly);
}

Result<ModerationCounters> VerificationRepository::counters() const
{
    return detail::transaction<ModerationCounters>(m_backend, m_scope, [](detail::Database& db) {
        return db.counters();
    }, TransactionMode::ReadOnly);
}

Result<std::vector<RecoveryEntry>> VerificationRepository::recovery() const
{
    return detail::transaction<std::vector<RecoveryEntry>>(m_backend, m_scope, [](detail::Database& db) {
        return db.recovery();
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
