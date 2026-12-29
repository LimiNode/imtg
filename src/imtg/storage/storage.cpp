#include <imtg/storage.hpp>
#include "detail/outbox_due.hpp"

#include <algorithm>
#include <functional>
#include <limits>
#include <utility>

namespace imtg {

namespace {

constexpr std::size_t max_scan_page = 4096;

Error storage_error(ErrorCode code, const char* message)
{
    return Error{code, message};
}

} // namespace

Result<std::optional<StorageBytes>> OutboxDueIndex::project(
    std::string_view id, std::string_view bytes) const
{
    if (!m_project) return storage_error(ErrorCode::StorageSchemaFailure, "outbox index is disabled");
    return m_project(id, bytes);
}

Result<OutboxIndexCheck> OutboxDueIndex::verify_page(
    ITransaction& tx, std::size_t limit, std::string_view continuation) const
{
    if (!epoch() || tx.outbox_due_epoch() != epoch()) {
        return storage_error(ErrorCode::StorageSchemaFailure, "outbox index is not admitted");
    }
    if (!limit || limit > max_scan_page) {
        return storage_error(ErrorCode::InvalidArgument, "invalid outbox audit limit");
    }
    // Distinct from the claim cursor; verification also visits future keys.
    std::string tag{"ODV1"};
    for (unsigned i = 0; i != 8; ++i) {
        tag.push_back(static_cast<char>((epoch() >> (56 - i * 8)) & 0xff));
    }
    bool by_hint = true;
    std::string_view after;
    if (!continuation.empty()) {
        if (continuation.size() <= tag.size() || continuation.substr(0, tag.size()) != tag
            || (continuation[tag.size()] != 'H' && continuation[tag.size()] != 'C')) {
            return storage_error(ErrorCode::InvalidEncoding, "invalid outbox audit cursor");
        }
        by_hint = continuation[tag.size()] == 'H';
        after = continuation.substr(tag.size() + 1);
    }
    auto page = tx.scan_page(by_hint ? "outbox_due" : "outbox_effects", after, limit);
    if (!page) return page.error();
    OutboxIndexCheck result;
    for (const auto& entry : page.value().entries) {
        ++result.examined;
        if (by_hint && entry.key.size() <= 8) {
            return storage_error(ErrorCode::StorageSerializationFailure, "invalid outbox hint key");
        }
        const auto id = std::string_view(entry.key).substr(by_hint ? 8 : 0);
        const auto report = [&](OutboxIndexIssue issue) {
            result.issue = issue;
            result.id = id;
            return result;
        };
        if (by_hint) {
            const auto row = tx.read("outbox_effects", id);
            if (!row) return row.error();
            if (!row.value()) return report(OutboxIndexIssue::Orphan);
            const auto expected = project(id, row.value()->value);
            if (!expected) return expected.error();
            if (!expected.value()) return report(OutboxIndexIssue::Stale);
            if (*expected.value() != entry.key) {
                const auto other = tx.read("outbox_due", *expected.value());
                if (!other) return other.error();
                return report(other.value() ? OutboxIndexIssue::Duplicate : OutboxIndexIssue::Deadline);
            }
            if (row.value()->revision != entry.record.revision) return report(OutboxIndexIssue::Revision);
        } else {
            const auto expected = project(id, entry.record.value);
            if (!expected) return expected.error();
            if (!expected.value()) continue;
            const auto hint = tx.read("outbox_due", *expected.value());
            if (!hint) return hint.error();
            if (!hint.value()) return report(OutboxIndexIssue::Missing);
            if (hint.value()->revision != entry.record.revision) return report(OutboxIndexIssue::Revision);
        }
    }
    if (page.value().resume_after) {
        result.continuation = tag + (by_hint ? 'H' : 'C') + *page.value().resume_after;
    } else if (page.value().entries.size() == limit) {
        result.continuation = tag + (by_hint ? 'H' : 'C') + page.value().entries.back().key;
    } else if (by_hint) {
        result.continuation = tag + 'C';
    }
    return result;
}

Result<detail::DueChange> detail::plan_due_change(
    ITransaction& transaction, const OutboxDueIndex& index, std::string_view id,
    std::optional<std::string_view> before, StorageRevision observed,
    std::optional<std::string_view> after, StorageRevision revision)
{
    DueChange change;
    if (before) {
        auto old = index.project(id, *before);
        if (!old) return old.error();
        change.erase = std::move(old).value();
    }
    if (after) {
        auto next = index.project(id, *after);
        if (!next) return next.error();
        change.put = std::move(next).value();
    }
    if (change.erase) {
        const auto hint = transaction.read("outbox_due", *change.erase);
        if (!hint) return hint.error();
        if (!hint.value() || hint.value()->revision != observed) {
            return storage_error(ErrorCode::StorageSerializationFailure,
                                 "missing or stale previous outbox deadline");
        }
    }
    if (change.put == change.erase) {
        change.erase.reset();
        if (revision == observed) change.put.reset();
    } else if (change.put) {
        const auto hint = transaction.read("outbox_due", *change.put);
        if (!hint) return hint.error();
        if (hint.value()) {
            return storage_error(ErrorCode::StorageSerializationFailure,
                                 "unexpected destination outbox deadline");
        }
    }
    return change;
}

Result<StorageRevision> next_storage_revision(StorageRevision current)
{
    if (current == std::numeric_limits<StorageRevision>::max()) {
        return storage_error(ErrorCode::StorageRevisionExhausted,
                             "storage revision space is exhausted");
    }
    return current + 1;
}

UnitOfWork::~UnitOfWork()
{
    if (m_transaction != nullptr && m_transaction->state() == TransactionState::Active) {
        m_transaction->rollback();
    }
}

UnitOfWork& UnitOfWork::operator=(UnitOfWork&& other) noexcept
{
    if (this == &other) return *this;
    if (m_transaction != nullptr && m_transaction->state() == TransactionState::Active) {
        m_transaction->rollback();
    }
    m_transaction = std::move(other.m_transaction);
    return *this;
}

Result<UnitOfWork> UnitOfWork::begin(IStorageBackend& backend, TransactionMode mode)
{
    auto transaction = backend.begin_transaction(mode);
    if (!transaction) {
        return transaction.error();
    }
    return UnitOfWork(std::move(transaction).value());
}

CommitResult UnitOfWork::commit()
{
    if (!m_transaction) {
        return CommitResult{CommitOutcome::Failed,
                            storage_error(ErrorCode::InvalidState, "unit of work is empty")};
    }
    return m_transaction->commit();
}

void UnitOfWork::rollback() noexcept
{
    if (m_transaction != nullptr && m_transaction->state() == TransactionState::Active) {
        m_transaction->rollback();
    }
}

class InMemoryStorageBackend::Transaction final : public ITransaction {
public:
    using RecordMap = std::map<RecordKey, StoredRecord, RecordKeyLess>;

    Transaction(InMemoryStorageBackend& backend, TransactionMode mode, RecordMap snapshot,
                std::thread::id owner)
        : m_backend(backend), m_mode(mode), m_snapshot(std::move(snapshot)), m_owner(owner)
    {
    }

    TransactionMode mode() const noexcept override { return m_mode; }
    TransactionState state() const noexcept override { return m_state; }
    std::uint64_t outbox_due_epoch() const noexcept override
    {
        return m_backend.m_schema.outbox_due.epoch();
    }

    Result<std::optional<StorageRecord>> read_outbox_candidate(std::string_view key) override
    {
        // The snapshot is already owned. Bound the total candidate bytes
        // passed to the domain decoder regardless of the claim page size.
        auto row = read("outbox_effects", key);
        if (!row || !row.value()) return row;
        const auto size = row.value()->value.size();
        if (key.size() > m_candidate_bytes || size > m_candidate_bytes - key.size()) {
            m_candidate_bytes = 0;
            return storage_error(ErrorCode::StorageReadLimitExceeded,
                                 "outbox candidate budget exhausted");
        }
        m_candidate_bytes -= key.size() + size;
        return row;
    }

    Result<std::optional<StorageRecord>> read(std::string_view name_space,
                                              std::string_view key) override
    {
        const auto precondition = check_active();
        if (!precondition) return precondition.error();
        if (outbox_due_epoch() && (name_space == "render_intents_due"
            || (name_space == "outbox_due" && key.size() <= 8))) {
            return storage_error(ErrorCode::InvalidArgument, "invalid derived point lookup");
        }
        const auto identity = make_key(name_space, key);
        if (!identity) return identity.error();
        const auto pending = m_writes.find(identity.value());
        if (pending != m_writes.end()) {
            if (!pending->second.value.has_value()) return std::optional<StorageRecord>{};
            return std::optional<StorageRecord>{StorageRecord{
                *pending->second.value, pending->second.resulting_revision}};
        }
        const auto found = m_snapshot.find(identity.value());
        if (found == m_snapshot.end() || !found->second.value.has_value()) {
            return std::optional<StorageRecord>{};
        }
        return std::optional<StorageRecord>{StorageRecord{
            *found->second.value, found->second.revision}};
    }

    Result<std::vector<StorageScanEntry>> scan(std::string_view name_space,
                                               std::string_view continuation,
                                               std::size_t limit) override
    {
        auto page = scan_range_page(name_space, continuation, {}, limit);
        if (!page) return page.error();
        return std::move(page).value().entries;
    }

    Result<StorageScanPage> scan_range_page(std::string_view name_space,
                                            std::string_view continuation,
                                            std::string_view through, std::size_t limit) override
    {
        const auto precondition = check_active();
        if (!precondition) return precondition.error();
        if (name_space.empty() || limit == 0 || limit > max_scan_page
            || (outbox_due_epoch() && name_space == "render_intents_due")
            || (!through.empty() && continuation > through)) {
            return storage_error(ErrorCode::InvalidArgument,
                                 "invalid scan namespace, range or limit");
        }
        std::vector<StorageScanEntry> entries;
        entries.reserve(limit);
        const RecordKey lower_bound_key{std::string(name_space), std::string(continuation)};
        auto snapshot_it = m_snapshot.lower_bound(lower_bound_key);
        auto writes_it = m_writes.lower_bound(lower_bound_key);
        if (snapshot_it != m_snapshot.end() && snapshot_it->first.name_space == name_space
            && snapshot_it->first.key == continuation) {
            ++snapshot_it;
        }
        if (writes_it != m_writes.end() && writes_it->first.name_space == name_space
            && writes_it->first.key == continuation) {
            ++writes_it;
        }
        const auto advance_snapshot = [&]() {
            while (snapshot_it != m_snapshot.end()
                   && snapshot_it->first.name_space != name_space) {
                if (snapshot_it->first.name_space > name_space) break;
                ++snapshot_it;
            }
        };
        const auto advance_writes = [&]() {
            while (writes_it != m_writes.end()
                   && writes_it->first.name_space != name_space) {
                if (writes_it->first.name_space > name_space) break;
                ++writes_it;
            }
        };
        advance_snapshot();
        advance_writes();
        while (entries.size() < limit) {
            const bool snapshot_match = snapshot_it != m_snapshot.end()
                && snapshot_it->first.name_space == name_space
                && snapshot_it->first.key > continuation;
            const bool writes_match = writes_it != m_writes.end()
                && writes_it->first.name_space == name_space
                && writes_it->first.key > continuation;
            if (!snapshot_match && !writes_match) break;

            RecordKey key;
            if (!writes_match || (snapshot_match && snapshot_it->first.key < writes_it->first.key)) {
                key = snapshot_it->first;
            } else {
                key = writes_it->first;
            }
            if (!through.empty() && key.key > through) break;
            const auto visible = read(name_space, key.key);
            if (!visible) return visible.error();
            if (visible.value()) entries.push_back(StorageScanEntry{key.key, *visible.value()});
            while (snapshot_it != m_snapshot.end() && snapshot_it->first == key) ++snapshot_it;
            while (writes_it != m_writes.end() && writes_it->first == key) ++writes_it;
        }
        return StorageScanPage{std::move(entries), std::nullopt};
    }

    Result<void> watch(std::string_view name_space, std::string_view key,
                       StorageRevision expected_revision) override
    {
        const auto precondition = check_active();
        if (!precondition) return precondition.error();
        // A physically erased hint cannot fence absence across a move and back.
        if (outbox_due_epoch() && (name_space == "outbox_due" || name_space == "render_intents_due")) {
            return storage_error(ErrorCode::InvalidArgument, "watch the canonical record, not its index");
        }
        const auto identity = make_key(name_space, key);
        if (!identity) return identity.error();
        const auto pending = m_writes.find(identity.value());
        const auto found = m_snapshot.find(identity.value());
        const auto visible_revision = pending != m_writes.end()
            ? pending->second.resulting_revision
            : (found == m_snapshot.end() ? StorageRevision{0} : found->second.revision);
        if (visible_revision != expected_revision) {
            return storage_error(ErrorCode::StorageConflict, "read dependency is stale");
        }
        // A dependency observed after our own write is fenced against that
        // write's original backend generation, not its candidate revision.
        // This keeps watch-before-write and watch-after-write equivalent while
        // preserving concurrent-writer conflict detection.
        m_dependencies[identity.value()] = pending != m_writes.end()
            ? pending->second.expected_revision : expected_revision;
        return Result<void>();
    }

    Result<StorageRevision> create_if_absent(std::string_view name_space,
                                              std::string_view key,
                                              std::string_view value) override
    {
        return stage(name_space, key, value, std::nullopt);
    }

    Result<StorageRevision> write(std::string_view name_space,
                                  std::string_view key,
                                  std::string_view value,
                                  StorageRevision expected_revision) override
    {
        return stage(name_space, key, value, expected_revision);
    }

    Result<void> erase(std::string_view name_space,
                       std::string_view key,
                       StorageRevision expected_revision) override
    {
        const auto result = stage(name_space, key, std::nullopt, expected_revision);
        if (!result) return result.error();
        return {};
    }

    CommitResult commit() override
    {
        const auto precondition = check_active();
        if (!precondition) {
            if (m_state == TransactionState::Unknown) {
                return CommitResult{CommitOutcome::Unknown,
                                    storage_error(ErrorCode::StorageUnknownCommit,
                                                  "commit outcome remains unknown")};
            }
            return CommitResult{CommitOutcome::Failed, precondition.error()};
        }
        if (m_mode == TransactionMode::ReadOnly && !m_writes.empty()) {
            return failed(storage_error(ErrorCode::StorageReadOnly,
                                         "read-only transaction cannot write"));
        }
        std::lock_guard<std::mutex> lock(m_backend.m_mutex);
        for (const auto& dependency : m_dependencies) {
            const auto found = m_backend.m_records.find(dependency.first);
            const auto current_revision = found == m_backend.m_records.end()
                ? StorageRevision{0} : found->second.revision;
            if (current_revision != dependency.second) {
                return conflict();
            }
        }
        if (m_writes.empty()) {
            // A watch-only commit validates dependencies under the same lock but
            // does not copy/publish records or consume publication injection.
            m_state = TransactionState::Committed;
            return CommitResult{CommitOutcome::Committed, std::nullopt};
        }

        if (m_backend.m_failure_injection.unknown_before_publish) {
            m_backend.m_failure_injection.unknown_before_publish = false;
            m_state = TransactionState::Unknown;
            return CommitResult{CommitOutcome::Unknown,
                                storage_error(ErrorCode::StorageUnknownCommit,
                                              "commit outcome is unknown")};
        }
        if (m_backend.m_failure_injection.fail_before_publish) {
            m_backend.m_failure_injection.fail_before_publish = false;
            m_state = TransactionState::RolledBack;
            return failed(storage_error(ErrorCode::StorageUnavailable,
                                         "commit failed before publication"));
        }
        for (const auto& entry : m_writes) {
            const auto found = m_backend.m_records.find(entry.first);
            const auto current_revision = found == m_backend.m_records.end()
                ? StorageRevision{0} : found->second.revision;
            if (current_revision != entry.second.expected_revision) {
                return conflict();
            }
        }
        try {
            RecordMap next(m_backend.m_records);
            for (const auto& entry : m_writes) {
                if (outbox_due_epoch() && entry.first.name_space == "outbox_due"
                    && !entry.second.value) {
                    next.erase(entry.first);
                    continue;
                }
                next[entry.first] = StoredRecord{
                    entry.second.value, entry.second.resulting_revision};
            }
            m_backend.m_records.swap(next);
        } catch (const std::exception& exception) {
            return failed(storage_error(ErrorCode::StorageUnavailable, exception.what()));
        } catch (...) {
            return failed(storage_error(ErrorCode::StorageUnavailable,
                                         "commit publication preparation failed"));
        }
        if (m_backend.m_failure_injection.unknown_after_publish) {
            m_backend.m_failure_injection.unknown_after_publish = false;
            m_state = TransactionState::Unknown;
            return CommitResult{CommitOutcome::Unknown,
                                storage_error(ErrorCode::StorageUnknownCommit,
                                              "commit acknowledgement was lost")};
        }
        m_state = TransactionState::Committed;
        return CommitResult{CommitOutcome::Committed, std::nullopt};
    }

    void rollback() noexcept override
    {
        if (m_state == TransactionState::Active && std::this_thread::get_id() == m_owner) {
            m_writes.clear();
            m_state = TransactionState::RolledBack;
        }
    }

private:
    struct Pending {
        std::optional<StorageBytes> value;
        StorageRevision expected_revision{};
        StorageRevision resulting_revision{};
    };

    struct VisibleState {
        std::optional<StorageBytes> value;
        StorageRevision revision{};
    };

    Result<void> check_active() const
    {
        if (std::this_thread::get_id() != m_owner) {
            return storage_error(ErrorCode::StoragePermissionDenied,
                                 "transaction belongs to another thread");
        }
        if (m_state != TransactionState::Active) {
            return storage_error(ErrorCode::InvalidState, "transaction is not active");
        }
        return Result<void>();
    }

    Result<void> check_write() const
    {
        const auto active = check_active();
        if (!active) return active.error();
        if (m_mode == TransactionMode::ReadOnly) {
            return storage_error(ErrorCode::StorageReadOnly,
                                 "read-only transaction cannot write");
        }
        return Result<void>();
    }

    Result<StorageRevision> stage(std::string_view name_space, std::string_view key,
                                  std::optional<std::string_view> value,
                                  std::optional<StorageRevision> expected)
    {
        const auto precondition = check_write();
        if (!precondition) return precondition.error();
        if (outbox_due_epoch() && (name_space == "outbox_due" || name_space == "render_intents_due")) {
            rollback();
            return storage_error(ErrorCode::StoragePermissionDenied, "derived keys are read-only");
        }
        const auto identity = make_key(name_space, key);
        if (!identity) return identity.error();
        const auto& id = identity.value();
        const auto visible = visible_state(id);
        if (!expected && visible.value) {
            return storage_error(ErrorCode::StorageConflict, "record already exists");
        }
        if (expected && !visible.value) {
            return storage_error(ErrorCode::StorageNotFound, "record does not exist");
        }
        if (expected && (visible.revision != *expected || !*expected)) {
            return storage_error(ErrorCode::StorageConflict, "record revision is stale");
        }
        const auto base = base_revision(id);
        const auto revision = next_storage_revision(base);
        if (!revision) return revision.error();
        const auto prepared = prepare_write();
        if (!prepared) return prepared.error();
        try {
            if (outbox_due_epoch() && name_space == "outbox_effects") {
                const auto plan = detail::plan_due_change(*this, m_backend.m_schema.outbox_due,
                    key, visible.value, visible.revision, value, revision.value());
                if (!plan) {
                    rollback();
                    return plan.error();
                }
                if (plan.value().erase) {
                    set_pending({"outbox_due", *plan.value().erase}, std::nullopt, 0);
                }
                if (plan.value().put) {
                    set_pending({"outbox_due", *plan.value().put}, std::string_view{}, revision.value());
                }
            }
            set_pending(id, value, revision.value());
            return revision.value();
        } catch (...) {
            rollback();
            throw;
        }
    }

    void set_pending(const RecordKey& id, std::optional<std::string_view> value,
                     StorageRevision revision)
    {
        if (!value && !snapshot_has_value(id)) {
            m_writes.erase(id);
            return;
        }
        const auto base = base_revision(id);
        m_writes.insert_or_assign(id, Pending{std::optional<StorageBytes>{value}, base, revision});
    }

    Result<void> prepare_write()
    {
        std::lock_guard<std::mutex> lock(m_backend.m_mutex);
        if (m_backend.m_failure_injection.fail_write_set_preparation) {
            m_backend.m_failure_injection.fail_write_set_preparation = false;
            return storage_error(ErrorCode::StorageUnavailable,
                                 "write-set preparation failed");
        }
        return Result<void>();
    }

    Result<RecordKey> make_key(std::string_view name_space, std::string_view key) const
    {
        if (name_space.empty() || key.empty()) {
            return storage_error(ErrorCode::InvalidArgument, "storage identity is empty");
        }
        return RecordKey{std::string(name_space), std::string(key)};
    }

    VisibleState visible_state(const RecordKey& key) const
    {
        const auto pending = m_writes.find(key);
        if (pending != m_writes.end()) {
            return VisibleState{
                pending->second.value, pending->second.resulting_revision};
        }
        const auto found = m_snapshot.find(key);
        if (found == m_snapshot.end()) return VisibleState{};
        return VisibleState{found->second.value, found->second.revision};
    }

    StorageRevision base_revision(const RecordKey& key) const noexcept
    {
        const auto pending = m_writes.find(key);
        if (pending != m_writes.end()) return pending->second.expected_revision;
        const auto found = m_snapshot.find(key);
        return found == m_snapshot.end() ? StorageRevision{0} : found->second.revision;
    }

    bool snapshot_has_value(const RecordKey& key) const noexcept
    {
        const auto found = m_snapshot.find(key);
        return found != m_snapshot.end() && found->second.value.has_value();
    }

    CommitResult failed(Error error)
    {
        m_state = TransactionState::RolledBack;
        return CommitResult{CommitOutcome::Failed, std::move(error)};
    }

    CommitResult conflict()
    {
        m_state = TransactionState::RolledBack;
        return CommitResult{CommitOutcome::RejectedConflict,
                            storage_error(ErrorCode::StorageConflict,
                                          "transaction revision conflict")};
    }

    InMemoryStorageBackend& m_backend;
    TransactionMode m_mode;
    TransactionState m_state = TransactionState::Active;
    RecordMap m_snapshot;
    std::size_t m_candidate_bytes = 128 * 1024 * 1024;
    std::map<RecordKey, Pending, RecordKeyLess> m_writes;
    std::map<RecordKey, StorageRevision, RecordKeyLess> m_dependencies;
    std::thread::id m_owner;
};

InMemoryStorageBackend::InMemoryStorageBackend(StorageSchema schema)
    : m_schema(std::move(schema))
{
}

InMemoryStorageBackend::~InMemoryStorageBackend() = default;

Result<std::unique_ptr<ITransaction>> InMemoryStorageBackend::begin_transaction(
    TransactionMode mode)
{
    try {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_schema.migration_state != MigrationState::Stable) {
            return storage_error(ErrorCode::StorageSchemaFailure,
                                 "storage schema is not ready for transactions");
        }
        auto snapshot = std::map<RecordKey, StoredRecord, RecordKeyLess>(m_records);
        return std::unique_ptr<ITransaction>(
            new Transaction(*this, mode, std::move(snapshot), std::this_thread::get_id()));
    } catch (const std::exception& exception) {
        return storage_error(ErrorCode::StorageUnavailable, exception.what());
    } catch (...) {
        return storage_error(ErrorCode::StorageUnavailable, "transaction allocation failed");
    }
}

Result<StorageSchema> InMemoryStorageBackend::schema() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_schema;
}

Result<void> InMemoryStorageBackend::validate_schema(const StorageSchema& expected) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_schema == expected && m_schema.migration_state == MigrationState::Stable) {
        return Result<void>();
    }
    return storage_error(ErrorCode::StorageSchemaFailure, "storage schema is incompatible");
}

void InMemoryStorageBackend::set_failure_injection(InMemoryFailureInjection injection)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_failure_injection = injection;
}

std::size_t InMemoryStorageBackend::record_count() const noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return static_cast<std::size_t>(std::count_if(
        m_records.begin(), m_records.end(), [](const auto& entry) {
            return entry.second.value.has_value();
        }));
}

} // namespace imtg
