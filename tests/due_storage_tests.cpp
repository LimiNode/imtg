#include "due_fixture.hpp"

#ifdef IMTG_TEST_MDBX
#include <imtg/storage/mdbx_storage.hpp>
#include <filesystem>
#endif

#include <algorithm>
#include <iostream>

namespace {
using namespace due_test;

void projection()
{
    CHECK(!OutboxRepository::due_index(0));
    CHECK(!StorageSchema{}.outbox_due.project("x", "invalid"));
    auto candidate = effect("edge", ClockTime{-1ms});
    const auto minus = key(candidate);
    CHECK(minus.substr(0, 8) == std::string("\x7f\xff\xff\xff\xff\xff\xff\xff", 8));
    CHECK(minus.substr(8) == candidate.id.value);
    candidate.next_eligible_at = ClockTime{};
    const auto zero = key(candidate);
    CHECK(minus < zero);
    CHECK(zero.substr(0, 8) == std::string("\x80\0\0\0\0\0\0\0", 8));
    candidate.next_eligible_at = ClockTime{1ms};
    const auto plus = key(candidate);
    CHECK(zero < plus);
    candidate.next_eligible_at = ClockTime{1us};
    CHECK(key(candidate) == plus);
    candidate.next_eligible_at = ClockTime{-1us};
    CHECK(key(candidate) == zero);
    CHECK(!schema().outbox_due.project("forged", bytes(candidate)));
    CHECK(!schema().outbox_due.project(candidate.id.value, "OE2"));
    candidate.state = OutboxEffectState::ClaimedBeforeDispatch;
    candidate.claim_token = ClaimToken{1};
    candidate.lease_until = ClockTime{1ms};
    CHECK(key(candidate) == plus);
    candidate.next_eligible_at = ClockTime{2ms};
    CHECK(key(candidate) > plus);
    candidate.state = OutboxEffectState::DispatchAdmitted;
    CHECK(key(candidate) == plus);
    for (auto state : {OutboxEffectState::Failed, OutboxEffectState::Succeeded,
                       OutboxEffectState::UnknownOutcome, OutboxEffectState::Superseded}) {
        candidate.state = state;
        if (state == OutboxEffectState::Superseded) candidate.superseded_by = effect("new").id;
        const auto result = schema().outbox_due.project(candidate.id.value, bytes(candidate));
        CHECK(result && !result.value());
    }
}

void single_hint(ITransaction& tx, const OutboxEffect& candidate, StorageRevision revision)
{
    const auto rows = hints(tx);
    CHECK(rows.size() == 1 && rows.front().key == key(candidate));
    CHECK(rows.front().record.value.empty() && rows.front().record.revision == revision);
    const auto point = tx.read("outbox_due", rows.front().key);
    CHECK(point && point.value() && point.value()->revision == revision);
}

void projection_access(ITransaction& tx, const OutboxEffect& candidate, StorageRevision revision)
{
    const auto position = key(candidate);
    const auto absent = key(effect("absent"));
    CHECK(tx.watch("outbox_effects", candidate.id.value, revision));
    const auto present_hint = tx.watch("outbox_due", position, revision);
    const auto absent_hint = tx.watch("outbox_due", absent, 0);
    CHECK(!present_hint && present_hint.error().code == ErrorCode::InvalidArgument);
    CHECK(!absent_hint && absent_hint.error().code == ErrorCode::InvalidArgument);
    const auto missing = tx.read("outbox_due", absent);
    CHECK(missing && !missing.value());
    const auto prefix = position.substr(0, 8);
    const auto truncated = tx.read("outbox_due", prefix);
    CHECK(!truncated && truncated.error().code == ErrorCode::InvalidArgument);
    const auto range = tx.scan_range_page("outbox_due", prefix, position, 1);
    CHECK(range && range.value().entries.size() == 1 && range.value().entries[0].key == position);
    const auto reserved = tx.read("render_intents_due", position);
    const auto page = tx.scan_page("render_intents_due", {}, 1);
    const auto fence = tx.watch("render_intents_due", position, 0);
    CHECK(!reserved && reserved.error().code == ErrorCode::InvalidArgument);
    CHECK(!page && page.error().code == ErrorCode::InvalidArgument);
    CHECK(!fence && fence.error().code == ErrorCode::InvalidArgument);
    CHECK(tx.state() == TransactionState::Active);
}

void exercise(IStorageBackend& backend)
{
    auto candidate = effect("row");
    {
        auto work = begin(backend);
        auto& tx = *work.transaction();
        CHECK(tx.outbox_due_epoch() == 7);
        CHECK(hints(tx).empty());
        CHECK(create(tx, candidate) == 1);
        single_hint(tx, candidate, 1);
        projection_access(tx, candidate, 1);
        CHECK(tx.erase("outbox_effects", candidate.id.value, 1));
        CHECK(hints(tx).empty());
        CHECK(create(tx, candidate) == 1);
        candidate.next_eligible_at = ClockTime{-100ms};
        CHECK(change(tx, candidate, 1) == 1);
        single_hint(tx, candidate, 1);
        commit(work);
    }
    {
        auto read = begin(backend, TransactionMode::ReadOnly);
        projection_access(*read.transaction(), candidate, 1);
        commit(read);
    }
    {
        auto work = begin(backend);
        auto& tx = *work.transaction();
        candidate.state = OutboxEffectState::RetryableFailure;
        CHECK(change(tx, candidate, 1) == 2);
        single_hint(tx, candidate, 2);
        candidate.next_eligible_at = ClockTime{200ms};
        CHECK(change(tx, candidate, 2) == 2);
        single_hint(tx, candidate, 2);
        commit(work);
    }
    // Both projection and owning decode must validate the same payload
    // bytes, including embedded NULs, on raw writes of either envelope.
    for (const bool legacy : {false, true}) {
        std::string payload(65536, 'q');
        payload[256] = '\0';
        auto update = effect("row", {}, payload);
        auto wire = bytes(update);
        if (legacy) {
            wire[2] = '1';
            wire.pop_back();
        }
        auto owned = decode_outbox_effect(wire);
        CHECK(owned && owned.value().payload == payload);
        auto work = begin(backend);
        auto& tx = *work.transaction();
        CHECK(tx.write("outbox_effects", candidate.id.value, wire, 2));
        single_hint(tx, update, 3);
        const auto start = wire.find(payload);
        CHECK(start != std::string::npos);
        wire[start + 300] ^= 1;
        CHECK(owned.value().payload == payload);
        const auto broken = decode_outbox_effect(wire);
        CHECK(!broken && broken.error().code == ErrorCode::PayloadVersionMismatch);
        const auto rejected = tx.write("outbox_effects", candidate.id.value, wire, 3);
        CHECK(!rejected && tx.state() == TransactionState::RolledBack);
        CHECK(work.commit().outcome == CommitOutcome::Failed);
    }
    for (const bool malformed : {true, false}) {
        auto work = begin(backend);
        auto& tx = *work.transaction();
        CHECK(tx.create_if_absent("meta", "unrelated", "this must roll back"));
        const auto bad = malformed ? tx.write("outbox_effects", candidate.id.value, "bad", 2)
                                   : tx.create_if_absent("outbox_due", key(candidate), "forged");
        CHECK(!bad && tx.state() == TransactionState::RolledBack);
        CHECK(work.commit().outcome == CommitOutcome::Failed);
    }
    {
        auto work = begin(backend);
        auto& tx = *work.transaction();
        const auto unrelated = tx.read("meta", "unrelated");
        CHECK(unrelated && !unrelated.value());
        single_hint(tx, candidate, 2);
        CHECK(tx.erase("outbox_effects", candidate.id.value, 2));
        CHECK(hints(tx).empty());
        commit(work);
    }
    {
        auto work = begin(backend);
        CHECK(create(*work.transaction(), candidate) == 4); // canonical ABA fence
        single_hint(*work.transaction(), candidate, 4);
        commit(work);
    }
    {
        auto work = begin(backend);
        auto& tx = *work.transaction();
        auto early = effect("a", ClockTime{-1ms});
        auto equal = effect("b", ClockTime{200ms});
        create(tx, early);
        create(tx, equal);
        const auto all = hints(tx);
        CHECK(all.size() == 3 && all[0].key == key(early));
        CHECK(all[1].key == std::min(key(candidate), key(equal)));
        CHECK(all[2].key == std::max(key(candidate), key(equal)));
        const auto one = tx.scan_range_page("outbox_due", all[0].key, all[1].key, 3);
        CHECK(one && one.value().entries.size() == 1 && one.value().entries[0].key == all[1].key);
        work.rollback();
    }
    {
        auto work = begin(backend);
        single_hint(*work.transaction(), candidate, 4);
        candidate.state = OutboxEffectState::Failed;
        CHECK(change(*work.transaction(), candidate, 4) == 5);
        CHECK(hints(*work.transaction()).empty());
        commit(work);
    }
}

void canonical_watch_survives_deadline_round_trip()
{
    InMemoryStorageBackend memory(schema());
    const auto row = effect("reschedule");
    auto later = row;
    later.next_eligible_at = ClockTime{5ms};
    auto seed = begin(memory);
    CHECK(create(*seed.transaction(), row) == 1);
    commit(seed);

    auto observer = begin(memory);
    CHECK(!observer.transaction()->watch("outbox_due", key(later), 0));
    CHECK(observer.transaction()->watch("outbox_effects", row.id.value, 1));
    CHECK(observer.transaction()->create_if_absent("meta", "dependent", "stale"));
    auto move = begin(memory);
    CHECK(change(*move.transaction(), later, 1) == 2);
    commit(move);
    auto restore = begin(memory);
    CHECK(change(*restore.transaction(), row, 2) == 3);
    commit(restore);

    CHECK(observer.commit().outcome == CommitOutcome::RejectedConflict);
    auto current = begin(memory, TransactionMode::ReadOnly);
    single_hint(*current.transaction(), row, 3);
    const auto marker = current.transaction()->read("meta", "dependent");
    CHECK(marker && !marker.value());
    commit(current);
}

void concurrent_publication()
{
    InMemoryStorageBackend memory(schema());
    auto first = begin(memory);
    auto stale = begin(memory);
    auto row = effect("race");
    create(*first.transaction(), row);
    row.next_eligible_at = ClockTime{5ms};
    create(*stale.transaction(), row);
    commit(first);
    CHECK(stale.commit().outcome == CommitOutcome::RejectedConflict);
    row.next_eligible_at = ClockTime{};
    for (bool published : {false, true}) {
        auto work = begin(memory);
        auto moved = row;
        moved.next_eligible_at = ClockTime{8ms};
        CHECK(change(*work.transaction(), moved, 1) == 2);
        InMemoryFailureInjection injection;
        injection.unknown_before_publish = !published;
        injection.unknown_after_publish = published;
        memory.set_failure_injection(injection);
        CHECK(work.commit().outcome == CommitOutcome::Unknown);
        auto read = begin(memory, TransactionMode::ReadOnly);
        single_hint(*read.transaction(), published ? moved : row, published ? 2 : 1);
        const auto actual = OutboxRepository{}.load(row.id, *read.transaction());
        CHECK(actual && actual.value());
        CHECK(actual.value()->next_eligible_at == (published ? moved : row).next_eligible_at);
        commit(read);
    }
}

#ifdef IMTG_TEST_MDBX
void persistent()
{
    namespace fs = std::filesystem;
    const auto path = fs::current_path() /
        ("due-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    CHECK(fs::create_directory(path));
    MdbxStorageConfig config;
    config.path = (path / "db").string();
    config.schema = schema();
    CHECK(!MdbxStorageBackend::open(config));
    config.max_dbs = 12;
    {
        auto opened = MdbxStorageBackend::open(config);
        CHECK(opened);
        exercise(*opened.value());
        CHECK(opened.value()->close());
    }
    config.schema = StorageSchema{1, {}};
    CHECK(!MdbxStorageBackend::open(config));
    config.schema = schema(8);
    CHECK(!MdbxStorageBackend::open(config));
    config.schema = schema();
    config.read_only = true;
    {
        auto reopened = MdbxStorageBackend::open(config);
        CHECK(reopened);
        auto read = begin(*reopened.value(), TransactionMode::ReadOnly);
        CHECK(hints(*read.transaction()).empty());
        const auto value = OutboxRepository{}.load(effect("row").id, *read.transaction());
        CHECK(value && value.value() && value.value()->state == OutboxEffectState::Failed);
        commit(read);
    }
    config.path = (path / "legacy").string();
    config.read_only = false;
    config.schema = StorageSchema{1, {}};
    CHECK(MdbxStorageBackend::open(config));
    config.schema = schema();
    CHECK(!MdbxStorageBackend::open(config));
    config.schema = StorageSchema{1, {}};
    CHECK(MdbxStorageBackend::open(config));
    config.path = (path / "caps").string();
    config.schema = schema();
    const auto exact = effect("cap");
    config.scan_limits.max_key_bytes = key(exact).size();
    config.scan_limits.max_records = 1;
    {
        auto opened = MdbxStorageBackend::open(config);
        CHECK(opened);
        auto work = begin(*opened.value());
        auto& tx = *work.transaction();
        create(tx, exact);
        create(tx, effect("abc"));
        const auto page = tx.scan_range_page("outbox_due", {}, {}, 3);
        CHECK(page && page.value().entries.size() == 1 && page.value().resume_after);
        const auto refused = tx.read("outbox_due", std::string(65537, 'x'));
        CHECK(!refused && refused.error().code == ErrorCode::StorageRecordTooLarge);
        commit(work);
        auto next = begin(*opened.value());
        const auto last = next.transaction()->scan_range_page(
            "outbox_due", *page.value().resume_after, {}, 1);
        CHECK(last && last.value().entries.size() == 1);
        CHECK(last.value().entries.front().key > *page.value().resume_after);
        const auto over = effect("caps");
        const auto result = next.transaction()->create_if_absent("outbox_effects", over.id.value, bytes(over));
        CHECK(!result && result.error().code == ErrorCode::StorageReadLimitExceeded);
        CHECK(next.commit().outcome == CommitOutcome::Failed);
    }
    fs::remove_all(path);
}
#endif
} // namespace

int main()
{
    try {
        projection();
        canonical_watch_survives_deadline_round_trip();
        concurrent_publication();
        imtg::InMemoryStorageBackend memory(due_test::schema());
        exercise(memory);
#ifdef IMTG_TEST_MDBX
        persistent();
#endif
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
