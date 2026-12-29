#include "mdbx_storage.hpp"
#include "detail/outbox_due.hpp"

#include <mdbx_containers/KeyValueTable.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <exception>
#include <filesystem>
#include <limits>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace imtg {

#if defined(IMTG_TEST_MDBX_LIFECYCLE)
// Only the isolated lifecycle executable observes setup and injects interruptions.
void mdbx_test_checkpoint(const char* step);
#define IMTG_MDBX_CHECKPOINT(step) mdbx_test_checkpoint(step)
#else
#define IMTG_MDBX_CHECKPOINT(step) ((void)0)
#endif

namespace {

constexpr std::size_t canonical_tables = 6;
constexpr std::size_t outbox_due_table = canonical_tables;
constexpr std::size_t render_due_table = canonical_tables + 1;
constexpr std::array<const char*, 8> physical_names = {
    "meta", "sessions", "processed_updates", "render_intents", "outbox",
    "event_journal", "outbox_due", "render_intents_due"};
constexpr std::string_view schema_key = "imtg/schema/v1";
constexpr char record_magic[] = "IMR1";
constexpr char schema_magic[] = "IMS1";
constexpr char indexed_magic[] = "IMS2";
constexpr std::size_t record_header_size = 4 + 1 + 8;
constexpr std::size_t key_prefix_size = 2;
constexpr std::size_t max_scan_page = 4096;
constexpr unsigned char physical_key_format_version = 1;
constexpr unsigned char internal_schema_namespace = 0;

enum class PhysicalNamespace : std::size_t {
    Meta = 0,
    Sessions,
    ProcessedUpdates,
    RenderIntents,
    Outbox,
    EventJournal,
};

struct NamespaceRouteDefinition {
    std::string_view logical_name;
    PhysicalNamespace physical_namespace;
    unsigned char logical_prefix;
};

constexpr std::array<NamespaceRouteDefinition, 11> namespace_routes = {{
    {"meta", PhysicalNamespace::Meta, 1},
    {"sessions", PhysicalNamespace::Sessions, 1},
    {"processed_updates", PhysicalNamespace::ProcessedUpdates, 1},
    {"render_intents", PhysicalNamespace::RenderIntents, 1},
    {"render_intent_claims", PhysicalNamespace::RenderIntents, 2},
    {"render_intent_generations", PhysicalNamespace::RenderIntents, 3},
    {"outbox_effects", PhysicalNamespace::Outbox, 1},
    {"outbox_dispatch_targets", PhysicalNamespace::Outbox, 2},
    {"applied_targets", PhysicalNamespace::Outbox, 3},
    {"outbox", PhysicalNamespace::Outbox, 4},
    {"event_journal", PhysicalNamespace::EventJournal, 1},
}};

using Table = mdbxc::KeyValueTable<std::string, std::string>;

struct TableSlot {
    // Strict byte operations may overlap. Serialize range views and erase.
    std::shared_mutex mutex;
    std::optional<Table> rows;
};

struct ResolvedNamespace {
    PhysicalNamespace table;
    unsigned char logical_prefix;
};

struct PhysicalState {
    bool visible = false;
    StorageRevision revision{};
};

struct RecordKey {
    PhysicalNamespace table;
    std::string key;

    friend bool operator<(const RecordKey& left, const RecordKey& right) noexcept
    {
        return left.table < right.table
            || (left.table == right.table && left.key < right.key);
    }
};

class RollbackOnException {
public:
    explicit RollbackOnException(ITransaction& transaction) noexcept
        : m_transaction(transaction), m_uncaught_exceptions(std::uncaught_exceptions())
    {
    }

    ~RollbackOnException()
    {
        if (std::uncaught_exceptions() > m_uncaught_exceptions) m_transaction.rollback();
    }

private:
    ITransaction& m_transaction;
    int m_uncaught_exceptions;
};

Error storage_error(ErrorCode code, std::string message)
{
    return Error{code, std::move(message)};
}

mdbxc::MappedBytes mapped(std::string_view bytes) noexcept
{
    return {reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size()};
}

std::string_view view(mdbxc::MappedBytes bytes) noexcept
{
    return bytes.size ? std::string_view(reinterpret_cast<const char*>(bytes.data), bytes.size)
                      : std::string_view{};
}

Error scan_limit_error()
{
    return storage_error(ErrorCode::StorageReadLimitExceeded, "MDBX physical scan limit exceeded");
}

Error map_mdbx_error(int rc, const char* context)
{
    ErrorCode code = ErrorCode::StorageUnavailable;
    if (rc == MDBX_EACCESS || rc == MDBX_EPERM) {
        code = ErrorCode::StorageReadOnly;
    } else if (rc == MDBX_BAD_VALSIZE) {
        code = ErrorCode::StorageRecordTooLarge;
    } else if (rc == MDBX_NOTFOUND) {
        code = ErrorCode::StorageNotFound;
    } else if (rc == MDBX_KEYEXIST) {
        code = ErrorCode::StorageConflict;
    } else if (rc == MDBX_WANNA_RECOVERY) {
        code = ErrorCode::StorageSchemaFailure;
    }
    return storage_error(code, std::string(context) + ": (" + std::to_string(rc)
                             + ") " + mdbx_strerror(rc));
}

bool same_profile(const MdbxGeometry& expected, const MdbxGeometry& actual) noexcept
{
    // size_now is a creation hint. A grown database must be reopenable.
    return expected.size_lower == actual.size_lower && expected.size_upper == actual.size_upper
        && expected.growth_step == actual.growth_step && expected.shrink_threshold == actual.shrink_threshold
        && expected.page_size == actual.page_size;
}

bool valid_geometry(const MdbxGeometry& g) noexcept
{
    if (g.page_size < 16384 || g.page_size > 65536 || (g.page_size & (g.page_size - 1))) return false;
    for (const auto bytes : {g.size_lower, g.size_now, g.size_upper, g.growth_step, g.shrink_threshold}) {
        if (bytes >= static_cast<std::uint64_t>(INTPTR_MAX) || bytes % g.page_size) return false;
    }
    return g.size_lower >= 1024 * 1024 && g.size_lower <= g.size_now && g.size_now <= g.size_upper
        && g.growth_step > 0 && g.growth_step <= g.size_upper && g.shrink_threshold <= g.size_upper;
}

Result<void> configure_geometry(const MdbxStorageConfig& config, mdbxc::Config& native)
{
    native.page_size = 16384; // Config's zero requests the native minimum (256).
    auto profile = config.geometry;
    if (profile && !valid_geometry(*profile)) {
        return storage_error(ErrorCode::InvalidArgument, "invalid MDBX sizing profile");
    }
    if (config.read_only) return {};

    // Connection always sets geometry before open. A sole writable opener
    // could otherwise replace persistent sizing even with provider defaults.
    // inspect_environment needs an open environment and would be too late.
#if defined(__cpp_char8_t)
    const std::filesystem::path path(std::u8string(config.path.begin(), config.path.end()));
#else
    const auto path = std::filesystem::u8path(config.path);
#endif
    if (std::filesystem::exists(path)) {
        MDBX_envinfo snapshot{};
        int rc = mdbx_preopen_snapinfoT(path.c_str(), &snapshot, sizeof(snapshot));
        // A concurrent first opener can have created the file but not yet
        // written its metadata. Never treat a short header as a new database.
        for (int delay = 1; rc == MDBX_ENODATA && delay <= 128; delay *= 2) {
            std::this_thread::sleep_for(std::chrono::milliseconds(delay));
            rc = mdbx_preopen_snapinfoT(path.c_str(), &snapshot, sizeof(snapshot));
        }
        if (rc == MDBX_SUCCESS) {
            const auto& g = snapshot.mi_geo;
            const MdbxGeometry saved{g.lower, g.current, g.upper, g.grow, g.shrink, snapshot.mi_dxb_pagesize};
            if (profile && !same_profile(*profile, saved)) {
                return storage_error(ErrorCode::StorageSchemaFailure,
                                     "requested MDBX geometry differs from the stored profile");
            }
            profile = saved;
        } else if (rc != MDBX_ENOFILE || !std::filesystem::is_directory(path)) {
            return map_mdbx_error(rc, "inspecting existing MDBX geometry");
        }
    }
    if (profile) {
        if (profile->size_upper >= static_cast<std::uint64_t>(INTPTR_MAX)) {
            return storage_error(ErrorCode::StorageUnavailable, "MDBX map is not representable");
        }
        native.size_lower = static_cast<std::int64_t>(profile->size_lower);
        native.size_now = static_cast<std::int64_t>(profile->size_now);
        native.size_upper = static_cast<std::int64_t>(profile->size_upper);
        native.growth_step = static_cast<std::int64_t>(profile->growth_step);
        native.shrink_threshold = static_cast<std::int64_t>(profile->shrink_threshold);
        native.page_size = profile->page_size;
    }
    return {};
}

Error map_exception(const std::exception& exception)
{
    const auto* mdbx_exception = dynamic_cast<const mdbxc::MdbxException*>(&exception);
    if (mdbx_exception != nullptr && mdbx_exception->error_code() != -1) {
        return map_mdbx_error(mdbx_exception->error_code(), exception.what());
    }
    return storage_error(ErrorCode::StorageUnavailable, exception.what());
}

std::string encode_physical_key(unsigned char logical_prefix, std::string_view key)
{
    std::string encoded;
    encoded.reserve(2 + key.size());
    encoded.push_back(static_cast<char>(physical_key_format_version));
    encoded.push_back(static_cast<char>(logical_prefix));
    encoded.append(key);
    return encoded;
}

void append_u32(std::string& output, std::uint32_t value)
{
    output.push_back(static_cast<char>((value >> 24u) & 0xffu));
    output.push_back(static_cast<char>((value >> 16u) & 0xffu));
    output.push_back(static_cast<char>((value >> 8u) & 0xffu));
    output.push_back(static_cast<char>(value & 0xffu));
}

void append_u64(std::string& output, std::uint64_t value)
{
    for (unsigned shift = 56; shift != std::numeric_limits<unsigned>::max(); shift -= 8) {
        output.push_back(static_cast<char>((value >> shift) & 0xffu));
        if (shift == 0) break;
    }
}

Result<std::uint32_t> read_u32(std::string_view input, std::size_t& offset)
{
    if (input.size() - offset < 4) {
        return storage_error(ErrorCode::StorageSerializationFailure,
                             "truncated MDBX u32");
    }
    const auto byte = [&](std::size_t index) {
        return static_cast<std::uint32_t>(
            static_cast<unsigned char>(input[offset + index]));
    };
    const std::uint32_t value = (byte(0) << 24u) | (byte(1) << 16u)
        | (byte(2) << 8u) | byte(3);
    offset += 4;
    return value;
}

Result<std::uint64_t> read_u64(std::string_view input, std::size_t& offset)
{
    if (input.size() - offset < 8) {
        return storage_error(ErrorCode::StorageSerializationFailure,
                             "truncated MDBX u64");
    }
    std::uint64_t value = 0;
    for (unsigned index = 0; index != 8; ++index) {
        value = (value << 8u)
            | static_cast<std::uint64_t>(
                static_cast<unsigned char>(input[offset + index]));
    }
    offset += 8;
    return value;
}

Result<std::string> encode_record(std::optional<std::string_view> value,
                                  StorageRevision revision)
{
    if (revision == 0) {
        return storage_error(ErrorCode::StorageSerializationFailure,
                             "MDBX record revision must be non-zero");
    }
    if (value.has_value()
        && value->size() > static_cast<std::size_t>(MDBX_MAXDATASIZE) - record_header_size) {
        return storage_error(ErrorCode::StorageRecordTooLarge,
                             "MDBX record value exceeds the native limit");
    }
    std::string encoded;
    encoded.reserve(record_header_size + (value ? value->size() : 0));
    encoded.append(record_magic, 4);
    encoded.push_back(value.has_value() ? '\x01' : '\x00');
    append_u64(encoded, revision);
    if (value.has_value()) encoded.append(*value);
    return encoded;
}

Result<PhysicalState> decode_record(std::string_view encoded)
{
    if (encoded.size() < record_header_size || encoded.compare(0, 4, record_magic, 4) != 0) {
        return storage_error(ErrorCode::StorageSerializationFailure,
                             "MDBX record has an unknown format");
    }
    const unsigned char flags = static_cast<unsigned char>(encoded[4]);
    if (flags > 1 || (flags == 0 && encoded.size() != record_header_size)) {
        return storage_error(ErrorCode::StorageSerializationFailure,
                             "MDBX record has invalid flags");
    }
    std::size_t offset = 5;
    const auto revision = read_u64(encoded, offset);
    if (!revision) return revision.error();
    if (revision.value() == 0) {
        return storage_error(ErrorCode::StorageSerializationFailure,
                             "MDBX record has a zero revision");
    }
    return PhysicalState{flags == 1, revision.value()};
}

Result<std::string> encode_schema(const StorageSchema& schema)
{
    if (schema.namespace_versions.size() > std::numeric_limits<std::uint32_t>::max()) {
        return storage_error(ErrorCode::StorageSerializationFailure,
                             "too many MDBX schema namespaces");
    }
    std::vector<std::pair<std::string, std::uint32_t>> namespaces(
        schema.namespace_versions.begin(), schema.namespace_versions.end());
    std::sort(namespaces.begin(), namespaces.end(),
              [](const auto& left, const auto& right) {
                  return left.first < right.first;
              });
    std::string encoded(schema.outbox_due.epoch() ? indexed_magic : schema_magic, 4);
    if (schema.outbox_due.epoch()) {
        append_u64(encoded, schema.outbox_due.epoch());
    }
    append_u32(encoded, schema.profile_version);
    encoded.push_back(static_cast<char>(schema.migration_state));
    append_u32(encoded, static_cast<std::uint32_t>(namespaces.size()));
    for (const auto& entry : namespaces) {
        if (entry.first.size() > std::numeric_limits<std::uint32_t>::max()) {
            return storage_error(ErrorCode::StorageSerializationFailure,
                                 "MDBX schema namespace name is too long");
        }
        append_u32(encoded, static_cast<std::uint32_t>(entry.first.size()));
        encoded.append(entry.first);
        append_u32(encoded, entry.second);
    }
    return encoded;
}

Result<StorageSchema> decode_schema(std::string_view encoded, OutboxDueIndex index)
{
    if (encoded.size() < 13 || encoded.compare(0, 4, index.epoch() ? indexed_magic : schema_magic, 4) != 0) {
        return storage_error(ErrorCode::StorageSchemaFailure,
                             "MDBX schema metadata has an unknown format");
    }
    std::size_t offset = 4;
    if (index.epoch()) {
        auto epoch = read_u64(encoded, offset);
        if (!epoch || epoch.value() != index.epoch()) {
            return storage_error(ErrorCode::StorageSchemaFailure, "unexpected outbox index epoch");
        }
    }
    const auto profile = read_u32(encoded, offset);
    if (!profile) return profile.error();
    if (offset >= encoded.size()) {
        return storage_error(ErrorCode::StorageSchemaFailure,
                             "MDBX schema metadata has no migration state");
    }
    const auto migration = static_cast<unsigned char>(encoded[offset++]);
    if (migration > static_cast<unsigned char>(MigrationState::RecoveryRequired)) {
        return storage_error(ErrorCode::StorageSchemaFailure,
                             "MDBX schema metadata has an invalid migration state");
    }
    const auto count = read_u32(encoded, offset);
    if (!count) return count.error();
    StorageSchema schema;
    schema.outbox_due = index;
    schema.profile_version = profile.value();
    schema.migration_state = static_cast<MigrationState>(migration);
    for (std::uint32_t index = 0; index != count.value(); ++index) {
        const auto length = read_u32(encoded, offset);
        if (!length || encoded.size() - offset < length.value()) {
            return storage_error(ErrorCode::StorageSchemaFailure,
                                 "truncated MDBX schema namespace");
        }
        std::string name(encoded.substr(offset, length.value()));
        offset += length.value();
        const auto version = read_u32(encoded, offset);
        if (!version || !schema.namespace_versions.emplace(std::move(name), version.value()).second) {
            return storage_error(ErrorCode::StorageSchemaFailure,
                                 "duplicate MDBX schema namespace");
        }
    }
    if (offset != encoded.size()) {
        return storage_error(ErrorCode::StorageSchemaFailure,
                             "trailing bytes in MDBX schema metadata");
    }
    return schema;
}

using BuildPhase = MdbxIndexProgress::Phase;

struct IndexBuild {
    MdbxIndexProgress progress;
    std::string cursor;
};

// Detect accidental damage to the checkpoint, including a cursor that
// would otherwise skip part of verification. This is not authentication.
std::uint64_t progress_checksum(std::string_view bytes) noexcept
{
    std::uint64_t value = 14695981039346656037ULL;
    for (unsigned char byte : bytes) {
        value ^= byte;
        value *= 1099511628211ULL;
    }
    return value;
}

// The building record replaces the admission key. Neither an IMS1 nor
// an IMS2 ordinary opener can mistake an incomplete pass for readiness.
std::string encode_build(std::string_view target, const IndexBuild& build)
{
    std::string bytes{"IMB2"};
    bytes.append(target);
    bytes.push_back(static_cast<char>(build.progress.phase));
    append_u64(bytes, build.progress.batches);
    append_u64(bytes, build.progress.effects);
    append_u64(bytes, build.progress.hints);
    append_u64(bytes, build.cursor.size());
    bytes.append(build.cursor);
    append_u64(bytes, progress_checksum(bytes));
    return bytes;
}

Result<IndexBuild> decode_build(std::string_view target, std::string_view bytes)
{
    constexpr auto header = 4 + 1 + 4 * 8 + 8;
    if (bytes.size() < header + target.size() || bytes.substr(0, 4) != "IMB2"
        || bytes.substr(4, target.size()) != target) {
        return storage_error(ErrorCode::StorageSchemaFailure, "incompatible offline migration target");
    }
    auto checksum_offset = bytes.size() - 8;
    const auto expected = read_u64(bytes, checksum_offset).value();
    bytes.remove_suffix(8);
    if (progress_checksum(bytes) != expected) {
        return storage_error(ErrorCode::StorageSchemaFailure, "damaged offline migration checkpoint");
    }
    std::size_t offset = 4 + target.size();
    const auto phase = static_cast<unsigned char>(bytes[offset++]);
    const auto batches = read_u64(bytes, offset).value();
    const auto effects = read_u64(bytes, offset).value();
    const auto hints = read_u64(bytes, offset).value();
    const auto size = read_u64(bytes, offset).value();
    if (phase >= static_cast<unsigned>(BuildPhase::Ready) || hints > effects
        || size != bytes.size() - offset
        || (phase == static_cast<unsigned>(BuildPhase::Clear) && (size || effects))) {
        return storage_error(ErrorCode::StorageSchemaFailure, "invalid offline migration progress");
    }
    return IndexBuild{{static_cast<BuildPhase>(phase), batches, effects, hints},
                      std::string(bytes.substr(offset))};
}

} // namespace

class MdbxStorageBackend::Impl {
public:
    class Transaction;

    explicit Impl(MdbxStorageConfig config_value)
        : config(std::move(config_value))
    {
    }

    ~Impl()
    {
        for (auto& table : tables) table.rows.reset();
        if (connection && connection->is_connected()) {
            try {
                connection->disconnect();
            } catch (...) {
            }
        }
    }

    std::size_t table_count() const noexcept
    {
        return config.schema.outbox_due.epoch() ? physical_names.size() : canonical_tables;
    }

    Result<void> create_profile(const std::string& key)
    {
        const auto schema = encode_schema(config.schema);
        if (!schema) return schema.error();
        auto writer = connection->transaction(mdbxc::TransactionMode::WRITABLE);
        // Recheck under the exclusive writer. Any catalog entry, including
        // a racing creator's profile, must go through strict attachment.
        if (connection->inspect_environment(writer).catalog_entries != 0) return {};
        IMTG_MDBX_CHECKPOINT("bootstrap");
        Table::create_only(connection, physical_names.front(), writer, {{key, schema.value()}});
        IMTG_MDBX_CHECKPOINT("created");
        for (std::size_t i = 1; i < table_count(); ++i) {
            Table::create_only(connection, physical_names[i], writer);
            IMTG_MDBX_CHECKPOINT("created");
        }
        writer.commit();
        return {};
    }

    Result<void> prepare_offline(const std::string& key, const std::string& source,
                                 mdbxc::Transaction& reader, IndexBuild& build)
    {
        const auto target = encode_schema(config.schema);
        if (!target) return target.error();
        const bool resume = source.compare(0, 4, "IMB2") == 0;
        const bool legacy = source.compare(0, 4, schema_magic) == 0;
        if (resume) {
            auto state = decode_build(target.value(), source);
            if (!state) return state.error();
            build = std::move(state).value();
        } else {
            // Conversion changes physical admission only. The canonical namespace
            // versions, logical profile and stable migration state must agree.
            auto logical = config.schema;
            logical.outbox_due = {};
            std::string previous = source;
            if (!legacy) {
                std::size_t offset = 4;
                if (source.size() < 12 || source.compare(0, 4, indexed_magic) != 0) {
                    return storage_error(ErrorCode::StorageSchemaFailure, "unsupported source profile");
                }
                const auto epoch = read_u64(source, offset).value();
                if (!epoch || epoch >= config.schema.outbox_due.epoch()) {
                    return storage_error(ErrorCode::StorageSchemaFailure, "rebuild needs a newer epoch");
                }
                previous = schema_magic + source.substr(offset);
            }
            const auto admitted = decode_schema(previous, {});
            if (!admitted || !(admitted.value() == logical)) {
                return storage_error(ErrorCode::StorageSchemaFailure, "offline source schema mismatch");
            }
        }
        const auto expected = legacy ? mdbxc::TableStatus::Missing : mdbxc::TableStatus::FlagsMatch;
        for (auto i = canonical_tables; i < table_count(); ++i) {
            const auto info = connection->inspect_table(physical_names[i], reader);
            if (info.status != expected) {
                return storage_error(ErrorCode::StorageSchemaFailure, "unexpected derived catalog");
            }
            // A foreign render projection is not ours to rebuild. Reject it
            // before replacing IMS2 or advancing an interrupted build.
            if (!legacy && i == render_due_table && info.entries != 0) {
                return storage_error(ErrorCode::StorageSchemaFailure, "unexpected reserved index data");
            }
        }
        if (!resume) {
            reader.commit();
            auto writer = connection->transaction(mdbxc::TransactionMode::WRITABLE);
            auto& meta = *tables.front().rows;
            if (meta.find(key, writer) != source) {
                return storage_error(ErrorCode::StorageConflict, "schema changed during offline preparation");
            }
            if (legacy) {
                for (auto i = canonical_tables; i < table_count(); ++i) {
                    Table::create_only(connection, physical_names[i], writer);
                }
                build.progress.phase = BuildPhase::Populate;
            }
            const auto marker = encode_build(target.value(), build);
            if (!meta.store_bytes(mapped(key), mapped(marker), writer)) {
                return storage_error(ErrorCode::StorageUnavailable, "cannot stage offline admission");
            }
            try {
                writer.commit();
            } catch (const std::exception& e) {
                return storage_error(ErrorCode::StorageUnknownCommit, e.what());
            }
            IMTG_MDBX_CHECKPOINT("migration-started");
            reader.begin();
        }
        for (auto i = canonical_tables; i < table_count(); ++i) {
            tables[i].rows.emplace(Table::open_existing(connection, physical_names[i], reader));
        }
        stored_schema = config.schema;
        return {};
    }

    Result<void> attach_profile(const std::string& key, mdbxc::Transaction& reader,
                                IndexBuild* build)
    {
        const auto info = connection->inspect_environment(reader);
        if (info.max_key_bytes <= key_prefix_size) {
            return storage_error(ErrorCode::StorageUnavailable, "invalid MDBX key-size limit");
        }
        observed.size_now = info.current;
        max_logical_key_size = info.max_key_bytes - key_prefix_size;
        // A range seek may need one synthetic NUL after a full caller key.
        // Never extend a native key. The visitor enforces the original cap
        // before decoding or copying any row.
        if (scan_limits.max_key_bytes < info.max_key_bytes) ++scan_limits.max_key_bytes;
        point_limits.max_key_bytes = info.max_key_bytes;
        point_limits.max_value_bytes = info.max_value_bytes;
        point_limits.max_records = point_limits.max_probes = 1;
        const auto initial_tables = build ? canonical_tables : table_count();
        for (std::size_t i = 0; i < initial_tables; ++i) {
            const auto* name = physical_names[i];
            if (connection->inspect_table(name, reader).status != mdbxc::TableStatus::FlagsMatch) {
                return storage_error(ErrorCode::StorageSchemaFailure,
                                     std::string("missing or incompatible MDBX table: ") + name);
            }
            tables[i].rows.emplace(Table::open_existing(connection, name, reader));
            IMTG_MDBX_CHECKPOINT("attached");
        }
        const auto& meta = *tables.front().rows;
        const auto bytes = meta.find(key, reader);
        if (!bytes) {
            return storage_error(ErrorCode::StorageSchemaFailure,
                meta.find(std::string(schema_key), reader)
                    ? "unprefixed draft MDBX format requires explicit migration"
                    : "MDBX environment has no schema metadata");
        }
        if (build) return prepare_offline(key, *bytes, reader, *build);
        auto decoded = decode_schema(*bytes, config.schema.outbox_due);
        if (!decoded || !(decoded.value() == config.schema)) {
            return storage_error(ErrorCode::StorageSchemaFailure,
                                 "MDBX schema is malformed or incompatible");
        }
        if (config.schema.outbox_due.epoch() && tables[render_due_table].rows->count(reader)) {
            return storage_error(ErrorCode::StorageSchemaFailure, "unexpected render index entries");
        }
        stored_schema = std::move(decoded).value();
        return {};
    }

    Result<void> initialize(IndexBuild* build = nullptr)
    {
        const auto min_tables = config.schema.outbox_due.epoch() ? 12 : static_cast<int>(canonical_tables);
        if (config.path.empty() || config.max_dbs < min_tables) {
            return storage_error(ErrorCode::InvalidArgument,
                                 "MDBX path is empty or max_dbs is below the fixed profile");
        }
        if (config.schema.outbox_due.epoch() && config.schema.migration_state != MigrationState::Stable) {
            return storage_error(ErrorCode::StorageSchemaFailure, "indexed admission requires stable schema");
        }
        try {
            const auto& limits = config.scan_limits;
            if (limits.max_key_bytes <= key_prefix_size || limits.max_value_bytes < record_header_size
                || !limits.max_records || !limits.max_probes
                || limits.max_bytes < key_prefix_size + 1 + record_header_size) {
                return storage_error(ErrorCode::InvalidArgument, "invalid MDBX scan limits");
            }
            scan_limits = {limits.max_key_bytes, limits.max_value_bytes, limits.max_records,
                           limits.max_bytes, limits.max_probes};
            mdbxc::Config native_config;
            native_config.pathname = config.path;
            native_config.max_dbs = config.max_dbs;
            native_config.max_readers = config.max_readers;
            native_config.read_only = config.read_only;
            native_config.no_subdir = config.no_subdir;
            native_config.sync_durable = config.sync_durable;
            const auto sizing = configure_geometry(config, native_config);
            if (!sizing) return sizing.error();
            if (!native_config.validate() || config.max_dbs > std::numeric_limits<std::uint32_t>::max()) {
                return storage_error(ErrorCode::InvalidArgument, "invalid MDBX environment configuration");
            }
            connection = mdbxc::Connection::create(native_config);
            IMTG_MDBX_CHECKPOINT("connected");
            const auto schema_id = encode_physical_key(internal_schema_namespace, schema_key);
            auto reader = connection->transaction(mdbxc::TransactionMode::READ_ONLY);
            const auto info = connection->inspect_environment(reader);
            observed = {info.lower, info.current, info.upper, info.growth, info.shrink, info.page_size};
            if (config.geometry && !same_profile(*config.geometry, observed)) {
                return storage_error(ErrorCode::StorageSchemaFailure, "unexpected effective MDBX geometry");
            }
            if (!build && !config.read_only && info.catalog_entries == 0) {
                reader.commit();
                IMTG_MDBX_CHECKPOINT("empty");
                const auto created = create_profile(schema_id);
                if (!created) return created.error();
                // commit() reset this guard, retaining its native thread slot.
                // Renew it before strict attachment; do not start a second
                // reader and then release the old slot via move assignment.
                reader.begin();
            }
            const auto attached = attach_profile(schema_id, reader, build);
            if (!attached) return attached.error();
            reader.commit();
            IMTG_MDBX_CHECKPOINT("validated");
            open = true;
            return Result<void>();
        } catch (const std::exception& exception) {
            return map_exception(exception);
        } catch (...) {
            return storage_error(ErrorCode::StorageUnavailable,
                                 "MDBX environment initialization failed");
        }
    }

    Result<void> close()
    {
        if (terminal_close_error) {
            return storage_error(ErrorCode::StorageUnavailable, "MDBX disconnect failed after release");
        }
        if (!connection) {
            open = false;
            return Result<void>();
        }
        if (transactions.load() != 0) {
            return storage_error(ErrorCode::StorageUnavailable, "MDBX transactions are still active");
        }
        try {
            open = false;
            for (auto& table : tables) table.rows.reset();
            IMTG_MDBX_CHECKPOINT("disconnect");
            connection->disconnect();
            connection.reset();
            return Result<void>();
        } catch (const std::exception& exception) {
            terminal_close_error = !connection->is_connected();
            return map_exception(exception);
        } catch (...) {
            terminal_close_error = !connection->is_connected();
            return storage_error(ErrorCode::StorageUnavailable,
                                 "MDBX environment close failed");
        }
    }

    MdbxStorageConfig config;
    std::shared_ptr<mdbxc::Connection> connection;
    std::array<TableSlot, physical_names.size()> tables{};
    std::atomic<std::size_t> transactions{0};
    mdbxc::ReadLimits point_limits;
    mdbxc::ReadLimits scan_limits;
    StorageSchema stored_schema;
    std::size_t max_logical_key_size{};
    bool open = false;
    bool terminal_close_error = false;
    MdbxGeometry observed;
};

class MdbxStorageBackend::Impl::Transaction final : public ITransaction {
public:
    Transaction(Impl& owner, TransactionMode mode)
        : m_owner(owner), m_mode(mode), m_thread(std::this_thread::get_id()),
          m_scan_budget(owner.scan_limits), m_candidate_budget(owner.scan_limits)
    {
        const auto native_mode = mode == TransactionMode::ReadOnly
            ? mdbxc::TransactionMode::READ_ONLY : mdbxc::TransactionMode::WRITABLE;
        m_native = std::make_unique<mdbxc::Transaction>(
            m_owner.connection->transaction(native_mode));
        IMTG_MDBX_CHECKPOINT("transaction");
        ++m_owner.transactions;
    }

    ~Transaction() override
    {
        if (m_native && std::this_thread::get_id() != m_thread) std::terminate();
        rollback();
    }

    TransactionMode mode() const noexcept override { return m_mode; }
    TransactionState state() const noexcept override { return m_state; }
    std::uint64_t outbox_due_epoch() const noexcept override
    {
        return m_owner.stored_schema.outbox_due.epoch();
    }

    Result<std::optional<StorageRecord>> read(std::string_view name_space,
                                              std::string_view key) override
    {
        return read_record(name_space, key, nullptr);
    }

    Result<std::optional<StorageRecord>> read_outbox_candidate(std::string_view key) override
    {
        return read_record("outbox_effects", key, &m_candidate_budget);
    }

    Result<std::optional<StorageRecord>> read_record(std::string_view name_space,
                                                     std::string_view key,
                                                     mdbxc::ReadBudget* discovery)
    {
        const auto precondition = check_active();
        if (!precondition) return precondition.error();
        if (outbox_due_epoch() && name_space == "outbox_due") return read_due(key);
        auto identity = resolve_key(name_space, key);
        if (!identity) return identity.error();
        StorageBytes bytes;
        const auto state = read_state(identity.value(), &bytes, discovery);
        if (!state && discovery && discovery->exhausted()) return scan_limit_error();
        if (!state) return state.error();
        if (!state.value().visible) return std::optional<StorageRecord>{};
        return std::optional<StorageRecord>{StorageRecord{
            std::move(bytes), state.value().revision}};
    }

    Result<std::vector<StorageScanEntry>> scan(std::string_view name_space,
                                               std::string_view continuation,
                                               std::size_t limit) override
    {
        auto page = scan_page(name_space, continuation, limit);
        if (!page) return page.error();
        if (page.value().resume_after) return scan_limit_error();
        return std::move(page).value().entries;
    }

    Result<StorageScanPage> scan_page(std::string_view name_space,
                                      std::string_view continuation, std::size_t limit) override
    {
        return scan_range_page(name_space, continuation, {}, limit);
    }

    Result<StorageScanPage> scan_range_page(std::string_view name_space,
                                            std::string_view continuation,
                                            std::string_view through, std::size_t limit) override
    {
        const auto precondition = check_active();
        if (!precondition) return precondition.error();
        if (name_space.empty() || limit == 0 || limit > max_scan_page
            || (!through.empty() && continuation > through)) {
            return storage_error(ErrorCode::InvalidArgument, "invalid MDBX scan namespace, range or limit");
        }
        if (outbox_due_epoch() && name_space == "outbox_due") {
            return scan_due(continuation, through, limit);
        }
        if (continuation.size() > m_owner.max_logical_key_size || through.size() > m_owner.max_logical_key_size) {
            return storage_error(ErrorCode::StorageRecordTooLarge, "MDBX scan bound exceeds the native key limit");
        }
        const auto dbi = resolve_dbi(name_space);
        if (!dbi) return dbi.error();
        StorageScanPage page;
        page.entries.reserve(limit);
        auto first = encode_physical_key(dbi.value().logical_prefix, continuation);
        const auto max_key = m_owner.config.scan_limits.max_key_bytes;
        if (m_scan_budget.exhausted() || m_key_limit_hit) return scan_limit_error();
        if (first.size() > max_key || through.size() + key_prefix_size > max_key) {
            m_key_limit_hit = true;
            return scan_limit_error();
        }
        const auto prefix = first.substr(0, key_prefix_size);
        auto& table = slot(dbi.value().table);
        std::optional<Error> failure;
        std::string last;
        const auto visit = [this, &page, &failure, &last, &prefix, limit, max_key](
                               mdbxc::MappedBytes k, mdbxc::MappedBytes v) {
            if (k.size > max_key) {
                m_key_limit_hit = true;
                return false;
            }
            const auto key = view(k);
            if (key.substr(0, key_prefix_size) != prefix) return false;
            if (key.size() == key_prefix_size) {
                failure = storage_error(ErrorCode::StorageSerializationFailure, "empty MDBX logical key");
                return false;
            }
            const auto value = view(v);
            const auto state = decode_record(value);
            if (!state) {
                failure = state.error();
                return false;
            }
            last.assign(key.substr(key_prefix_size));
            if (state.value().visible) {
                page.entries.push_back({last,
                    {std::string(value.substr(record_header_size)), state.value().revision}});
            }
            return page.entries.size() < limit;
        };
        try {
            mdbxc::ReadStatus status;
            if (continuation.empty() && through.empty()) {
                std::shared_lock<std::shared_mutex> lock(table.mutex);
                status = table.rows->scan_prefix(mapped(prefix), m_scan_budget, visit, *m_native);
            } else {
                // Inclusive bounds. A bare next-namespace prefix is not a
                // record: every logical key has at least one byte.
                auto fence = prefix;
                if (through.empty()) ++fence.back();
                else fence.append(through);
                if (continuation.size() < m_owner.max_logical_key_size) {
                    first.push_back('\0');
                } else {
                    first.resize(first.find_last_not_of('\xff') + 1);
                    first.back() = static_cast<char>(static_cast<unsigned char>(first.back()) + 1);
                }
                // The provider does not qualify range_view for concurrent
                // calls on the same wrapper. Synchronize just this traversal.
                std::unique_lock<std::shared_mutex> lock(table.mutex);
                // This provider compares the bounds before opening its cursor.
                // Import the DBI into this transaction via table metadata first
                // (no row probe or implicit transaction).
                static_cast<void>(table.rows->count(*m_native));
                status = table.rows->for_each_range_view(first, fence, m_scan_budget, visit, *m_native);
            }
            if (failure) return *failure;
            if (m_key_limit_hit || status == mdbxc::ReadStatus::LimitExceeded) {
                if (last.empty()) return scan_limit_error();
                page.resume_after = std::move(last);
            } else if (status != mdbxc::ReadStatus::Complete && status != mdbxc::ReadStatus::Stopped) {
                return storage_error(ErrorCode::StorageUnavailable, "MDBX scan refused");
            }
        } catch (const mdbxc::MdbxException& error) {
            return map_exception(error);
        }
        return page;
    }

    Result<void> watch(std::string_view name_space, std::string_view key,
                       StorageRevision expected_revision) override
    {
        const auto precondition = check_active();
        if (!precondition) return precondition.error();
        const auto identity = resolve_key(name_space, key);
        if (!identity) return identity.error();
        const auto state = read_state(identity.value());
        if (!state) return state.error();
        if (state.value().revision != expected_revision) {
            return storage_error(ErrorCode::StorageConflict,
                                 "read dependency is stale");
        }
        // The native writer already excludes conflicting publications.
        // A read-only transaction observes its own stable snapshot.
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

    Result<void> erase(std::string_view name_space, std::string_view key,
                       StorageRevision expected_revision) override
    {
        const auto removed = stage(name_space, key, std::nullopt, expected_revision);
        if (!removed) return removed.error();
        return {};
    }

    Result<void> advance_build(IndexBuild& build, std::size_t limit)
    {
        const auto key = encode_physical_key(internal_schema_namespace, schema_key);
        const auto target = encode_schema(m_owner.stored_schema);
        if (!target) return target.error();
        auto& meta = *m_owner.tables.front().rows;
        if (meta.find(key, *m_native) != encode_build(target.value(), build)) {
            return storage_error(ErrorCode::StorageConflict, "offline progress changed");
        }
        auto& progress = build.progress;
        if (progress.batches == std::numeric_limits<std::uint64_t>::max()) {
            return storage_error(ErrorCode::StorageRevisionExhausted, "offline batch counter exhausted");
        }
        auto& due = *m_owner.tables[outbox_due_table].rows;
        if (progress.phase == BuildPhase::Clear) {
            // Erase only a bounded owned page. No key/value interpretation:
            // a corrupt old hint is one reason to run the offline rebuild.
            std::vector<std::string> keys;
            keys.reserve(limit);
            const auto status = due.scan_prefix(mapped({}), m_scan_budget,
                [&](mdbxc::MappedBytes k, mdbxc::MappedBytes) {
                    keys.emplace_back(view(k));
                    return keys.size() < limit;
                }, *m_native);
            if (status == mdbxc::ReadStatus::LimitExceeded && keys.empty()) return scan_limit_error();
            if (status != mdbxc::ReadStatus::Complete && status != mdbxc::ReadStatus::Stopped
                && status != mdbxc::ReadStatus::LimitExceeded) {
                return storage_error(ErrorCode::StorageUnavailable, "cannot enumerate old outbox hints");
            }
            for (const auto& k : keys) {
                if (!due.erase(k, *m_native)) return invalid_hint();
            }
            if (status == mdbxc::ReadStatus::Complete) progress.phase = BuildPhase::Populate;
        } else if (progress.phase == BuildPhase::Populate) {
            const auto page = scan_page("outbox_effects", build.cursor, limit);
            if (!page) return page.error();
            for (const auto& entry : page.value().entries) {
                const auto plan = detail::plan_due_change(*this, m_owner.stored_schema.outbox_due,
                    entry.key, std::nullopt, 0, entry.record.value, entry.record.revision);
                if (!plan) return plan.error();
                const auto applied = apply_due(plan.value(), entry.record.revision);
                if (!applied) return applied.error();
                if (progress.effects == std::numeric_limits<std::uint64_t>::max()) {
                    return storage_error(ErrorCode::StorageRevisionExhausted, "offline row counter exhausted");
                }
                ++progress.effects;
                if (plan.value().put) ++progress.hints;
            }
            if (page.value().resume_after) build.cursor = *page.value().resume_after;
            else if (page.value().entries.size() == limit) build.cursor = page.value().entries.back().key;
            else {
                build.cursor.clear();
                progress.phase = BuildPhase::Verify;
            }
        } else if (progress.phase == BuildPhase::Verify) {
            const auto page = m_owner.stored_schema.outbox_due.verify_page(*this, limit, build.cursor);
            if (!page) return page.error();
            if (page.value().issue != OutboxIndexIssue::None) return invalid_hint();
            if (page.value().continuation) build.cursor = *page.value().continuation;
            else {
                if (due.count(*m_native) != progress.hints) return invalid_hint();
                progress.phase = BuildPhase::Ready;
                build.cursor.clear();
            }
        } else {
            return storage_error(ErrorCode::StorageSchemaFailure, "unexpected migration phase");
        }
        ++progress.batches;
        const auto next = progress.phase == BuildPhase::Ready
            ? target.value() : encode_build(target.value(), build);
        if (!meta.store_bytes(mapped(key), mapped(next), *m_native)) {
            return storage_error(ErrorCode::StorageUnavailable, "cannot stage migration progress");
        }
        IMTG_MDBX_CHECKPOINT("migration-staged");
        return {};
    }

    CommitResult commit() override
    {
        const auto precondition = check_active();
        if (!precondition) {
            if (m_state == TransactionState::Unknown) {
                return CommitResult{CommitOutcome::Unknown,
                    storage_error(ErrorCode::StorageUnknownCommit,
                                  "MDBX commit outcome remains unknown")};
            }
            return CommitResult{CommitOutcome::Failed, precondition.error()};
        }
        try {
            m_native->commit();
            release_native();
            m_state = TransactionState::Committed;
            return CommitResult{CommitOutcome::Committed, std::nullopt};
        } catch (const std::exception& exception) {
            release_native();
            m_state = TransactionState::Unknown;
            return CommitResult{CommitOutcome::Unknown,
                storage_error(ErrorCode::StorageUnknownCommit, exception.what())};
        } catch (...) {
            release_native();
            m_state = TransactionState::Unknown;
            return CommitResult{CommitOutcome::Unknown,
                storage_error(ErrorCode::StorageUnknownCommit,
                              "MDBX commit acknowledgement was lost")};
        }
    }

    void rollback() noexcept override
    {
        if (m_state != TransactionState::Active || std::this_thread::get_id() != m_thread) {
            return;
        }
        try {
            if (m_native) m_native->rollback();
        } catch (...) {
        }
        release_native();
        m_state = TransactionState::RolledBack;
    }

private:
    Result<void> check_active() const
    {
        if (std::this_thread::get_id() != m_thread) {
            return storage_error(ErrorCode::StoragePermissionDenied,
                                 "transaction belongs to another thread");
        }
        if (m_state != TransactionState::Active || !m_native || !m_native->is_active_on_this_thread()) {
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

    Result<ResolvedNamespace> resolve_dbi(std::string_view name_space) const
    {
        if (name_space.empty()) {
            return storage_error(ErrorCode::InvalidArgument, "storage namespace is empty");
        }
        for (const auto& route : namespace_routes) {
            if (name_space == route.logical_name) {
                return ResolvedNamespace{
                    route.physical_namespace,
                    route.logical_prefix};
            }
        }
        return storage_error(ErrorCode::InvalidArgument,
                             "namespace is outside the MDBX physical profile");
    }

    TableSlot& slot(PhysicalNamespace table)
    {
        return m_owner.tables[static_cast<std::size_t>(table)];
    }

    Result<RecordKey> resolve_key(std::string_view name_space, std::string_view key) const
    {
        const auto route = resolve_dbi(name_space);
        if (!route) return route.error();
        if (key.empty()) return storage_error(ErrorCode::InvalidArgument, "storage key is empty");
        if (key.size() > m_owner.max_logical_key_size) {
            return storage_error(ErrorCode::StorageRecordTooLarge, "MDBX key exceeds the native limit");
        }
        return RecordKey{route.value().table, encode_physical_key(route.value().logical_prefix, key)};
    }

    Result<PhysicalState> read_state(const RecordKey& id, StorageBytes* payload = nullptr,
                                     mdbxc::ReadBudget* discovery = nullptr)
    {
        auto& table = slot(id.table);
        Result<PhysicalState> state = PhysicalState{};
        try {
            mdbxc::ReadBudget point(m_owner.point_limits);
            auto& budget = discovery ? *discovery : point;
            std::shared_lock<std::shared_mutex> lock(table.mutex);
            const auto status = table.rows->with_bytes(mapped(id.key), budget,
                [&state, payload](mdbxc::MappedBytes bytes) {
                    const auto value = view(bytes);
                    state = decode_record(value);
                    if (payload && state && state.value().visible) {
                        payload->assign(value.substr(record_header_size));
                    }
                    return true;
                }, *m_native);
            if (status == mdbxc::ReadStatus::LimitExceeded) {
                return storage_error(ErrorCode::StorageRecordTooLarge, "MDBX record exceeds native limits");
            }
            if (status != mdbxc::ReadStatus::Complete && status != mdbxc::ReadStatus::NotFound) {
                return storage_error(ErrorCode::StorageUnavailable, "MDBX point read refused");
            }
        } catch (const mdbxc::MdbxException& error) {
            return map_exception(error);
        }
        return state;
    }

    static StorageRevision hint_revision(std::string_view bytes)
    {
        if (bytes.size() != 8) return 0;
        std::size_t offset = 0;
        return read_u64(bytes, offset).value();
    }

    static Error invalid_hint()
    {
        return storage_error(ErrorCode::StorageSerializationFailure, "malformed outbox deadline hint");
    }

    Result<StorageScanPage> scan_due(std::string_view continuation, std::string_view through,
                                     std::size_t limit)
    {
        const auto cap = m_owner.point_limits.max_key_bytes;
        const auto max_key = m_owner.config.scan_limits.max_key_bytes;
        if (continuation.size() > cap || through.size() > cap) {
            return storage_error(ErrorCode::StorageRecordTooLarge, "outbox bound exceeds native limit");
        }
        if (m_scan_budget.exhausted() || m_key_limit_hit
            || continuation.size() > max_key || through.size() > max_key) return scan_limit_error();
        std::string first(continuation);
        if (!first.empty()) {
            if (first.size() < cap) {
                first.push_back('\0');
            } else {
                const auto pos = first.find_last_not_of('\xff');
                if (pos == std::string::npos) return StorageScanPage{};
                first.resize(pos + 1);
                first.back() = static_cast<char>(static_cast<unsigned char>(first.back()) + 1);
            }
        }
        // Unbounded audit only: the largest admissible byte string, including
        // the synthetic extra byte where the configured cap is below native.
        const std::string fence = through.empty()
            ? std::string(std::min(cap, m_owner.scan_limits.max_key_bytes), '\xff')
            : std::string(through);
        auto& table = m_owner.tables[outbox_due_table];
        StorageScanPage page;
        page.entries.reserve(limit);
        bool malformed = false;
        const auto visit = [&](mdbxc::MappedBytes k, mdbxc::MappedBytes v) {
            if (k.size > max_key) {
                m_key_limit_hit = true;
                return false;
            }
            const auto revision = hint_revision(view(v));
            if (k.size <= 8 || !revision) {
                malformed = true;
                return false;
            }
            page.entries.push_back({std::string(view(k)), {{}, revision}});
            return page.entries.size() < limit;
        };
        try {
            std::unique_lock<std::shared_mutex> lock(table.mutex);
            // Same first-range DBI activation workaround as canonical scans.
            static_cast<void>(table.rows->count(*m_native));
            auto status = table.rows->for_each_range_view(first, fence, m_scan_budget, visit, *m_native);
            if (through.empty() && fence.size() < cap && status == mdbxc::ReadStatus::Complete) {
                // Every native key strictly above a shortened all-FF fence
                // starts with that fence. The provider cannot accept a full
                // native upper bound under this key budget. Probe the suffix
                // with the same budget so corruption cannot masquerade as EOF.
                status = table.rows->scan_prefix(mapped(fence), m_scan_budget, visit, *m_native);
            }
            if (malformed) return invalid_hint();
            if (m_key_limit_hit || status == mdbxc::ReadStatus::LimitExceeded) {
                if (page.entries.empty()) return scan_limit_error();
                page.resume_after = page.entries.back().key;
            } else if (status != mdbxc::ReadStatus::Complete && status != mdbxc::ReadStatus::Stopped) {
                return storage_error(ErrorCode::StorageUnavailable, "outbox deadline scan refused");
            }
        } catch (const mdbxc::MdbxException& error) {
            return map_exception(error);
        }
        return page;
    }

    Result<std::optional<StorageRecord>> read_due(std::string_view key)
    {
        if (key.size() <= 8) {
            return storage_error(ErrorCode::InvalidArgument, "incomplete outbox deadline key");
        }
        if (key.size() > m_owner.point_limits.max_key_bytes) {
            return storage_error(ErrorCode::StorageRecordTooLarge, "outbox deadline exceeds native key limit");
        }
        const auto& limits = m_owner.config.scan_limits;
        if (key.size() > limits.max_key_bytes || key.size() > limits.max_bytes - 8) {
            return scan_limit_error();
        }
        auto& table = m_owner.tables[outbox_due_table];
        try {
            mdbxc::ReadBudget budget(m_owner.point_limits);
            std::optional<StorageRecord> result;
            std::shared_lock<std::shared_mutex> lock(table.mutex);
            const auto status = table.rows->with_bytes(mapped(key), budget,
                [&result](mdbxc::MappedBytes bytes) {
                    const auto revision = hint_revision(view(bytes));
                    if (revision) result = StorageRecord{{}, revision};
                    return true;
                }, *m_native);
            if (status == mdbxc::ReadStatus::Complete && !result) {
                return invalid_hint();
            }
            if (status != mdbxc::ReadStatus::Complete && status != mdbxc::ReadStatus::NotFound) {
                return storage_error(ErrorCode::StorageUnavailable, "outbox hint point read refused");
            }
            return result;
        } catch (const mdbxc::MdbxException& error) {
            return map_exception(error);
        }
    }

    Result<void> apply_due(const detail::DueChange& plan, StorageRevision revision)
    {
        if (!plan.erase && !plan.put) return {};
        auto& table = m_owner.tables[outbox_due_table];
        IMTG_MDBX_CHECKPOINT("due-canonical");
        if (plan.erase) {
            std::unique_lock<std::shared_mutex> lock(table.mutex);
            if (!table.rows->erase(*plan.erase, *m_native)) return invalid_hint();
        }
        IMTG_MDBX_CHECKPOINT("due-removed");
        if (plan.put) {
            std::string bytes;
            append_u64(bytes, revision);
            std::shared_lock<std::shared_mutex> lock(table.mutex);
            if (!table.rows->store_bytes(mapped(*plan.put), mapped(bytes), *m_native)) {
                return storage_error(ErrorCode::StorageUnavailable, "outbox index update refused");
            }
        }
        return {};
    }

    Result<StorageRevision> stage(std::string_view name_space, std::string_view key,
                                  std::optional<std::string_view> value,
                                  std::optional<StorageRevision> expected)
    {
        const auto precondition = check_write();
        if (!precondition) return precondition.error();
        const RollbackOnException rollback_on_exception(*this);
        const bool indexed = outbox_due_epoch() && name_space == "outbox_effects";
        if (outbox_due_epoch() && (name_space == "outbox_due" || name_space == "render_intents_due")) {
            rollback();
            return storage_error(ErrorCode::StoragePermissionDenied, "derived keys are read-only");
        }
        auto id = resolve_key(name_space, key);
        if (!id) return id.error();
        StorageBytes bytes_before;
        const auto current = read_state(id.value(), indexed ? &bytes_before : nullptr);
        if (!current) {
            rollback();
            return current.error();
        }
        if (!expected && current.value().visible) {
            return storage_error(ErrorCode::StorageConflict, "record already exists");
        }
        if (expected && !current.value().visible) {
            return storage_error(ErrorCode::StorageNotFound, "record does not exist");
        }
        if (expected && *expected != current.value().revision) {
            return storage_error(ErrorCode::StorageConflict, "record revision is stale");
        }

        const auto [origin, inserted] = m_original.try_emplace(std::move(id).value(), current.value());
        const auto& original = origin->second;
        const bool undo_create = !value && !original.visible;
        const auto revision = undo_create ? Result<StorageRevision>(original.revision)
                                         : next_storage_revision(original.revision);
        if (!revision) {
            if (inserted) m_original.erase(origin);
            return revision.error();
        }
        detail::DueChange plan;
        if (indexed) {
            std::optional<std::string_view> before;
            if (current.value().visible) before = bytes_before;
            auto change = detail::plan_due_change(*this, m_owner.stored_schema.outbox_due,
                key, before, current.value().revision, value, revision.value());
            if (!change) {
                rollback();
                return change.error();
            }
            plan = std::move(change).value();
        }
        auto& table = slot(origin->first.table);
        try {
            if (undo_create && original.revision == 0) {
                bool erased;
                {
                    std::unique_lock<std::shared_mutex> lock(table.mutex);
                    erased = table.rows->erase(origin->first.key, *m_native);
                }
                if (!erased) {
                    rollback();
                    return storage_error(ErrorCode::StorageUnavailable, "staged MDBX record disappeared");
                }
            } else {
                const auto bytes = encode_record(value, revision.value());
                if (!bytes) {
                    rollback();
                    return bytes.error();
                }
                std::shared_lock<std::shared_mutex> lock(table.mutex);
                if (!table.rows->store_bytes(mapped(origin->first.key), mapped(bytes.value()), *m_native)) {
                    lock.unlock();
                    rollback();
                    return storage_error(ErrorCode::StorageUnavailable, "MDBX upsert refused");
                }
            }
            if (indexed) {
                const auto changed = apply_due(plan, revision.value());
                if (!changed) {
                    rollback();
                    return changed.error();
                }
            }
        } catch (const mdbxc::MdbxException& error) {
            rollback();
            return map_exception(error);
        }
        if (undo_create) m_original.erase(origin);
        return revision.value();
    }

    void release_native() noexcept
    {
        m_native.reset();
        --m_owner.transactions;
    }

    Impl& m_owner;
    TransactionMode m_mode;
    TransactionState m_state = TransactionState::Active;
    std::thread::id m_thread;
    mdbxc::ReadBudget m_scan_budget;
    // Prefetched hints must not consume the first canonical row's allowance.
    // Reuse across pages; with_bytes admits the mapped size before copying.
    mdbxc::ReadBudget m_candidate_budget;
    bool m_key_limit_hit = false;
    std::unique_ptr<mdbxc::Transaction> m_native;
    // Only the pre-transaction visibility and generation, never an IMR1 payload.
    std::map<RecordKey, PhysicalState> m_original;
};

MdbxStorageBackend::MdbxStorageBackend(std::unique_ptr<Impl> impl) noexcept
    : m_impl(std::move(impl))
{
}

MdbxStorageBackend::~MdbxStorageBackend() = default;

Result<std::unique_ptr<MdbxStorageBackend>> MdbxStorageBackend::open(
    MdbxStorageConfig config)
{
    try {
        auto impl = std::make_unique<Impl>(std::move(config));
        const auto initialized = impl->initialize();
        if (!initialized) return initialized.error();
        return std::unique_ptr<MdbxStorageBackend>(
            new MdbxStorageBackend(std::move(impl)));
    } catch (const std::exception& exception) {
        return map_exception(exception);
    } catch (...) {
        return storage_error(ErrorCode::StorageUnavailable,
                             "MDBX backend allocation failed");
    }
}

Result<MdbxIndexProgress> MdbxStorageBackend::rebuild_outbox_offline(
    MdbxStorageConfig target, std::size_t page_size, std::size_t max_batches)
{
    if (!page_size || page_size > max_scan_page || !max_batches || target.read_only
        || !target.sync_durable || !target.schema.outbox_due.epoch() || target.path.empty()) {
        return storage_error(ErrorCode::InvalidArgument, "invalid offline outbox rebuild request");
    }
    try {
#if defined(__cpp_char8_t)
        auto path = std::filesystem::path(std::u8string(target.path.begin(), target.path.end()));
#else
        auto path = std::filesystem::u8path(target.path);
#endif
        if (!target.no_subdir) path /= "mdbx.dat";
        if (!std::filesystem::is_regular_file(path) || !std::filesystem::file_size(path)) {
            return storage_error(ErrorCode::StorageNotFound, "offline rebuild needs an existing database");
        }
        Impl owner(std::move(target));
        IndexBuild build;
        const auto opened = owner.initialize(&build);
        if (!opened) return opened.error();
        for (std::size_t i = 0; i < max_batches && build.progress.phase != BuildPhase::Ready; ++i) {
            Impl::Transaction writer(owner, TransactionMode::ReadWrite);
            const auto staged = writer.advance_build(build, page_size);
            if (!staged) return staged.error();
            const auto committed = writer.commit();
            if (committed.outcome != CommitOutcome::Committed) {
                return committed.error.value_or(storage_error(
                    ErrorCode::StorageUnknownCommit, "offline publication uncertain"));
            }
            IMTG_MDBX_CHECKPOINT("migration-committed");
        }
        const auto closed = owner.close();
        if (!closed) return closed.error();
        return build.progress;
    } catch (const std::exception& e) {
        return map_exception(e);
    } catch (...) {
        return storage_error(ErrorCode::StorageUnavailable, "offline rebuild failed");
    }
}

Result<void> MdbxStorageBackend::close()
{
    if (!m_impl) return Result<void>();
    return m_impl->close();
}

bool MdbxStorageBackend::is_open() const noexcept
{
    return m_impl != nullptr && m_impl->open;
}

MdbxGeometry MdbxStorageBackend::opening_geometry() const noexcept
{
    return m_impl->observed;
}

Result<std::unique_ptr<ITransaction>> MdbxStorageBackend::begin_transaction(
    TransactionMode mode)
{
    if (!is_open()) {
        return storage_error(ErrorCode::StorageUnavailable,
                             "MDBX backend is closed");
    }
    if (m_impl->stored_schema.migration_state != MigrationState::Stable) {
        return storage_error(ErrorCode::StorageSchemaFailure,
                             "MDBX schema is not admitted for transactions");
    }
    try {
        return std::unique_ptr<ITransaction>(
            new Impl::Transaction(*m_impl, mode));
    } catch (const std::exception& exception) {
        return map_exception(exception);
    } catch (...) {
        return storage_error(ErrorCode::StorageUnavailable,
                             "MDBX transaction creation failed");
    }
}

Result<StorageSchema> MdbxStorageBackend::schema() const
{
    if (!is_open()) {
        return storage_error(ErrorCode::StorageUnavailable,
                             "MDBX backend is closed");
    }
    return m_impl->stored_schema;
}

Result<void> MdbxStorageBackend::validate_schema(const StorageSchema& expected) const
{
    if (!is_open()) {
        return storage_error(ErrorCode::StorageUnavailable,
                             "MDBX backend is closed");
    }
    if (m_impl->stored_schema == expected
        && m_impl->stored_schema.migration_state == MigrationState::Stable) {
        return Result<void>();
    }
    return storage_error(ErrorCode::StorageSchemaFailure,
                         "MDBX schema is incompatible or not stable");
}

} // namespace imtg
