#ifndef IMTG_STORAGE_STORAGE_HPP
#define IMTG_STORAGE_STORAGE_HPP

/// \file imtg/storage/storage.hpp
/// \brief Standalone public component; no preceding umbrella include is required.

#include <imtg/core.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace imtg {

/// \brief Owning binary-safe storage value; embedded zero bytes are preserved.
using StorageBytes = std::string;
/// Zero means that a logical key has no generation; visible records always use non-zero values.
using StorageRevision = std::uint64_t;

/// \brief Returns the next non-zero record generation or a typed exhaustion error.
/// \param current Last generation, including a retained tombstone generation.
/// \return Next generation, or an error instead of wrapping to zero.
/// \thread_safety Safe to call concurrently.
[[nodiscard]] Result<StorageRevision> next_storage_revision(StorageRevision current);

/// \brief Snapshot access mode; read-only transactions cannot stage mutations.
enum class TransactionMode {
    ReadOnly,
    ReadWrite,
};

/// \brief Transaction lifecycle; terminal states reject further storage operations.
enum class TransactionState {
    Active,
    Committed,
    RolledBack,
    Unknown,
};

/// \brief Schema admission state; non-stable environments require recovery or migration.
enum class MigrationState {
    Stable,
    Migrating,
    RecoveryRequired,
};

/// \brief Publication evidence; Unknown requires authoritative inspection, not blind replay.
enum class CommitOutcome {
    Committed,
    RejectedConflict,
    Failed,
    Unknown,
};

/// \brief Terminal outcome of one transaction commit attempt.
struct CommitResult {
    CommitOutcome outcome; ///< Publication status; `Unknown` must never be retried blindly.
    std::optional<Error> error; ///< Diagnostic for non-committed outcomes.
};

/// \brief Value and non-zero generation visible in a transaction snapshot.
struct StorageRecord {
    StorageBytes value; ///< Backend-neutral record bytes.
    StorageRevision revision{}; ///< Optimistic-concurrency generation.
};

/// \brief One visible record returned by a bounded namespace scan.
struct StorageScanEntry {
    std::string key; ///< Canonical key of the visible record.
    StorageRecord record; ///< Value and generation observed in the snapshot.
};

/// \brief Visible rows plus physical progress when a scan cannot finish its page.
/// A short page with a resume key is not EOF, even if all visited rows were tombstones.
struct StorageScanPage {
    std::vector<StorageScanEntry> entries; ///< Owning visible rows in key order.
    /// Last examined logical key if a physical budget stopped this page. Start a
    /// new transaction strictly after this key only after consuming all entries.
    std::optional<std::string> resume_after;
};

/// \brief First inconsistent hint found during an explicit, bounded integrity pass.
enum class OutboxIndexIssue {
    None, ///< This page was consistent; follow any continuation before concluding.
    Missing, ///< A schedulable effect has no projected hint.
    Orphan, ///< A hint has no visible canonical record.
    Stale, ///< A hint remains for an inactive effect.
    Duplicate, ///< Both an obsolete and the expected position are present.
    Deadline, ///< Only an incorrect position is present.
    Revision, ///< The hint does not observe the visible generation.
};

/// \brief Diagnostic result for a single transaction of a bidirectional sweep.
struct OutboxIndexCheck {
    OutboxIndexIssue issue = OutboxIndexIssue::None; ///< First semantic error, if any.
    StorageBytes id; ///< Offending effect ID, empty on a clean page.
    std::size_t examined{}; ///< Number of visible entries checked in this page.
    std::optional<StorageBytes> continuation; ///< Opaque epoch-bound next position.
};

class ITransaction;

/// \brief Immutable, version-one outbox projection selected by OutboxRepository.
/// Default construction disables indexing. Copies own no application state;
/// projection performs local validation only and never calls into storage.
class OutboxDueIndex {
public:
    OutboxDueIndex() = default;

    /// \return Admitted schema epoch, or zero for the six-table profile.
    [[nodiscard]] std::uint64_t epoch() const noexcept { return m_epoch; }

    /// \brief Derives the physical hint position from a canonical effect.
    /// \param id Complete canonical effect identity.
    /// \param bytes Persisted envelope; borrowed only during this call.
    /// \return Owned key, absence for inactive work, or an identity/format error.
    [[nodiscard]] Result<std::optional<StorageBytes>> project(
        std::string_view id, std::string_view bytes) const;

    /// \brief Inspects a bounded page, first by hint and then by canonical effect.
    /// \param transaction Borrowed active snapshot using this indexed profile.
    /// \param limit Maximum visible entries examined, from one to 4096.
    /// \param continuation Empty to start, otherwise the previous successful position.
    /// \return First inconsistency or progress. Malformed bytes and storage failures
    /// return errors. No writes or dispatches. Only an exclusive offline sweep
    /// can certify completeness across multiple transactions.
    [[nodiscard]] Result<OutboxIndexCheck> verify_page(
        ITransaction& transaction, std::size_t limit, std::string_view continuation = {}) const;

private:
    friend class OutboxRepository;
    using Projection = Result<std::optional<StorageBytes>>(std::string_view, std::string_view);
    OutboxDueIndex(std::uint64_t epoch, Projection& project)
        : m_epoch(epoch), m_project(&project) {}

    std::uint64_t m_epoch = 0;
    Projection* m_project = nullptr;
};

/// \brief Version metadata governing backend admission and migrations.
struct StorageSchema {
    std::uint32_t profile_version{}; ///< Overall storage profile version.
    std::unordered_map<std::string, std::uint32_t> namespace_versions; ///< Per-namespace schemas.
    MigrationState migration_state = MigrationState::Stable; ///< Admission/recovery state.
    OutboxDueIndex outbox_due{}; ///< Explicit opt-in; epoch zero preserves the D2 format.

    /// \brief Compares all schema metadata fields.
    friend bool operator==(const StorageSchema& left, const StorageSchema& right)
    {
        return left.profile_version == right.profile_version
            && left.namespace_versions == right.namespace_versions
            && left.migration_state == right.migration_state
            && left.outbox_due.epoch() == right.outbox_due.epoch();
    }
};

/// \brief Thread-affine snapshot transaction with optimistic commit fencing.
/// \note The originating backend must outlive the transaction. Unless an implementation
/// documents otherwise, all operations are called from the creating thread.
class ITransaction {
public:
    virtual ~ITransaction() = default;

    /// \brief Identifies the snapshot's read-only outbox_due projection.
    /// \return Nonzero schema epoch if reads and ranges expose owned hint keys
    /// and observed row revisions, zero for legacy ID discovery. Wrappers must
    /// forward this capability together with the underlying read operations.
    [[nodiscard]] virtual std::uint64_t outbox_due_epoch() const noexcept { return 0; }

    /// \brief Reads a canonical effect selected by an indexed claim.
    /// \param key Full effect ID, without the deadline prefix.
    /// \return Owned row, absence, or StorageReadLimitExceeded before consuming
    /// the first candidate that does not fit the remaining transaction budget.
    /// \details Indexed backends and decorators must provide or forward this
    /// bounded lookup. Its cumulative allowance spans all claim pages, not
    /// independent point reads used by fencing, writes or progress records.
    [[nodiscard]] virtual Result<std::optional<StorageRecord>> read_outbox_candidate(
        std::string_view key)
    {
        (void)key;
        return Error{ErrorCode::StorageUnavailable, "bounded outbox candidate reads are unsupported"};
    }

    /// \brief Returns the read-only or read-write transaction mode.
    /// \return Mode selected at transaction creation.
    [[nodiscard]] virtual TransactionMode mode() const noexcept = 0;
    /// \brief Returns the current terminal or active state.
    /// \return Current transaction state.
    [[nodiscard]] virtual TransactionState state() const noexcept = 0;
    /// \brief Reads from the transaction snapshot, including pending local writes.
    /// \param name_space Namespace containing the record.
    /// \param key Canonical record key.
    /// \return The visible record, or an empty optional when absent.
    [[nodiscard]] virtual Result<std::optional<StorageRecord>> read(
        std::string_view name_space, std::string_view key) = 0;
    /// \brief Returns a bounded lexicographic page of visible records.
    /// \param name_space Namespace to enumerate.
    /// \param continuation Exclusive key cursor; empty starts at the first key.
    /// \param limit Maximum number of records to return; must be non-zero.
    /// \return At most `limit` entries and no hidden/tombstoned records.
    /// \note The page is snapshot-consistent. It is a scan primitive, not a
    /// predicate lock; callers must watch records whose revisions they claim.
    [[nodiscard]] virtual Result<std::vector<StorageScanEntry>> scan(
        std::string_view name_space, std::string_view continuation,
        std::size_t limit)
    {
        (void)name_space;
        (void)continuation;
        (void)limit;
        return Error{ErrorCode::StorageUnavailable,
                     "bounded scans are not supported by this backend"};
    }
    /// \brief Scans a visible page, allowing explicit progress across hidden records.
    /// \param name_space Logical namespace to scan.
    /// \param continuation Exclusive key, or empty to start at the beginning.
    /// \param limit Positive visible row limit, independent of physical work limits.
    /// \return On a physical stop, a strictly advancing resume key or a typed error
    /// if no progress was possible. Otherwise use normal scan length semantics.
    /// \note Resume in a fresh transaction; this does not preserve the old snapshot.
    /// Backends implementing only scan() never silently truncate a page.
    [[nodiscard]] virtual Result<StorageScanPage> scan_page(
        std::string_view name_space, std::string_view continuation, std::size_t limit)
    {
        auto rows = scan(name_space, continuation, limit);
        if (!rows) return rows.error();
        return StorageScanPage{std::move(rows).value(), std::nullopt};
    }

    /// \brief Scans a page in the bytewise interval (continuation, through].
    /// \param name_space Logical namespace containing both bounds.
    /// \param continuation Exclusive lower key, empty for the beginning.
    /// \param through Inclusive upper key, empty for the entire remaining namespace.
    /// \param limit Positive visible row limit, as for scan_page().
    /// \return A page with the same physical stop and resume rules as scan_page().
    /// A boundary probe may cost a probe, never the next range's records or bytes.
    /// Backends without bounded ranges must refuse a nonempty upper key.
    [[nodiscard]] virtual Result<StorageScanPage> scan_range_page(
        std::string_view name_space, std::string_view continuation,
        std::string_view through, std::size_t limit)
    {
        if (through.empty()) return scan_page(name_space, continuation, limit);
        return Error{ErrorCode::StorageUnavailable,
                     "bounded ranges are not supported by this backend"};
    }

    /// \brief Registers a compare-only dependency checked atomically at commit.
    /// \param name_space Namespace containing the record.
    /// \param key Canonical record key.
    /// \param expected_revision Transaction-visible revision to fence.
    /// \return Success when the visible revision matches, or a typed conflict.
    /// \note A pending local write is fenced against its original backend
    /// generation; this method never creates a write itself.
    /// With indexed discovery, watch canonical records only. Derived hints
    /// have no independent generation and cannot be watched, even when absent.
    [[nodiscard]] virtual Result<void> watch(
        std::string_view name_space, std::string_view key,
        StorageRevision expected_revision) {
        (void)name_space;
        (void)key;
        (void)expected_revision;
        return Error{ErrorCode::StorageUnavailable,
                     "compare-only read dependencies are not supported by this backend"};
    }
    /// \brief Creates a new key generation in the local write set.
    /// \param name_space Namespace containing the record.
    /// \param key Canonical record key, absent from the transaction snapshot.
    /// \param value Bytes to stage.
    /// \return Candidate committed revision or a typed conflict/error.
    [[nodiscard]] virtual Result<StorageRevision> create_if_absent(
        std::string_view name_space, std::string_view key, std::string_view value) = 0;
    /// \brief Updates a visible record using its transaction-visible revision.
    /// \param name_space Namespace containing the record.
    /// \param key Canonical record key.
    /// \param value Replacement bytes.
    /// \param expected_revision Transaction-visible revision to replace.
    /// \return Candidate committed revision or a typed conflict/error.
    /// \note Repeated writes in one transaction return the same candidate revision.
    [[nodiscard]] virtual Result<StorageRevision> write(
        std::string_view name_space,
        std::string_view key,
        std::string_view value,
        StorageRevision expected_revision) = 0;
    /// \brief Stages deletion of a visible record.
    /// \param name_space Namespace containing the record.
    /// \param key Canonical record key.
    /// \param expected_revision Transaction-visible revision to erase.
    /// \return Success when the revision matches, otherwise a typed error.
    /// \note Erasing a local create of an initially absent key restores its
    /// original absence or tombstone generation without advancing it.
    [[nodiscard]] virtual Result<void> erase(
        std::string_view name_space,
        std::string_view key,
        StorageRevision expected_revision) = 0;
    /// \brief Atomically publishes the write set or returns a terminal outcome.
    /// \return `Unknown` means publication cannot be inferred and must be resolved by reading state.
    [[nodiscard]] virtual CommitResult commit() = 0;
    /// \brief Rolls back only an active transaction owned by the calling thread.
    virtual void rollback() noexcept = 0;
};

/// \brief Backend-neutral owner and factory for storage transactions.
/// \thread_safety Implementations document concurrency limits; the reference backend is concurrent.
class IStorageBackend {
public:
    virtual ~IStorageBackend() = default;

    /// \brief Begins a transaction when schema metadata permits admission.
    /// \param mode Requested read-only or read-write mode.
    /// \return A transaction borrowing this backend, or a schema/admission error.
    /// \note The backend must outlive the returned transaction.
    [[nodiscard]] virtual Result<std::unique_ptr<ITransaction>> begin_transaction(
        TransactionMode mode) = 0;
    /// \brief Returns the currently configured schema metadata.
    /// \return Schema or a backend access error.
    [[nodiscard]] virtual Result<StorageSchema> schema() const = 0;
    /// \brief Validates backend metadata against an expected schema.
    /// \param expected Required profile, namespace versions and migration state.
    /// \return Success only when the schema is compatible.
    [[nodiscard]] virtual Result<void> validate_schema(const StorageSchema& expected) const = 0;
};

/// \brief Move-only RAII owner for one backend transaction.
class UnitOfWork {
public:
    UnitOfWork() noexcept = default;
    /// \brief Takes exclusive ownership of a backend transaction.
    /// \param transaction Transaction to own; null creates an invalid unit.
    explicit UnitOfWork(std::unique_ptr<ITransaction> transaction) noexcept
        : m_transaction(std::move(transaction))
    {
    }
    UnitOfWork(const UnitOfWork&) = delete;
    UnitOfWork& operator=(const UnitOfWork&) = delete;
    /// \brief Transfers transaction ownership.
    UnitOfWork(UnitOfWork&&) noexcept = default;
    /// Replaces ownership after rolling back the currently owned active transaction.
    /// \param other Unit whose transaction ownership is transferred.
    /// \return This unit after the transfer.
    UnitOfWork& operator=(UnitOfWork&& other) noexcept;
    ~UnitOfWork();

    /// \brief Begins and owns a transaction borrowed from `backend`.
    /// \param backend Backend that must outlive the returned unit.
    /// \param mode Requested transaction mode.
    /// \return Owning unit or a backend admission error.
    [[nodiscard]] static Result<UnitOfWork> begin(IStorageBackend& backend,
                                                  TransactionMode mode);
    /// \brief Reports whether this unit owns a transaction.
    /// \return `true` when `transaction()` is non-null.
    [[nodiscard]] bool valid() const noexcept { return static_cast<bool>(m_transaction); }
    /// \brief Returns the mutable owned transaction, or null when invalid.
    /// \return Mutable borrowed pointer or null.
    [[nodiscard]] ITransaction* transaction() noexcept { return m_transaction.get(); }
    /// \brief Returns the const owned transaction, or null when invalid.
    /// \return Const borrowed pointer or null.
    [[nodiscard]] const ITransaction* transaction() const noexcept
    {
        return m_transaction.get();
    }
    /// \brief Commits the owned transaction; `Unknown` remains terminal and is not retried.
    /// \return Terminal commit result or an invalid-state failure.
    [[nodiscard]] CommitResult commit();
    /// Rolls back an active transaction. Unknown outcomes are never rolled back.
    void rollback() noexcept;

private:
    std::unique_ptr<ITransaction> m_transaction;
};

/// \brief One-shot deterministic fault controls for storage conformance tests.
struct InMemoryFailureInjection {
    bool fail_write_set_preparation = false; ///< Fail while preparing a copied write set.
    bool fail_before_publish = false; ///< Return `Failed` before publication.
    bool unknown_before_publish = false; ///< Return `Unknown` without publishing.
    bool unknown_after_publish = false; ///< Publish and then return `Unknown`.
};

/// \brief Deterministic snapshot/optimistic backend used as the M2 semantic baseline.
/// \details Supports multiple active optimistic writers. Deleted keys retain a generation
/// tombstone for the backend lifetime so stale pre-delete transactions cannot overwrite a
/// recreated record. This backend is not durable.
class InMemoryStorageBackend final : public IStorageBackend {
public:
    /// \brief Creates a process-local backend with fixed schema metadata.
    /// \param schema Schema governing transaction admission.
    explicit InMemoryStorageBackend(StorageSchema schema = StorageSchema{1, {}});
    ~InMemoryStorageBackend() override;

    /// \copydoc IStorageBackend::begin_transaction
    [[nodiscard]] Result<std::unique_ptr<ITransaction>> begin_transaction(
        TransactionMode mode) override;
    /// \copydoc IStorageBackend::schema
    [[nodiscard]] Result<StorageSchema> schema() const override;
    /// \copydoc IStorageBackend::validate_schema
    [[nodiscard]] Result<void> validate_schema(const StorageSchema& expected) const override;

    /// \brief Installs one-shot failures for deterministic tests.
    /// \param injection Failure points consumed by subsequent real writes.
    void set_failure_injection(InMemoryFailureInjection injection);
    /// \brief Returns the number of currently visible records.
    /// \return Count of records with visible values.
    /// \thread_safety Safe to call concurrently.
    [[nodiscard]] std::size_t record_count() const noexcept;

private:
    class Transaction;
    friend class Transaction;

    struct StoredRecord {
        std::optional<StorageBytes> value;
        StorageRevision revision{};
    };
    struct RecordKey {
        std::string name_space;
        std::string key;

        friend bool operator==(const RecordKey& left, const RecordKey& right) noexcept
        {
            return left.name_space == right.name_space && left.key == right.key;
        }
    };
    struct RecordKeyLess {
        bool operator()(const RecordKey& left, const RecordKey& right) const noexcept
        {
            return left.name_space < right.name_space
                || (left.name_space == right.name_space && left.key < right.key);
        }
    };

    mutable std::mutex m_mutex;
    StorageSchema m_schema;
    std::map<RecordKey, StoredRecord, RecordKeyLess> m_records;
    InMemoryFailureInjection m_failure_injection;
};

} // namespace imtg

#endif // IMTG_STORAGE_STORAGE_HPP
