#ifndef IMTG_STORAGE_MDBX_STORAGE_HPP
#define IMTG_STORAGE_MDBX_STORAGE_HPP

#include "storage.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace imtg {

/// \brief Physical budget shared across all scans in one MDBX transaction.
/// All bounds are positive. Byte sizes include physical prefixes and IMR1 headers.
/// IMS2 also applies these limits to a separate cumulative allowance for
/// canonical candidates selected by the outbox index. Ordinary point reads
/// are independent, so a caller can persist a maintenance cursor.
struct MdbxScanLimits {
    std::size_t max_key_bytes = 65536; ///< Maximum encoded key size, also subject to the DB limit.
    std::size_t max_value_bytes = 64 * 1024 * 1024; ///< Maximum encoded value size.
    std::size_t max_records = 16384; ///< Physical rows including tombstones.
    std::size_t max_bytes = 128 * 1024 * 1024; ///< Total admitted key and value bytes.
    std::size_t max_probes = 32768; ///< Cursor steps including misses and end checks.
};

/// \brief Creation geometry in bytes, or effective geometry reported at open.
/// For an explicit profile set size_upper to a positive bound. All sizes must
/// be page aligned. An existing database retains its geometry: size_now is a
/// creation hint, and incompatible fixed parameters reject the open.
struct MdbxGeometry {
    std::uint64_t size_lower = 1024 * 1024; ///< Lower bound for the database file.
    std::uint64_t size_now = 1024 * 1024; ///< Initial size or observed current size.
    std::uint64_t size_upper = 0; ///< Required mapping ceiling for an explicit profile.
    std::uint64_t growth_step = 16 * 1024 * 1024; ///< File growth increment.
    std::uint64_t shrink_threshold = 0; ///< Zero disables automatic shrinking for new stores.
    std::uint32_t page_size = 16384; ///< Explicit data page size for the imtg profile.
};

/// \brief Configuration used when opening the optional MDBX storage adapter.
struct MdbxStorageConfig {
    std::string path; ///< MDBX file or directory path.
    StorageSchema schema{1, {}}; ///< Exact IMS1 or opt-in IMS2 profile, seeded on first creation.
    std::int64_t max_dbs = 8; ///< Named slots. Indexed profiles require at least 12 including reserve.
    std::int64_t max_readers = 0; ///< MDBX reader slots; zero selects the MDBX default.
    bool read_only = false; ///< Opens an existing environment without writes.
    bool no_subdir = true; ///< Stores the environment in one file when true.
    bool sync_durable = true; ///< Requests durable MDBX commits when true.
    MdbxScanLimits scan_limits; ///< Cumulative physical limits per transaction.
    std::optional<MdbxGeometry> geometry; ///< Unset preserves existing sizing or uses the native default.
};

/// \brief Durable progress from a bounded offline conversion or index repair.
struct MdbxIndexProgress {
    /// \brief Explicit maintenance phases; only Ready permits normal open.
    enum class Phase : std::uint8_t {
        Clear, ///< Remove untrusted derived rows in bounded batches.
        Populate, ///< Project visible IMR1 outbox rows.
        Verify, ///< Check both directions without mutating data.
        Ready, ///< Stable IMS2 was published; reopen before admitting intake.
    };
    Phase phase = Phase::Clear; ///< Next committed phase.
    std::uint64_t batches{}; ///< Cumulative committed data/verification batches.
    std::uint64_t effects{}; ///< Visible rows visited during population.
    std::uint64_t hints{}; ///< Active deadlines projected during population.
};

/// \brief Persistent MDBX implementation of the backend-neutral storage protocol.
///
/// The adapter keeps MDBX types in its implementation target. Transactions are
/// thread-affine, use one consistent MDBX snapshot, retain tombstone revisions,
/// and map uncertain native commit errors to `CommitOutcome::Unknown`.
/// The six physical DBIs are `meta`, `sessions`, `processed_updates`,
/// `render_intents`, `outbox`, and `event_journal`. Logical dispatch-target and
/// applied-target records share the bounded `outbox` DBI through key prefixes.
/// Explicit outbox indexing adds two prepared tables without changing IMR1.
/// The reserved render projection remains empty. A profile mismatch never migrates.
/// Public keys are prefixed by format/namespace bytes. New stores default to 16 KiB
/// pages; oversized keys return `StorageRecordTooLarge` before a native lookup.
/// scan() never returns partial results on physical exhaustion. Use scan_page()
/// to advance across a budget stop, including pages containing only tombstones.
/// An exception from `create_if_absent`, `write`, or `erase` after writable-state
/// admission rolls back the entire transaction before propagating. Subsequent
/// reads, scans and commit reject it.
/// This adapter and its header are source-build-only until M2d-b package review.
/// \thread_safety Transactions may be created by different workers, but each
/// live transaction must be used and destroyed on its creating thread. Destroying
/// a live native transaction on another thread terminates the process. The backend
/// must outlive its transactions. Close/destruction require externally quiesced
/// workers and must not race transaction creation or backend observations.
class MdbxStorageBackend final : public IStorageBackend {
public:
    /// \brief Prepares the environment and all selected tables once before intake.
    /// Only an empty catalog may be initialized. A partial profile, incompatible
    /// table or mismatched schema fails without attempting repair.
    /// Use one owner per file per process. Concurrent creators must agree on
    /// sizing; exclude file replacement and geometry changes during startup.
    /// \param config Environment path, schema and MDBX lifecycle settings.
    /// \return An opened backend or a typed storage error.
    [[nodiscard]] static Result<std::unique_ptr<MdbxStorageBackend>> open(
        MdbxStorageConfig config);

    /// \brief Converts an existing D2 database or rebuilds an older indexed epoch.
    /// \pre Caller has an independent backup and exclusive offline ownership;
    /// stop all readers and writers before starting and throughout any resume.
    /// \param target Writable, durable, stable IMS2 target with a strictly newer
    /// epoch. Logical versions must match the source. Never creates a database.
    /// \param page_size Maximum rows per short writer, from one to 4096.
    /// \param max_batches Positive number of bounded turns to run this call.
    /// \return Committed progress or a typed error. Reinvoke with the same target
    /// to resume an interrupted conversion. After an uncertain final commit,
    /// strictly reopen the target to establish whether publication succeeded.
    /// The operation never admits application transactions or rewrites effects.
    [[nodiscard]] static Result<MdbxIndexProgress> rebuild_outbox_offline(
        MdbxStorageConfig target, std::size_t page_size, std::size_t max_batches);

    ~MdbxStorageBackend() override;

    MdbxStorageBackend(const MdbxStorageBackend&) = delete;
    MdbxStorageBackend& operator=(const MdbxStorageBackend&) = delete;
    MdbxStorageBackend(MdbxStorageBackend&&) = delete;
    MdbxStorageBackend& operator=(MdbxStorageBackend&&) = delete;

    /// \brief Closes the environment after all transactions have ended.
    /// \return Active transactions refuse close without changing intake. Once
    /// retirement starts, intake stays closed. Retry a busy disconnect after
    /// drain. A final flush error remains observable on every subsequent close;
    /// success is idempotent. Reopen through open() with fresh bindings.
    [[nodiscard]] Result<void> close();

    /// \brief Reports whether the backend still has a prepared table set.
    /// \return False once retirement begins, even if disconnect fails.
    [[nodiscard]] bool is_open() const noexcept;

    /// \brief Returns the effective snapshot at startup, not current live file usage.
    /// \return Native byte limits and page size observed before intake.
    [[nodiscard]] MdbxGeometry opening_geometry() const noexcept;

    /// \copydoc IStorageBackend::begin_transaction
    [[nodiscard]] Result<std::unique_ptr<ITransaction>> begin_transaction(
        TransactionMode mode) override;
    /// \copydoc IStorageBackend::schema
    [[nodiscard]] Result<StorageSchema> schema() const override;
    /// \copydoc IStorageBackend::validate_schema
    [[nodiscard]] Result<void> validate_schema(const StorageSchema& expected) const override;

private:
    class Impl;

    explicit MdbxStorageBackend(std::unique_ptr<Impl> impl) noexcept;

    std::unique_ptr<Impl> m_impl;
};

} // namespace imtg

#endif // IMTG_STORAGE_MDBX_STORAGE_HPP
