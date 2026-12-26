#ifndef IMTG_STORAGE_MDBX_STORAGE_HPP
#define IMTG_STORAGE_MDBX_STORAGE_HPP

#include "storage.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace imtg {

/// \brief Physical budget shared across all scans in one MDBX transaction.
/// All bounds are positive. Byte sizes include physical prefixes and IMR1 headers.
/// Point reads are independent, so a caller can persist a maintenance cursor.
struct MdbxScanLimits {
    std::size_t max_key_bytes = 65536; ///< Maximum encoded key size, also subject to the DB limit.
    std::size_t max_value_bytes = 64 * 1024 * 1024; ///< Maximum encoded value size.
    std::size_t max_records = 16384; ///< Physical rows including tombstones.
    std::size_t max_bytes = 128 * 1024 * 1024; ///< Total admitted key and value bytes.
    std::size_t max_probes = 32768; ///< Cursor steps including misses and end checks.
};

/// \brief Configuration used when opening the optional MDBX storage adapter.
struct MdbxStorageConfig {
    std::string path; ///< MDBX file or directory path.
    StorageSchema schema{1, {}}; ///< Exact expected IMS1 profile, also seeded on first creation.
    std::int64_t max_dbs = 8; ///< Named-DBI capacity, including reserved headroom.
    std::int64_t max_readers = 0; ///< MDBX reader slots; zero selects the MDBX default.
    bool read_only = false; ///< Opens an existing environment without writes.
    bool no_subdir = true; ///< Stores the environment in one file when true.
    bool sync_durable = true; ///< Requests durable MDBX commits when true.
    MdbxScanLimits scan_limits; ///< Cumulative physical limits per transaction.
};

/// \brief Persistent MDBX implementation of the backend-neutral storage protocol.
///
/// The adapter keeps MDBX types in its implementation target. Transactions are
/// thread-affine, use one consistent MDBX snapshot, retain tombstone revisions,
/// and map uncertain native commit errors to `CommitOutcome::Unknown`.
/// The six physical DBIs are `meta`, `sessions`, `processed_updates`,
/// `render_intents`, `outbox`, and `event_journal`. Logical dispatch-target and
/// applied-target records share the bounded `outbox` DBI through key prefixes.
/// Public keys are prefixed by format/namespace bytes. New stores use 16 KiB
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
    /// \brief Prepares the environment and all six tables once before intake.
    /// Only an empty catalog may be initialized. A partial profile, incompatible
    /// table or mismatched schema fails without attempting repair.
    /// \param config Environment path, schema and MDBX lifecycle settings.
    /// \return An opened backend or a typed storage error.
    [[nodiscard]] static Result<std::unique_ptr<MdbxStorageBackend>> open(
        MdbxStorageConfig config);

    ~MdbxStorageBackend() override;

    MdbxStorageBackend(const MdbxStorageBackend&) = delete;
    MdbxStorageBackend& operator=(const MdbxStorageBackend&) = delete;
    MdbxStorageBackend(MdbxStorageBackend&&) = delete;
    MdbxStorageBackend& operator=(MdbxStorageBackend&&) = delete;

    /// \brief Closes the environment after all transactions have ended.
    /// \return Success, or `StorageUnavailable` when MDBX still has handles.
    [[nodiscard]] Result<void> close();

    /// \brief Reports whether the MDBX environment is open.
    /// \return `true` until `close()` succeeds.
    [[nodiscard]] bool is_open() const noexcept;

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
