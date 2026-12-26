#ifndef IMTG_MODERATION_VERIFICATION_REPOSITORY_HPP
#define IMTG_MODERATION_VERIFICATION_REPOSITORY_HPP

/// \file imtg/moderation/VerificationRepository.hpp
/// \brief Standalone, snapshot-based inspection API of imtg::moderation.

#include "records.hpp"

#include <map>
#include <mutex>
#include <optional>
#include <string_view>
#include <vector>

namespace imtg::moderation {

/// \brief Repository bound to one trusted bot/group. Writes belong to the verification service.
/// \details Each query uses a fresh snapshot; separate calls need not see the same revision.
/// Share one repository across all live dispatchers in a scope. An offline
/// owner may replace it only after stopping intake and draining every request.
class VerificationRepository {
public:
    /// \brief Borrows a schema-validated backend supporting the outbox and journal namespaces.
    /// \param backend Backend that outlives this repository and all dependent services.
    /// \param scope Authenticated bot and configured group, never inferred from callback bytes.
    /// \throws std::invalid_argument for a missing bot or non-group chat.
    VerificationRepository(IStorageBackend& backend, Scope scope);

    /// \brief Identifies the immutable namespace for all reads and writes.
    /// \return Trusted owner.
    [[nodiscard]] Scope scope() const noexcept { return m_scope; }

    /// \brief Reads the current versioned policy.
    /// \return Empty when still unconfigured, or an explicit storage/codec failure.
    [[nodiscard]] Result<std::optional<ModerationPolicyRecord>> policy() const;

    /// \brief Inspects a challenge without changing its state or consuming entropy.
    /// \param id Canonical hexadecimal challenge identity.
    /// \return Current snapshot, absence or failure.
    [[nodiscard]] Result<std::optional<NewcomerChallengeRecord>> challenge(std::string_view id) const;

    /// \brief Looks up a reserved subject, including uncertain work awaiting review.
    /// \param user Numeric subject.
    /// \return Current challenge, absence or failure.
    [[nodiscard]] Result<std::optional<NewcomerChallengeRecord>> active(UserId user) const;

    /// \brief Looks up a trust grant or revocation; the caller must check expiry.
    /// \param user Numeric subject.
    /// \return Stored trust evidence, absence or failure.
    [[nodiscard]] Result<std::optional<NewcomerTrustRecord>> trust(UserId user) const;

    /// \brief Reads durable overload and queue-loss counters for the configured scope.
    /// \return A snapshot or a storage/codec failure.
    [[nodiscard]] Result<ModerationCounters> counters() const;

    /// \brief Checks for a committed decision before expensive membership calls.
    /// \param update_id Telegram identity in this scope.
    /// \param user Subject, or zero for a command/callback.
    /// \param now Current Unix seconds for replay epoch selection.
    /// \return True only for a duplicate. Absence does not reserve anything: the
    /// service rechecks atomically. An out-of-window gap returns an error.
    [[nodiscard]] Result<bool> processed(std::int64_t update_id, UserId user, std::int64_t now) const;

    /// \brief Lists unresolved admissions and outstanding compensations, never authorizing dispatch.
    /// \return At most 256 records, bounded by the active reservation limit.
    [[nodiscard]] Result<std::vector<RecoveryEntry>> recovery() const;

    /// \brief Reads an ordered bounded page of audit events.
    /// \param after Exclusive sequence cursor; zero starts at the beginning.
    /// \param limit Maximum returned entries, 1–256.
    /// \return Owned page or storage/codec failure.
    [[nodiscard]] Result<std::vector<ModerationJournalRecord>> journal(
        std::uint64_t after, std::size_t limit) const;

private:
    friend class NewcomerVerificationService;
    struct Admission {
        ClaimToken token;
        StorageRevision revision;
        Operation operation;
    };
    IStorageBackend& m_backend;
    Scope m_scope;
    std::mutex m_dispatch_mutex;
    std::map<std::string, Admission> m_dispatches;
};

} // namespace imtg::moderation

#endif
