#include "due_fixture.hpp"

#ifdef IMTG_TEST_MDBX
#include <imtg/storage/mdbx_storage.hpp>
#include <filesystem>
#endif

#include <algorithm>
#include <atomic>
#include <iostream>
#include <mutex>
#include <set>
#include <thread>
#include <utility>

namespace {
using namespace due_test;

OutboxEffectPage turn(IStorageBackend& backend, ClockTime now, std::size_t limit = 2,
                      std::string_view cursor = {}, std::size_t budget = 3)
{
    auto work = begin(backend);
    auto page = OutboxRepository{2, budget}.claim_outbox_effects(
        limit, now, 100ms, cursor, *work.transaction());
    if (!page) throw std::runtime_error(page.error().message);
    CHECK(page.value().examined <= budget && page.value().effects.size() <= limit);
    commit(work);
    return std::move(page).value();
}

void reject(IStorageBackend& backend, ClockTime now, const std::string& cursor)
{
    auto work = begin(backend);
    const auto rejected = OutboxRepository{}.claim_outbox_effects(
        10, now, 100ms, cursor, *work.transaction());
    CHECK(!rejected && work.commit().outcome == CommitOutcome::Failed);
}

void paging(IStorageBackend& backend)
{
    seed_context(backend);
    const auto now = ClockTime{0ms};
    CHECK(turn(backend, now).examined == 0);
    std::vector<std::string> ids;
    const auto later = effect("future", ClockTime{1ms});
    const auto early = effect("negative", ClockTime{-1ms});
    auto work = begin(backend);
    for (int i = 9; i >= 0; --i) {
        const auto candidate = effect(std::to_string(i));
        create(*work.transaction(), candidate);
        ids.push_back(candidate.id.value);
    }
    create(*work.transaction(), early);
    create(*work.transaction(), later);
    commit(work);
    std::sort(ids.begin(), ids.end());
    CHECK(turn(backend, ClockTime{-1001us}).examined == 0);
    const auto negative = turn(backend, ClockTime{-1us});
    CHECK(negative.examined == 1 && negative.effects.size() == 1);
    CHECK(negative.effects[0].id == early.id);
    auto page = turn(backend, now, 7);
    CHECK(page.effects.size() == 3 && page.continuation);
    const auto cursor = *page.continuation;
    reject(backend, now, "OBC1");
    reject(backend, now, "RDC1" + cursor.substr(4));
    reject(backend, now, cursor.substr(0, cursor.size() - 1));
    reject(backend, now, cursor + "x");
    // Keep length, domain, epoch and the OE1:LES1 marker intact. This
    // changes a hex digit of the embedded render-intent length.
    auto corrupted = cursor;
    constexpr auto slot_length = 4 + 8 + 8 + 8 + 8 + 12;
    CHECK(corrupted.size() > slot_length + 13);
    corrupted[slot_length + 12] = 'f';
    reject(backend, now, corrupted);
    corrupted = cursor;
    const auto target_tag = corrupted.find("4c5431", slot_length); // LT1
    CHECK(target_tag != std::string::npos);
    corrupted[target_tag] = '5';
    reject(backend, now, corrupted);
    corrupted = cursor;
    corrupted[corrupted.size() - 20] = 'f'; // kind before one-byte position
    reject(backend, now, corrupted);
    reject(backend, ClockTime{-1ms}, cursor);
    InMemoryStorageBackend different(schema(8));
    reject(different, now, cursor);
    InMemoryStorageBackend legacy;
    reject(legacy, now, cursor);

    // Advance a frozen pass despite continuous inserts before its frontier.
    auto moved = effect("5");
    moved.next_eligible_at = ClockTime{-5ms};
    auto changed = begin(backend);
    CHECK(change(*changed.transaction(), moved, 1) == 2);
    commit(changed);
    ids.erase(std::find(ids.begin(), ids.end(), moved.id.value));
    std::vector<std::string> seen;
    std::size_t extra = 0;
    for (;;) {
        for (const auto& value : page.effects) seen.push_back(value.id.value);
        if (!page.continuation) break;
        CHECK(++extra < 10);
        auto insert = begin(backend);
        create(*insert.transaction(), effect("insert-" + std::to_string(extra), ClockTime{-2ms}));
        commit(insert);
        page = turn(backend, ClockTime{10ms}, 2, *page.continuation);
    }
    CHECK(seen == ids);
    const auto restart = turn(backend, ClockTime{10ms}, 20, {}, 20);
    CHECK(restart.effects.size() == extra + 2);
    CHECK(restart.effects.front().id == moved.id);
    CHECK(restart.effects.back().id == later.id);
    CHECK(turn(backend, ClockTime{11ms}).examined == 0);
}

void lifecycle(IStorageBackend& backend)
{
    seed_context(backend);
    const auto now = ClockTime{};
    auto pending = effect("single");
    OutboxRepository repo;
    {
        auto setup = begin(backend);
        CHECK(repo.create_or_validate(pending, *setup.transaction()));
        commit(setup);
    }
    const auto first = turn(backend, now);
    CHECK(first.examined == 1 && first.effects.size() == 1);
    auto live = first.effects.front();
    for (int i = 1; i <= 500; ++i) {
        auto work = begin(backend);
        const auto renewed = repo.renew_outbox_effect(live.id, live.claim_token, live.revision,
            now, now + 100ms + std::chrono::milliseconds{i}, *work.transaction());
        CHECK(renewed);
        live = renewed.value();
        const auto rows = hints(*work.transaction());
        CHECK(rows.size() == 1 && rows[0].key == key(live) && rows[0].record.revision == live.revision);
        commit(work);
    }
    CHECK(turn(backend, now + 599ms).examined == 0);
    const auto expired = turn(backend, now + 600ms);
    CHECK(expired.effects.size() == 1 && expired.effects[0].claim_token.value == 2);
    auto next = expired.effects[0];
    {
        auto work = begin(backend);
        CHECK(!repo.mark_dispatch_admitted(live.id, live.claim_token, live.revision,
                                             now + 600ms, *work.transaction()));
        CHECK(work.commit().outcome == CommitOutcome::Failed);
    }
    {
        auto work = begin(backend);
        CHECK(repo.record_retryable_failure(next.id, next.claim_token, next.revision,
            now + 601ms, now + 650ms, *work.transaction()));
        commit(work);
    }
    CHECK(turn(backend, now + 649ms).examined == 0);
    const auto retry = turn(backend, now + 650ms);
    CHECK(retry.effects.size() == 1 && retry.effects[0].claim_token.value == 3);
    next = retry.effects[0];
    {
        auto work = begin(backend);
        CHECK(repo.mark_dispatch_admitted(next.id, next.claim_token, next.revision,
                                           now + 651ms, *work.transaction()));
        commit(work);
    }
    const auto quarantined = turn(backend, now + 750ms);
    CHECK(quarantined.effects.empty() && quarantined.examined == 1);
    CHECK(turn(backend, now + 751ms).examined == 0);
    {
        auto work = begin(backend);
        const auto unknown = repo.load(next.id, *work.transaction());
        CHECK(unknown && unknown.value() && unknown.value()->state == OutboxEffectState::UnknownOutcome);
        const auto owner = work.transaction()->read("outbox_dispatch_targets", next.slot.target_identity);
        CHECK(owner && owner.value());
        CHECK(hints(*work.transaction()).empty());
        CHECK(!repo.retry_unknown_effect(next.id, next.claim_token, unknown.value()->revision,
            now + 751ms, false, now + 760ms, *work.transaction()));
        CHECK(work.commit().outcome == CommitOutcome::Failed);
    }
    {
        auto work = begin(backend);
        const auto unknown = repo.load(next.id, *work.transaction());
        CHECK(unknown && unknown.value());
        CHECK(repo.retry_unknown_effect(next.id, next.claim_token, unknown.value()->revision,
            now + 751ms, true, now + 760ms, *work.transaction()));
        commit(work);
    }
    CHECK(turn(backend, now + 759ms).examined == 0);
    const auto resolved = turn(backend, now + 760ms);
    CHECK(resolved.effects.size() == 1);
    next = resolved.effects[0];
    {
        auto work = begin(backend);
        const auto admitted = repo.mark_dispatch_admitted(next.id, next.claim_token, next.revision,
                                                          now + 761ms, *work.transaction());
        CHECK(admitted);
        next = admitted.value();
        commit(work);
    }
    {
        AppliedTargetRepository targets;
        auto work = begin(backend);
        CHECK(repo.acknowledge_success(next.id, next.claim_token, next.revision, now + 762ms,
                                      "message", targets, *work.transaction()));
        CHECK(hints(*work.transaction()).empty());
        commit(work);
    }
    CHECK(turn(backend, now + 5s).examined == 0);
}

void uncertain_claim()
{
    InMemoryStorageBackend memory(schema());
    seed_context(memory);
    const auto candidate = effect("unknown");
    auto seed = begin(memory);
    create(*seed.transaction(), candidate);
    commit(seed);
    for (bool published : {false, true}) {
        auto work = begin(memory);
        const auto page = OutboxRepository{}.claim_outbox_effects(1, {}, 1s, {}, *work.transaction());
        CHECK(page && page.value().effects.size() == 1);
        const auto& tentative = page.value().effects.front();
        InMemoryFailureInjection injection;
        injection.unknown_before_publish = !published;
        injection.unknown_after_publish = published;
        memory.set_failure_injection(injection);
        CHECK(work.commit().outcome == CommitOutcome::Unknown);

        auto read = begin(memory, TransactionMode::ReadOnly);
        const auto observed = OutboxRepository{}.load(candidate.id, *read.transaction());
        CHECK(observed && observed.value());
        const auto& row = *observed.value();
        CHECK(row.revision == (published ? tentative.revision : 1));
        CHECK(row.claim_token.value == (published ? tentative.claim_token.value : 0));
        CHECK(row.state == (published ? OutboxEffectState::ClaimedBeforeDispatch : OutboxEffectState::Pending));
        CHECK(row.payload == candidate.payload && row.id == candidate.id);
        const auto index = hints(*read.transaction());
        CHECK(index.size() == 1 && index[0].record.revision == row.revision);
        CHECK(index[0].key == key(row));
        const auto other = read.transaction()->read("outbox_due", key(published ? candidate : tentative));
        CHECK(other && !other.value());
        commit(read);
    }
    CHECK(turn(memory, ClockTime{999ms}).examined == 0);
}

void sparse(IStorageBackend& backend)
{
    seed_context(backend);
    auto seed = begin(backend);
    for (int i = 0; i < 256; ++i) {
        auto dormant = effect("history-" + std::to_string(i), ClockTime{24h});
        if (i % 2 == 0) dormant.state = OutboxEffectState::Failed;
        create(*seed.transaction(), dormant);
    }
    auto exhausted = effect("spent", ClockTime{-1ms});
    exhausted.attempt_count = 8;
    create(*seed.transaction(), exhausted);
    auto tail = effect("zz-last");
    create(*seed.transaction(), tail);
    commit(seed);
    const auto first = turn(backend, ClockTime{}, 1, {}, 1);
    CHECK(first.examined == 1 && first.effects.empty() && first.continuation);
    const auto second = turn(backend, ClockTime{}, 1, *first.continuation, 1);
    CHECK(second.examined == 1 && second.effects.size() == 1 && second.effects.front().id == tail.id);
    CHECK(turn(backend, ClockTime{}).examined == 0);
    auto read = begin(backend, TransactionMode::ReadOnly);
    const auto spent = OutboxRepository{}.load(exhausted.id, *read.transaction());
    CHECK(spent && spent.value() && spent.value()->state == OutboxEffectState::Failed);
    commit(read);
}

// Independently order signed times and binary positions. Do not construct
// expected rows using the projection, its byte order or its cursor codec.
void compare_to_schedule(IStorageBackend& backend)
{
    using Entry = std::pair<ClockTime, std::string>;
    std::vector<OutboxEffect> source;
    seed_context(backend);
    auto seed = begin(backend);
    for (int i = 0; i != 97; ++i) {
        const auto position = std::string("p\0", 2) + static_cast<char>(i + 150);
        auto row = effect(position, ClockTime{std::chrono::milliseconds{(i * 13) % 17 - 8}});
        if (i % 7 == 0) row.state = OutboxEffectState::Failed;
        row.revision = create(*seed.transaction(), row);
        source.push_back(row);
    }
    commit(seed);
    for (int round = 0; round < 9; ++round) {
        std::vector<Entry> expected;
        auto rewrite = begin(backend);
        for (std::size_t i = 0; i != source.size(); ++i) {
            auto& row = source[i];
            // Reset the synthetic fixture, including previously claimed rows.
            if (round) {
                row.state = (round + i) % 11 ? OutboxEffectState::Pending : OutboxEffectState::Failed;
                const auto ms = static_cast<int>((i * 13 + round * 7) % 17) - 8;
                row.next_eligible_at = ClockTime{std::chrono::milliseconds{ms}};
                row.revision = change(*rewrite.transaction(), row, row.revision);
            }
            if (row.state == OutboxEffectState::Pending && row.next_eligible_at <= ClockTime{}) {
                expected.emplace_back(row.next_eligible_at, row.id.value);
            }
        }
        commit(rewrite);
        std::sort(expected.begin(), expected.end());
        std::string cursor;
        std::size_t seen = 0;
        std::size_t turns = 0;
        const std::size_t cap = 1 + (round * 5) % 13;
        const std::size_t budget = 1 + (round * 7) % 11;
        do {
            CHECK(++turns <= expected.size() + 1);
            auto work = begin(backend);
            const auto page = OutboxRepository{1u + turns % 5, budget}.claim_outbox_effects(
                cap, ClockTime{}, 1h, cursor, *work.transaction());
            CHECK(page && page.value().examined <= budget && page.value().effects.size() <= cap);
            CHECK(page.value().examined == page.value().effects.size());
            commit(work);
            for (const auto& claimed : page.value().effects) {
                CHECK(seen < expected.size() && claimed.id.value == expected[seen].second);
                const auto it = std::find_if(source.begin(), source.end(),
                    [&](const auto& row) { return row.id == claimed.id; });
                CHECK(it != source.end() && claimed.revision == it->revision + 1);
                it->revision = claimed.revision;
                ++seen;
            }
            if (!page.value().continuation) break;
            CHECK(*page.value().continuation != cursor);
            cursor = *page.value().continuation;
        } while (true);
        CHECK(seen == expected.size());
        CHECK(turn(backend, ClockTime{}).examined == 0);
    }
}

void compete(IStorageBackend& backend)
{
    seed_context(backend);
    auto seed = begin(backend);
    for (int i = 0; i < 80; ++i) create(*seed.transaction(), effect(std::to_string(i)));
    commit(seed);
    std::mutex guard;
    std::set<std::string> seen;
    std::atomic<int> waiting{0};
    std::atomic<bool> failed{false};
    const auto worker = [&] {
        ++waiting;
        while (waiting.load() < 4) std::this_thread::yield();
        try {
            for (int i = 0; i < 200; ++i) {
                auto work = begin(backend);
                const auto page = OutboxRepository{3, 5}.claim_outbox_effects(
                    3, ClockTime{}, 1s, {}, *work.transaction());
                CHECK(page);
                const auto committed = work.commit();
                if (committed.outcome == CommitOutcome::RejectedConflict) continue;
                CHECK(committed.outcome == CommitOutcome::Committed);
                if (page.value().effects.empty()) return;
                std::lock_guard<std::mutex> lock(guard);
                for (const auto& value : page.value().effects) {
                    CHECK(value.claim_token.value == 1 && seen.insert(value.id.value).second);
                }
            }
            failed = true;
        } catch (...) {
            failed = true;
        }
    };
    std::vector<std::thread> pool;
    for (int i = 0; i < 4; ++i) pool.emplace_back(worker);
    for (auto& thread : pool) thread.join();
    CHECK(!failed.load() && seen.size() == 80);
}

#ifdef IMTG_TEST_MDBX
void candidate_budget()
{
    namespace fs = std::filesystem;
    const auto path = fs::current_path() /
        ("budget-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    CHECK(fs::create_directory(path));
    MdbxStorageConfig config;
    config.path = (path / "db").string();
    config.max_dbs = 12;
    config.schema = schema();
    config.scan_limits.max_bytes = 12 * 1024;
    auto opened = MdbxStorageBackend::open(config);
    CHECK(opened);
    auto& db = *opened.value();
    seed_context(db);
    const auto large = effect("5", {}, std::string(16384, 'X'));
    {
        auto setup = begin(db);
        for (int i = 0; i != 5; ++i)
            create(*setup.transaction(), effect(std::to_string(i), {}, std::string(4096, 'a')));
        create(*setup.transaction(), large);
        commit(setup);
    }

    std::string cursor;
    unsigned seen = 0;
    for (const auto width : {1u, 32u, 32u}) {
        auto work = begin(db);
        auto& tx = *work.transaction();
        const auto page = OutboxRepository{width, 20}.claim_outbox_effects(20, {}, 10s, cursor, tx);
        CHECK(page && page.value().continuation && *page.value().continuation != cursor);
        CHECK(page.value().examined == (seen == 4 ? 1u : 2u));
        CHECK(page.value().effects.size() == page.value().examined);
        for (const auto& item : page.value().effects) {
            CHECK(item.slot.effect_position == std::to_string(seen++));
        }
        cursor = *page.value().continuation;
        // A caller can still inspect an individual record and save progress.
        const auto ordinary = tx.read("outbox_effects", large.id.value);
        CHECK(ordinary && ordinary.value() && ordinary.value()->value == bytes(large));
        CHECK(tx.create_if_absent("event_journal", std::to_string(seen), cursor));
        commit(work);
    }
    CHECK(seen == 5);
    auto work = begin(db);
    CHECK(work.transaction()->create_if_absent("event_journal", "rollback", "test"));
    auto denied = OutboxRepository{}.claim_outbox_effects(20, {}, 10s, cursor, *work.transaction());
    CHECK(!denied && denied.error().code == ErrorCode::StorageReadLimitExceeded);
    CHECK(work.transaction()->state() == TransactionState::RolledBack);
    {
        auto check = begin(db, TransactionMode::ReadOnly);
        const auto row = OutboxRepository{}.load(large.id, *check.transaction());
        CHECK(row && row.value() && row.value()->state == OutboxEffectState::Pending);
        const auto absent = check.transaction()->read("event_journal", "rollback");
        CHECK(absent && !absent.value());
    }
    CHECK(db.close());
    fs::remove_all(path);
}
#endif

void run(void (*suite)(IStorageBackend&))
{
    InMemoryStorageBackend memory(schema());
    suite(memory);
#ifdef IMTG_TEST_MDBX
    namespace fs = std::filesystem;
    const auto path = fs::current_path() /
        ("claims-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    CHECK(fs::create_directory(path));
    MdbxStorageConfig config;
    config.path = (path / "db").string();
    config.max_dbs = 12;
    config.schema = schema();
    if (suite == compare_to_schedule) config.scan_limits.max_records = 2;
    {
        auto opened = MdbxStorageBackend::open(config);
        CHECK(opened);
        suite(*opened.value());
        CHECK(opened.value()->close());
    }
    fs::remove_all(path);
#endif
}
} // namespace

int main()
{
    try {
        uncertain_claim();
#ifdef IMTG_TEST_MDBX
        candidate_budget();
#endif
        run(sparse);
        run(paging);
        run(compare_to_schedule);
        run(lifecycle);
        run(compete);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
