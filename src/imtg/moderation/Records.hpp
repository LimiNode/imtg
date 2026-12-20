#ifndef IMTG_MODERATION_RECORDS_HPP
#define IMTG_MODERATION_RECORDS_HPP

/// \file imtg/moderation/Records.hpp
/// \brief Standalone, scoped records of the optional imtg::moderation target.

#include <imtg/storage.hpp>
#include <imtg/telegram/data.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace imtg::moderation {

/// \brief Trusted bot and moderated chat, not a temporary private contact.
struct Scope {
    BotId bot; ///< Authenticated bot.
    ChatId chat; ///< Configured target group.
};

/// \brief Accepted source events for new challenges.
enum class VerificationMode { JoinRequest, PostJoin, Both };
/// \brief Supported source of a newcomer.
enum class SourceKind { JoinRequest, PostJoin };
/// \brief Fixed puzzle vocabulary.
enum class ChallengeType { Digits, Word };
/// \brief Presets enabled by a policy; Both selects one at creation.
enum class Presets { Digits, Word, Both };
/// \brief Closed language choice for the NFC word dictionary and prompts.
enum class Locale { English, Russian };
/// \brief Whether an incorrect button clears progress.
enum class ResetPolicy { KeepProgress, Restart };
/// \brief Post-join failure either bans or removes and conditionally unbans.
enum class FailureAction { Ban, Remove };
/// \brief Bots are never presented with human-oriented challenges.
enum class BotAccountPolicy { Ignore, Reject };

/// \brief Versioned per-chat policy. Disabled and dry-run by default.
struct ModerationPolicyRecord {
    Scope scope; ///< Trusted owner.
    StorageRevision revision{}; ///< Expected row revision, zero on first creation.
    bool enabled{}; ///< Enables handling of new arrivals.
    bool dry_run = true; ///< Record observations without remote moderation.
    VerificationMode verification_mode = VerificationMode::Both; ///< Allowed entry flows.
    Presets enabled_challenge_types = Presets::Digits; ///< Allowed puzzles.
    Locale locale = Locale::English; ///< Built-in dictionary.
    std::uint32_t timeout = 30; ///< Application deadline in seconds.
    std::uint32_t max_attempts = 3; ///< Wrong choices allowed before failure.
    ResetPolicy reset_policy = ResetPolicy::Restart; ///< Wrong-choice behavior.
    FailureAction failure_action = FailureAction::Remove; ///< Post-join sanction.
    std::uint32_t trust_ttl = 86400; ///< Trust duration in seconds; zero disables automatic trust.
    std::uint32_t max_active_challenges = 64; ///< Per-chat capacity, at most 256.
    std::uint32_t max_challenges_per_user_window = 3; ///< Admissions per user per window.
    std::uint32_t window_seconds = 600; ///< Fixed admission window.
    bool admin_bypass = true; ///< Ignore privileged accounts; otherwise escalate to an operator.
    BotAccountPolicy bot_account_policy = BotAccountPolicy::Ignore; ///< Handling of real bots.
};

/// \brief Persisted verification lifecycle; only confirmed operations reach success states.
enum class ChallengeStatus {
    RestrictionPlanned, ChallengePlanned, KeyboardPlanned, AwaitingInput,
    ApprovalPlanned, DeclinePlanned, ReleasePlanned, SanctionPlanned,
    UnbanPlanned, Approved, Declined, Trusted, Banned, Removed,
    Overridden, Failed, UnknownOutcome, Restored
};

/// \brief Stored puzzle; each button has a distinct glyph and selectable position.
struct SequenceChallenge {
    ChallengeType type = ChallengeType::Digits; ///< Selected built-in preset.
    std::vector<std::string> expected_sequence; ///< Goal glyphs, never in callback data.
    std::vector<std::string> permutation; ///< Persisted visual order including decoys.
    std::uint32_t progress{}; ///< Count of accepted choices.
    std::uint32_t attempts{}; ///< Count of wrong choices.
    std::uint16_t generation = 1; ///< Keyboard revision independent of delivery CAS.
};

/// \brief Durable challenge and frozen rules for one source event.
struct NewcomerChallengeRecord {
    std::string id; ///< 96-bit random identifier in lowercase hexadecimal.
    ModerationPolicyRecord policy; ///< Origin scope, policy revision and frozen rules.
    UserId user; ///< Numeric subject.
    std::int64_t source_update_id{}; ///< Deduplication identity at creation.
    SourceKind source{}; ///< Join request or post-join membership.
    ChallengeStatus status = ChallengeStatus::ChallengePlanned; ///< Last committed decision.
    SequenceChallenge puzzle; ///< Persisted puzzle, never shown on immediate bypass or rejection.
    StorageRevision revision{}; ///< Authoritative row revision, not serialized inside the value.
    std::int64_t created_at{}; ///< Unix seconds.
    std::int64_t expires_at{}; ///< Exclusive deadline in Unix seconds.
    ChatId message_chat_id; ///< Private contact or supergroup.
    std::int64_t message_id{}; ///< Zero until Telegram confirms the initial send.
    telegram::data::ChatPermissions previous_permissions; ///< Exact independent flags or lift sentinel.
    std::int64_t previous_until{}; ///< Previous restriction expiry, zero for permanent or unrestricted.
    std::int64_t restriction_until{}; ///< Separate server-side safety deadline.
    bool grant_trust{}; ///< Set on puzzle success, applied only after confirmed delivery.
    bool restricted{}; ///< True after restriction confirmation until release or removal.
};

/// \brief Verification or explicitly authorized operator trust for a scoped subject.
struct NewcomerTrustRecord {
    Scope scope; ///< Owning bot and group.
    UserId user; ///< Subject.
    bool trusted{}; ///< False records revocation.
    std::int64_t passed_at{}; ///< Last grant or revocation in Unix seconds.
    std::int64_t expires_at{}; ///< Exclusive end of trust.
    ChallengeType type{}; ///< Preset when the grant came from a challenge.
    bool administrative{}; ///< Distinguishes operator decisions from puzzle results.
    StorageRevision revision{}; ///< Current storage generation.
};

/// \brief Typed operations sharing the existing transactional outbox lifecycle.
enum class Operation {
    Send, Edit, Answer, Approve, Decline, Restrict, Restore, Ban, Unban, Delete
};

/// \brief Technical audit events; not a chat history.
enum class JournalEvent {
    PolicyChanged, Created, DryRun, Passed, Failed, Expired, AdminOverride,
    Admitted, Confirmed, Retry, Rejected, UnknownOutcome, MissingRights
};

/// \brief One ordered decision or delivery fact with no credentials or message content.
struct ModerationJournalRecord {
    Scope scope; ///< Journal namespace.
    std::uint64_t sequence{}; ///< Strictly increasing cursor for this scope.
    std::int64_t time{}; ///< Unix seconds.
    JournalEvent event{}; ///< Decision or outcome.
    UserId user; ///< Subject, if any.
    UserId actor; ///< Operator, if any.
    std::string challenge_id; ///< Challenge when relevant.
    std::optional<Operation> operation; ///< External effect when relevant.
};

} // namespace imtg::moderation

#endif
