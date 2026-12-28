#include <imtg/storage/mdbx_storage.hpp>
#include <mdbx_containers/KeyValueTable.hpp>

#include "due_fixture.hpp"
#include "mdbx_repository_workload.hpp"

#include <cstdlib>
#include <filesystem>
#include <iostream>

namespace {
using namespace due_test;
using Phase = MdbxIndexProgress::Phase;
namespace fs = std::filesystem;
using Table = mdbxc::KeyValueTable<std::string, std::string>;
std::string_view interruption;
}

namespace imtg {
void mdbx_test_checkpoint(const char* step)
{
    if (interruption != step) return;
    if (interruption == "migration-staged") std::_Exit(85);
    if (interruption == "migration-committed") std::_Exit(86);
    if (interruption == "due-removed") std::_Exit(83);
    if (interruption == "due-canonical") throw std::bad_alloc();
}
} // namespace imtg

namespace {

MdbxStorageConfig config(const fs::path& path, std::uint64_t epoch)
{
    MdbxStorageConfig cfg;
    cfg.path = path.string();
    cfg.max_dbs = 12;
    if (epoch) cfg.schema = schema(epoch);
    return cfg;
}

std::unique_ptr<MdbxStorageBackend> open(const MdbxStorageConfig& cfg)
{
    auto backend = MdbxStorageBackend::open(cfg);
    if (!backend) throw std::runtime_error(backend.error().message);
    return std::move(backend).value();
}

MdbxIndexProgress advance(MdbxStorageConfig cfg, std::size_t limit, std::size_t turns)
{
    const auto step = MdbxStorageBackend::rebuild_outbox_offline(std::move(cfg), limit, turns);
    if (!step) throw std::runtime_error(step.error().message);
    return step.value();
}

OutboxIndexIssue audit(IStorageBackend& backend)
{
    const auto profile = backend.schema().value().outbox_due;
    std::string cursor;
    for (int i = 0; i < 256; ++i) {
        auto check = begin(backend, TransactionMode::ReadOnly);
        const auto page = profile.verify_page(*check.transaction(), 2, cursor);
        if (!page) throw std::runtime_error(page.error().message);
        CHECK(page.value().examined <= 2);
        commit(check);
        if (page.value().issue != OutboxIndexIssue::None) {
            CHECK(!page.value().id.empty());
            return page.value().issue;
        }
        if (!page.value().continuation) return OutboxIndexIssue::None;
        CHECK(cursor != *page.value().continuation);
        cursor = *page.value().continuation;
    }
    throw std::runtime_error("audit made no progress");
}

void seed(IStorageBackend& backend)
{
    seed_context(backend);
    auto work = begin(backend);
    for (int i = 0; i < 12; ++i) {
        auto value = effect(std::to_string(i));
        if (i >= 8) value.state = OutboxEffectState::Failed;
        create(*work.transaction(), value);
    }
    create(*work.transaction(), effect("deleted"));
    commit(work);
    auto remove = begin(backend);
    CHECK(remove.transaction()->erase("outbox_effects", effect("deleted").id.value, 1));
    commit(remove);
}

void check_effects(IStorageBackend& backend)
{
    CHECK(audit(backend) == OutboxIndexIssue::None);
    auto work = begin(backend);
    CHECK(hints(*work.transaction()).size() == 8);
    for (int i = 0; i < 12; ++i) {
        auto value = effect(std::to_string(i));
        if (i >= 8) value.state = OutboxEffectState::Failed;
        const auto row = work.transaction()->read("outbox_effects", value.id.value);
        CHECK(row && row.value() && row.value()->value == bytes(value) && row.value()->revision == 1);
    }
    CHECK(create(*work.transaction(), effect("deleted")) == 3);
    work.rollback();
}

void migration(const fs::path& path)
{
    auto target = config(path, 7);
    CHECK(!MdbxStorageBackend::rebuild_outbox_offline(target, 1, 1));
    CHECK(!fs::exists(path));
    const auto legacy = config(path, 0);
    seed(*open(legacy));
    CHECK(!MdbxStorageBackend::rebuild_outbox_offline(legacy, 2, 1));
    CHECK(!MdbxStorageBackend::rebuild_outbox_offline(target, 0, 1));
    CHECK(!MdbxStorageBackend::rebuild_outbox_offline(target, 1, 0));
    auto wrong = target;
    wrong.schema.namespace_versions.emplace("other", 2);
    CHECK(!MdbxStorageBackend::rebuild_outbox_offline(wrong, 2, 1));
    CHECK(MdbxStorageBackend::open(legacy));
    target.scan_limits.max_records = 2;
    auto first = advance(target, 5, 1);
    CHECK(first.phase == Phase::Populate && first.batches == 1 && first.effects == 2);
    CHECK(!MdbxStorageBackend::open(legacy));
    CHECK(!MdbxStorageBackend::open(target));
    CHECK(!MdbxStorageBackend::rebuild_outbox_offline(config(path, 8), 1, 1));
    for (unsigned i = 1; i < 50 && first.phase != Phase::Ready; ++i) {
        const auto next = advance(target, 5, 1);
        CHECK(next.batches == first.batches + 1);
        first = next;
    }
    CHECK(first.phase == Phase::Ready && first.hints == 8 && first.effects == 12);
    CHECK(!MdbxStorageBackend::open(legacy));
    CHECK(!MdbxStorageBackend::rebuild_outbox_offline(target, 1, 1));
    check_effects(*open(config(path, 7)));
    auto newer = config(path, 8);
    CHECK(advance(newer, 3, 1).phase == Phase::Clear);
    CHECK(!MdbxStorageBackend::open(target));
    CHECK(!MdbxStorageBackend::open(newer));
    CHECK(advance(newer, 3, 100).phase == Phase::Ready);
    check_effects(*open(newer));
}

// Exercise the real TX1/TX2/dispatch chain. Convert an in-flight D2 owner
// or rebuild a fresh indexed owner, without changing its ACK evidence.
void repository_rollout(const fs::path& path, std::uint64_t initial_epoch)
{
    auto active = config(path, initial_epoch);
    auto backend = open(active);
    unsigned stops = 0;
    mdbx_repository_workload(backend,
        [](auto& db, auto... args) { return begin(db, args...); },
        [&] {
            CHECK(backend->close());
            backend.reset();
            const auto next = config(path, initial_epoch + ++stops);
            const auto ready = advance(next, 1, 16);
            CHECK(ready.phase == Phase::Ready && ready.effects == 1);
            CHECK(ready.hints == (stops == 1 ? 1u : 0u));
            CHECK(!MdbxStorageBackend::open(active));
            active = next;
            backend = open(active);
            CHECK(audit(*backend) == OutboxIndexIssue::None);
            auto read = begin(*backend, TransactionMode::ReadOnly);
            CHECK(hints(*read.transaction()).size() == ready.hints);
            commit(read);
        });
    CHECK(stops == 2);
    auto finished = begin(*backend);
    const auto page = OutboxRepository{}.claim_outbox_effects(
        1, ClockTime{24h}, 1s, {}, *finished.transaction());
    CHECK(page && page.value().effects.empty() && page.value().examined == 0);
    commit(finished);
}

template<class Mutate>
void damage(const MdbxStorageConfig& cfg, Mutate mutate, const char* name = "outbox_due")
{
    mdbxc::Config native;
    native.pathname = cfg.path;
    native.page_size = 16384;
    native.max_dbs = 12;
    auto connection = mdbxc::Connection::create(native);
    {
        auto reader = connection->transaction(mdbxc::TransactionMode::READ_ONLY);
        auto due = Table::open_existing(connection, name, reader);
        reader.commit();
        auto writer = connection->transaction(mdbxc::TransactionMode::WRITABLE);
        mutate(due, writer);
        writer.commit();
    }
    connection->disconnect();
}

void reserved_render_data(const fs::path& path, bool interrupted)
{
    const auto source = config(path, 7);
    auto target = config(path, 8);
    seed(*open(source));
    if (interrupted) CHECK(advance(target, 1, 1).phase == Phase::Clear);

    const auto marker = [&] {
        std::string bytes;
        damage(source, [&](Table& table, auto& tx) {
            const auto schema = table.find(std::string("\1\0", 2) + "imtg/schema/v1", tx);
            CHECK(schema);
            bytes = *schema;
        }, "meta");
        return bytes;
    };
    const auto before = marker();
    CHECK(before.substr(0, 4) == (interrupted ? "IMB2" : "IMS2"));
    damage(source, [](Table& table, auto& tx) {
        CHECK(table.insert("reserved", "unrecognized", tx));
    }, "render_intents_due");

    CHECK(!MdbxStorageBackend::open(source));
    const auto refused = MdbxStorageBackend::rebuild_outbox_offline(target, 2, 100);
    CHECK(!refused && refused.error().code == ErrorCode::StorageSchemaFailure);
    CHECK(marker() == before);
    damage(source, [](Table& table, auto& tx) {
        const auto row = table.find("reserved", tx);
        CHECK(row && *row == "unrecognized");
    }, "render_intents_due");
}

void deleted_prefix(const fs::path& path)
{
    const auto legacy = config(path, 0);
    {
        auto backend = open(legacy);
        auto add = begin(*backend);
        for (int i = 0; i != 9; ++i) create(*add.transaction(), effect(std::to_string(i)));
        commit(add);
        auto remove = begin(*backend);
        for (int i = 0; i != 8; ++i) {
            const auto gone = effect(std::to_string(i));
            CHECK(remove.transaction()->erase("outbox_effects", gone.id.value, 1));
        }
        commit(remove);
    }
    auto target = config(path, 2);
    target.scan_limits.max_records = 1;
    // Eight pages report no visible row but must commit distinct progress.
    for (unsigned i = 1; i <= 8; ++i) {
        const auto step = advance(target, 4, 1);
        CHECK(step.phase == Phase::Populate && step.batches == i);
        CHECK(step.effects == 0 && step.hints == 0);
    }
    const auto ready = advance(target, 4, 32);
    CHECK(ready.phase == Phase::Ready && ready.effects == 1 && ready.hints == 1);
    auto backend = open(target);
    CHECK(audit(*backend) == OutboxIndexIssue::None);
    auto work = begin(*backend);
    const auto last = work.transaction()->scan_page("outbox_due", {}, 1);
    CHECK(last && last.value().entries.size() == 1);
    CHECK(last.value().entries.front().key == key(effect("8")));
    CHECK(create(*work.transaction(), effect("0")) == 3);
}

void damaged_progress(const fs::path& path)
{
    const auto legacy = config(path, 0);
    auto cfg = config(path, 4);
    seed(*open(legacy));
    const auto first = advance(cfg, 2, 1);
    CHECK(first.phase == Phase::Populate && first.effects == 2 && first.hints == 2);
    damage(cfg, [](Table& table, auto& tx) {
        const auto key = std::string("\1\0", 2) + "imtg/schema/v1";
        auto marker = table.find(key, tx);
        // Change just the low byte of the visible row counter. Preserve
        // the cursor, old hint count, target schema and phase.
        constexpr auto effects_low = 4 + 21 + 1 + 8 + 7;
        CHECK(marker && marker->substr(0, 4) == "IMB2" && marker->at(effects_low) == 2);
        marker->at(effects_low) ^= 1;
        CHECK(table.erase(key, tx));
        CHECK(table.insert(key, *marker, tx));
    }, "meta");
    const auto next = MdbxStorageBackend::rebuild_outbox_offline(cfg, 2, 100);
    CHECK(!next && next.error().code == ErrorCode::StorageSchemaFailure);
    CHECK(!MdbxStorageBackend::open(cfg));
    CHECK(!MdbxStorageBackend::open(legacy));
}

void oversized_tail(const fs::path& path)
{
    auto cfg = config(path, 3);
    cfg.scan_limits.max_key_bytes = 512;
    CHECK(open(cfg)->close());
    damage(cfg, [](Table& table, auto& tx) {
        CHECK(table.insert(std::string(514, '\xff'), std::string(7, '\0') + '\1', tx));
    });
    auto backend = open(cfg);
    auto read = begin(*backend, TransactionMode::ReadOnly);
    const auto checked = cfg.schema.outbox_due.verify_page(*read.transaction(), 8);
    CHECK(!checked && checked.error().code == ErrorCode::StorageReadLimitExceeded);
}

void corruptions(const fs::path& path)
{
    auto cfg = config(path, 1);
    seed(*open(cfg));
    std::uint64_t epoch = 1;
    const auto candidate = effect("5");
    const auto position = key(candidate);
    const auto old = key(effect("5", ClockTime{-1ms}));
    const auto revision = std::string(7, '\0') + '\1';
    for (auto issue : {OutboxIndexIssue::Missing, OutboxIndexIssue::Duplicate, OutboxIndexIssue::Deadline,
                       OutboxIndexIssue::Orphan, OutboxIndexIssue::Stale, OutboxIndexIssue::Revision,
                       OutboxIndexIssue::None}) {
        damage(cfg, [&](Table& table, auto& tx) {
            switch (issue) {
            case OutboxIndexIssue::Missing:
                CHECK(table.erase(position, tx));
                break;
            case OutboxIndexIssue::Duplicate:
                CHECK(table.insert(old, revision, tx));
                break;
            case OutboxIndexIssue::Deadline:
                CHECK(table.erase(position, tx));
                CHECK(table.insert(old, revision, tx));
                break;
            case OutboxIndexIssue::Orphan:
                CHECK(table.insert(key(effect("absent")), revision, tx));
                break;
            case OutboxIndexIssue::Stale:
                CHECK(table.insert(key(effect("9")), revision, tx));
                break;
            case OutboxIndexIssue::Revision:
                CHECK(table.erase(position, tx));
                CHECK(table.insert(position, std::string(7, '\0') + '\2', tx));
                break;
            case OutboxIndexIssue::None:
                CHECK(table.erase(position, tx));
                CHECK(table.insert(position, "bad", tx));
                break;
            }
        });
        {
            auto backend = open(cfg);
            if (issue == OutboxIndexIssue::Missing || issue == OutboxIndexIssue::Revision
                || issue == OutboxIndexIssue::Deadline || issue == OutboxIndexIssue::None) {
                auto read = begin(*backend, TransactionMode::ReadOnly);
                CHECK(!OutboxRepository{}.load(candidate.id, *read.transaction()));
            }
            if (issue == OutboxIndexIssue::None) {
                auto check = begin(*backend, TransactionMode::ReadOnly);
                CHECK(!cfg.schema.outbox_due.verify_page(*check.transaction(), 16));
            } else {
                CHECK(audit(*backend) == issue);
            }
            auto work = begin(*backend);
            const auto page = OutboxRepository{3, 32}.claim_outbox_effects(
                20, ClockTime{}, 1s, {}, *work.transaction());
            if (issue == OutboxIndexIssue::Missing) {
                CHECK(page && page.value().effects.size() == 7); // no fallback scan
                work.rollback();
                auto reject = begin(*backend);
                CHECK(!reject.transaction()->erase("outbox_effects", candidate.id.value, 1));
                CHECK(reject.commit().outcome == CommitOutcome::Failed);
            } else {
                CHECK(!page && work.commit().outcome == CommitOutcome::Failed);
            }
        }
        cfg = config(path, ++epoch);
        CHECK(advance(cfg, 2, 100).phase == Phase::Ready);
        check_effects(*open(cfg)); // earlier staged claims never leaked
    }
}

int child(std::string_view command, const fs::path& path)
{
    auto cfg = config(path, 9);
    if (command == "seed") {
        seed(*open(config(path, 0)));
        return 0;
    }
    if (command == "migration-staged" || command == "migration-committed") {
        interruption = command;
        advance(cfg, 3, 1);
        return 1;
    }
    if (command == "finish") {
        CHECK(!MdbxStorageBackend::open(cfg));
        CHECK(!MdbxStorageBackend::open(config(path, 0)));
        const auto result = advance(cfg, 3, 100);
        CHECK(result.phase == Phase::Ready && result.effects == 12 && result.hints == 8);
        check_effects(*open(cfg));
        return 0;
    }
    auto backend = open(cfg);
    if (command == "verify") {
        CHECK(audit(*backend) == OutboxIndexIssue::None);
        auto read = begin(*backend, TransactionMode::ReadOnly);
        const auto applied = OutboxRepository{}.load(effect("0").id, *read.transaction());
        CHECK(applied && applied.value() && applied.value()->state == OutboxEffectState::ClaimedBeforeDispatch);
        CHECK(applied.value()->revision == 2 && applied.value()->claim_token.value == 1);
        commit(read);
        return 0;
    }
    check_effects(*backend);
    auto work = begin(*backend);
    interruption = command;
    const auto page = OutboxRepository{}.claim_outbox_effects(1, ClockTime{}, 1s, {}, *work.transaction());
    CHECK(page && page.value().effects.size() == 1 && page.value().effects.front().id == effect("0").id);
    commit(work);
    if (command == "after") std::_Exit(84);
    return 1;
}

void failure(const fs::path& path)
{
    auto backend = open(config(path, 4));
    seed(*backend);
    auto work = begin(*backend);
    CHECK(work.transaction()->create_if_absent("meta", "also", "before"));
    interruption = "due-canonical";
    bool threw = false;
    try {
        static_cast<void>(OutboxRepository{}.claim_outbox_effects(1, {}, 1s, {}, *work.transaction()));
    } catch (const std::bad_alloc&) {
        threw = true;
    }
    interruption = {};
    CHECK(threw && work.commit().outcome == CommitOutcome::Failed);
    check_effects(*backend);
    auto read = begin(*backend, TransactionMode::ReadOnly);
    const auto earlier = read.transaction()->read("meta", "also");
    CHECK(earlier && !earlier.value());
}

void full_during_conversion(const fs::path& path)
{
    auto legacy = config(path, 0);
    MdbxGeometry tiny;
    tiny.size_upper = tiny.size_lower;
    tiny.growth_step = tiny.size_lower;
    legacy.geometry = tiny;
    {
        auto backend = open(legacy);
        auto work = begin(*backend);
        for (int i = 0; i != 960; ++i) create(*work.transaction(), effect(std::to_string(i)));
        commit(work);
    }
    auto target = legacy;
    target.schema = schema(2);
    const auto first = advance(target, 2, 1);
    CHECK(first.phase == Phase::Populate && first.effects == 2);
    const auto result = MdbxStorageBackend::rebuild_outbox_offline(target, 64, 256);
    CHECK(!result && (result.error().code == ErrorCode::StorageUnavailable
        || result.error().code == ErrorCode::StorageUnknownCommit));
    // The provider may refuse the store or report failure at commit.
    CHECK(result.error().message.find("MDBX_MAP_FULL") != std::string::npos
        || result.error().message.find(std::to_string(MDBX_MAP_FULL)) != std::string::npos);
    CHECK(!MdbxStorageBackend::open(target));
    CHECK(!MdbxStorageBackend::open(legacy));
}

void full(const fs::path& path)
{
    auto cfg = config(path, 1);
    MdbxGeometry tiny_map;
    tiny_map.size_upper = tiny_map.size_lower;
    tiny_map.growth_step = tiny_map.size_lower;
    tiny_map.shrink_threshold = 0;
    cfg.geometry = tiny_map;
    auto backend = open(cfg);
    auto work = begin(*backend);
    bool refused = false;
    for (int i = 0; i < 5000; ++i) {
        const auto row = effect("fill-" + std::to_string(i));
        const auto stage = work.transaction()->create_if_absent("outbox_effects", row.id.value, bytes(row));
        if (stage) continue;
        CHECK(stage.error().code == ErrorCode::StorageUnavailable);
        refused = true;
        break;
    }
    CHECK(refused && work.commit().outcome == CommitOutcome::Failed);
    auto check = begin(*backend, TransactionMode::ReadOnly);
    CHECK(hints(*check.transaction()).empty());
    const auto rows = check.transaction()->scan("outbox_effects", {}, 1);
    CHECK(rows && rows.value().empty());
}
} // namespace

int main(int argc, char** argv)
{
    try {
        if (argc == 3) return child(argv[1], argv[2]);
        const auto folder = fs::current_path() /
            ("recovery-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        CHECK(fs::create_directory(folder));
        migration(folder / "migration");
        repository_rollout(folder / "convert-in-flight", 0);
        repository_rollout(folder / "rebuild-in-flight", 7);
        damaged_progress(folder / "progress");
        reserved_render_data(folder / "reserved-before", false);
        reserved_render_data(folder / "reserved-resume", true);
        deleted_prefix(folder / "deleted-prefix");
        failure(folder / "failure");
        oversized_tail(folder / "oversized");
        corruptions(folder / "damage");
        full(folder / "full");
        full_during_conversion(folder / "full-conversion");
        fs::remove_all(folder);
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
