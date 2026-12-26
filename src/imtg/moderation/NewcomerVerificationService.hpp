#ifndef IMTG_MODERATION_NEWCOMER_VERIFICATION_SERVICE_HPP
#define IMTG_MODERATION_NEWCOMER_VERIFICATION_SERVICE_HPP

/// \file imtg/moderation/NewcomerVerificationService.hpp
/// \brief Standalone headless newcomer verification and outbox API for imtg::moderation.

#include <imtg/storage/delivery.hpp>

#include "challenge.hpp"
#include "VerificationRepository.hpp"

namespace imtg::moderation {

/// \brief Fresh authorization and subject evidence for one attempt, fetched outside storage.
struct Arrival {
    std::int64_t update_id{}; ///< Source update identity.
    SourceKind source{}; ///< Request or verified transition into membership.
    telegram::data::Chat chat; ///< Group receiving the event.
    telegram::data::User user; ///< Applicant or new participant.
    ChatId contact; ///< Temporary private chat for a request, group for a join.
    std::int64_t date{}; ///< Telegram event Unix seconds.
    telegram::data::ChatMember bot; ///< Trusted fresh getChatMember result for the bot.
    telegram::data::ChatMember subject; ///< Fresh subject lookup; required for post-join.
    bool preflight_limited{}; ///< No lookup budget; apply overload policy, never issue a sanction.
};

/// \brief Authorization evidence from a trusted source for an administrator command.
struct Administrator {
    std::int64_t update_id{}; ///< Positive command identity, zero only for initial configuration.
    Scope scope; ///< Verified bot and target chat.
    telegram::data::ChatMember member; ///< Verified sender and current role.
};

/// \brief Application-visible disposition, distinct from Telegram success.
enum class Disposition {
    Planned, Duplicate, Ignored, DryRun, MissingRights, AtCapacity, RateLimited,
    Foreign, Invalid, Stale, Expired, Passed, Failed, Progress, Trusted, Overridden,
    ManualReview, Departed, Reset
};

/// \brief Committed decision. Each referenced operation still requires dispatch admission.
struct Decision {
    Disposition disposition = Disposition::Ignored; ///< Local policy outcome.
    std::string challenge_id; ///< New or existing identity if applicable.
    std::string answer_id; ///< High-priority answer slot for a callback, even on rejection.
    bool manual_review{}; ///< An operator must check a saturated or ambiguous arrival.
};

/// \brief Opaque-to-callers evidence of a committed outbox claim or admission.
struct DeliveryTicket {
    std::string id; ///< Scope-local operation slot.
    ClaimToken token; ///< Fencing token for this attempt.
    StorageRevision revision{}; ///< Expected outbox row generation.
    Scope scope; ///< Prevents claim reuse across bots or groups.
    Operation operation{}; ///< Identifies the required remote preflight check.
};

/// \brief Request authorized by a confirmed dispatch admission; send at most once.
struct AdmittedEffect {
    DeliveryTicket ticket; ///< Required by the acknowledgement transaction.
    telegram::data::Request request; ///< Exact authorized method and arguments.
};

/// \brief Distinguishes confirmed, proven non-acceptance and uncertain delivery.
enum class DeliveryOutcome {
    Confirmed, Retryable, Rejected, Unknown,
    NotStarted ///< Local owner proves it never called the transport, not even a cancelled request.
};

/// \brief Transport evidence; only definite non-acceptance permits a bounded retry.
struct DeliveryEvidence {
    DeliveryOutcome outcome = DeliveryOutcome::Unknown; ///< Authoritative classification.
    ChatId message_chat; ///< Confirmed chat for send/edit.
    std::int64_t message_id{}; ///< Confirmed message for send/edit.
    std::uint32_t retry_after{}; ///< Minimum retry delay in seconds.
};

/// \brief Bounded maintenance evidence for one pass through a scope.
struct Maintenance {
    std::size_t examined{}; ///< Active entries examined.
    std::size_t expired{}; ///< Expiry decisions committed.
    std::size_t uncertain{}; ///< Lost dispatch admissions quarantined.
    std::uint64_t next_user{}; ///< Exclusive continuation, zero restarts at the first user.
    std::vector<std::string> ready; ///< Eligible outbox slots, not authorization to send.
};

/// \brief Transactional owner of a single bot/chat policy and fenced outbox.
/// \details Times are caller-supplied Unix seconds. Each method owns short transactions;
/// no HTTP runs inside them. Concurrent workers require a thread-safe backend and entropy
/// source. A conflict requires a fresh read. Unknown commit never authorizes dispatch.
class NewcomerVerificationService {
public:
    /// \brief Borrows dependencies that must outlive the service and its dispatches.
    /// \param repository Scoped storage authority.
    /// \param random Production entropy or a deterministic test substitute.
    /// \param renderer Immutable renderer with an application-owned signing secret.
    NewcomerVerificationService(VerificationRepository& repository, IRandomSource& random,
                                const ChallengeRenderer& renderer);

    /// \brief Installs or updates a policy with an expected storage revision.
    /// \param policy Desired rules with current revision or zero on creation.
    /// \param admin Authorized operator; update zero is reserved for local bootstrap.
    /// \param now Current time.
    /// \return Committed change or duplicate; stale writes fail.
    [[nodiscard]] Result<Decision> configure(const ModerationPolicyRecord& policy,
                                             const Administrator& admin, std::int64_t now);

    /// \brief Applies bounded join policy and plans at most one active challenge per user.
    /// \param arrival Verified event and fresh membership evidence, or explicit lookup saturation.
    /// \param now Current time.
    /// \return Committed disposition, never an assertion of external success.
    [[nodiscard]] Result<Decision> arrive(const Arrival& arrival, std::int64_t now);

    /// \brief Records an intentional skip in the same replay window as domain actions.
    /// \param update_id Telegram identity, scoped by this repository.
    /// \param user Subject, or zero for a command/callback.
    /// \param now Current Unix seconds.
    /// \return Ignored or Duplicate after commit; no approval or sanction is scheduled.
    [[nodiscard]] Result<Decision> skip(std::int64_t update_id, UserId user, std::int64_t now);

    /// \brief Fences a departure, or records bot-authored removal evidence for compensation.
    /// \param update_id Telegram source identity.
    /// \param chat Chat that supplied the membership observation; must equal the configured group.
    /// \param member Departing subject with the actual observed status and ban expiry.
    /// \param actor Performer of the change, zero if absent from the source.
    /// \param date Telegram event seconds.
    /// \param now Current Unix seconds.
    /// \return Durable transition or conservative review decision.
    [[nodiscard]] Result<Decision> depart(std::int64_t update_id, ChatId chat, const telegram::data::ChatMember& member,
        UserId actor, std::int64_t date, std::int64_t now);

    /// \brief Applies a trusted offline operator's verified conclusion with two exact row fences.
    /// \pre Stop and drain the scope owner, including all HTTP requests. A
    /// same-repository live dispatch also fences recovery after local retirement.
    /// The local fence does not coordinate independent processes.
    /// \param repository Scoped storage authority. No signing key or renderer is needed offline.
    /// \param expected Earlier recovery snapshot; never a source of policy or permission values.
    /// \param action External fact just verified. No generic retry is available.
    /// \param operator_id Application-authorized local operator.
    /// \param evidence Nonzero external audit reference; no free-form user data.
    /// \param now Verification time in Unix seconds.
    /// \return A committed release or a pending compensating operation requiring fresh preflight.
    [[nodiscard]] static Result<Decision> resolve(VerificationRepository& repository,
        const RecoveryEntry& expected, RecoveryAction action,
        UserId operator_id, std::uint64_t evidence, std::int64_t now);

    /// \brief Plans a prompt answer for every callback and validates before mutation.
    /// \param update_id Stable Telegram update identity.
    /// \param query Untrusted query from this bot's authenticated polling endpoint.
    /// \param now Current time.
    /// \return Decision including the answer outbox slot, or storage failure.
    [[nodiscard]] Result<Decision> callback(std::int64_t update_id,
                                           const telegram::data::CallbackQuery& query,
                                           std::int64_t now);

    /// \brief Grants or revokes trust and fences outstanding work for the subject.
    /// \param user Numeric subject.
    /// \param grant True to grant, false to revoke.
    /// \param admin Authorized operator with a nonzero update ID.
    /// \param now Current time.
    /// \return Committed override, duplicate or error. Already admitted HTTP cannot be recalled.
    [[nodiscard]] Result<Decision> set_trust(UserId user, bool grant,
                                            const Administrator& admin, std::int64_t now);

    /// \brief Attempts expiry with an explicit row fence shared with the last click.
    /// \param id Canonical challenge identity.
    /// \param revision Expected challenge revision.
    /// \param now Current time.
    /// \return Committed expiry, unchanged state or conflict.
    [[nodiscard]] Result<Decision> expire(std::string_view id, StorageRevision revision,
                                         std::int64_t now);

    /// \brief Inspects a bounded page for expiry, stranded admissions and pending effects.
    /// \param now Current time.
    /// \param limit Maximum active entries and answer slots per page, 1–256.
    /// \param after_user Previous exclusive user cursor, zero starts a new pass.
    /// \return Committed maintenance results; claims are still required.
    [[nodiscard]] Result<Maintenance> maintain(std::int64_t now, std::size_t limit,
                                              std::uint64_t after_user = 0);

    /// \brief Commits a short lease on eligible work, never on an ambiguous operation.
    /// \param id Slot from a decision or maintenance page.
    /// \param now Current time.
    /// \return Claim for admission, absence for unavailable work or storage error.
    [[nodiscard]] Result<std::optional<DeliveryTicket>> claim(std::string_view id, std::int64_t now);

    /// \brief Reschedules a failed preflight without authorizing or admitting the operation.
    /// \param ticket Live pre-dispatch claim, invalidated on success.
    /// \param now Current time.
    /// \param retry_after Minimum delay in seconds from a failed lookup.
    /// \return Bounded retry or exhausted failure; rejects stale and admitted tickets.
    [[nodiscard]] Result<OutboxEffectState> defer(const DeliveryTicket& ticket, std::int64_t now,
                                                std::uint32_t retry_after = 0);

    /// \brief Releases an unadmitted claim on scheduler yield or local cancellation.
    /// \param ticket Exact live claim. A stale or admitted claim cannot be released.
    /// \param now Current Unix seconds.
    /// \return Pending behind a one-second delay, without charging a network
    /// attempt. Failed preflight requests must use defer() instead.
    [[nodiscard]] Result<OutboxEffectState> yield_claim(const DeliveryTicket& ticket, std::int64_t now);

    /// \brief Fences a claim, checks policy and commits DispatchAdmitted before I/O.
    /// \param ticket Exact claimed identity, token and row revision.
    /// \param now Current time.
    /// \return One authorized request only after confirmed commit, otherwise error.
    [[nodiscard]] Result<AdmittedEffect> admit(const DeliveryTicket& ticket, std::int64_t now);

    /// \brief Withdraws a pre-dispatch claim on authoritative evidence of an external override.
    /// \param ticket Exact live claim, never an admitted operation.
    /// \param now Current time.
    /// \return A committed override without success, trust or a compensating remote call.
    [[nodiscard]] Result<Decision> supersede(const DeliveryTicket& ticket, std::int64_t now);

    /// \brief Fences delivery evidence and advances state or preserves uncertainty.
    /// \pre Call only after transport completion, even for cancelled or stale
    /// admissions. The exact ticket releases local ownership even on stale CAS.
    /// \param ticket Exact dispatch admission evidence.
    /// \param evidence Authoritative result, never derived from HTTP status alone.
    /// \param now Current time.
    /// \return Recorded outbox outcome, or explicit conflict, storage or stale-lease error.
    [[nodiscard]] Result<OutboxEffectState> complete(const DeliveryTicket& ticket,
                                                    DeliveryEvidence evidence, std::int64_t now);

private:
    VerificationRepository& m_repository;
    IStorageBackend& m_backend;
    Scope m_scope;
    IRandomSource& m_random;
    const ChallengeRenderer& m_renderer;
};

} // namespace imtg::moderation

#endif
