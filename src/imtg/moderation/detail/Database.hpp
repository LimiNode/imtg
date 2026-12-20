#ifndef IMTG_MODERATION_DETAIL_DATABASE_HPP
#define IMTG_MODERATION_DETAIL_DATABASE_HPP

// Private leaf; include the moderation umbrella first.
#include <map>
#include <utility>

namespace imtg::moderation::detail {

struct Failure {
    Error error;
};

inline void require(bool condition, ErrorCode code = ErrorCode::InvalidArgument)
{
    if (!condition) {
        throw Failure{Error{code, "guardian invariant rejected"}};
    }
}

template<typename T>
T take(Result<T> value)
{
    if (!value) {
        throw Failure{value.error()};
    }
    return std::move(value).value();
}

inline void check_time(std::int64_t now)
{
    require(now > 0 && now <= 253402300799LL);
}

struct Active {
    std::map<std::uint64_t, std::string> users;
    StorageRevision revision{};
};

struct Window {
    std::int64_t start{};
    std::uint32_t count{};
    StorageRevision revision{};
};

struct Work {
    std::string id;
    Operation operation{};
    StorageRevision challenge_revision{};
    OutboxEffectState state = OutboxEffectState::Pending;
    ClaimToken token;
    unsigned attempts{};
    std::int64_t lease{};
    std::int64_t due{};
    std::int64_t deadline{};
    std::string query;
    std::string notification;
    StorageRevision revision{};
};

bool same(Scope left, Scope right) noexcept;
bool valid_policy(const ModerationPolicyRecord& policy) noexcept;

class Database {
public:
    Database(ITransaction& transaction, Scope scope);
    std::optional<ModerationPolicyRecord> policy();
    void save(const ModerationPolicyRecord& record);
    Active active();
    void save(Active& record);
    Window window(UserId user);
    void save(UserId user, const Window& record);
    std::optional<NewcomerTrustRecord> trust(UserId user);
    void save(const NewcomerTrustRecord& record);
    std::optional<NewcomerChallengeRecord> find(std::string_view id);
    NewcomerChallengeRecord challenge(std::string_view id);
    void save(NewcomerChallengeRecord& record);
    std::optional<Work> work(std::string_view id);
    void save(Work& work);
    void erase(const Work& work);
    std::vector<std::string> auxiliary(char prefix, std::size_t limit);
    bool seen(std::int64_t update, UserId user);
    void remember(std::int64_t update, UserId user);
    void log(JournalEvent event, std::int64_t time, UserId user = {},
             std::string_view id = {}, std::optional<Operation> operation = {}, UserId actor = {});
    std::vector<ModerationJournalRecord> journal(std::uint64_t after, std::size_t limit);

private:
    std::optional<StorageRecord> read(const std::string& key, bool outbox = false);
    StorageRevision put(const std::string& key, const std::string& bytes,
                        StorageRevision revision, bool outbox = false);
    ITransaction& m_tx;
    Scope m_scope;
    std::string m_prefix;
};

template<typename T, typename Function>
Result<T> transaction(IStorageBackend& backend, Scope scope, Function function,
                      TransactionMode mode = TransactionMode::ReadWrite)
{
    try {
        auto unit = take(UnitOfWork::begin(backend, mode));
        Database db(*unit.transaction(), scope);
        T result = function(db);
        if (mode == TransactionMode::ReadWrite) {
            const auto outcome = unit.commit();
            if (outcome.outcome == CommitOutcome::Unknown) {
                return Error{ErrorCode::StorageUnknownCommit, "inspect guardian records"};
            }
            if (outcome.outcome != CommitOutcome::Committed) {
                return outcome.error.value_or(Error{outcome.outcome == CommitOutcome::RejectedConflict
                    ? ErrorCode::StorageConflict : ErrorCode::StorageUnavailable, "guardian commit failed"});
            }
        }
        return result;
    } catch (const Failure& failure) {
        return failure.error;
    }
}

} // namespace imtg::moderation::detail

#endif
