#ifndef IMTG_MODERATION_DETAIL_TRANSITIONS_HPP
#define IMTG_MODERATION_DETAIL_TRANSITIONS_HPP

// Private leaf; include the moderation umbrella and Database.hpp first.
namespace imtg::moderation::detail {

std::optional<Operation> operation_for(ChallengeStatus status);
bool in_flight(const Work& work) noexcept;
bool expire_if_due(Database& db, NewcomerChallengeRecord& record, std::int64_t now, bool disabled);
void plan(Database& db, NewcomerChallengeRecord& record, ChallengeStatus status);
void finish(Database& db, NewcomerChallengeRecord& record, ChallengeStatus status,
            bool cleanup = true);
void fail_challenge(Database& db, NewcomerChallengeRecord& record, std::int64_t now,
                    JournalEvent event);
void grant(Database& db, const ModerationPolicyRecord& policy, UserId user,
           std::int64_t now, bool trusted, bool administrative, ChallengeType type);

} // namespace imtg::moderation::detail

#endif
