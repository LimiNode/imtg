#include "trial.hpp"
#include <imtg/storage/time_encoding.hpp>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <utility>
#include <vector>

namespace trial {

using namespace imtg;
using namespace std::chrono_literals;

void check(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

template<typename T>
T take(Result<T> result)
{
    if (!result) throw std::runtime_error(result.error().message);
    return std::move(result).value();
}

std::string be64(std::uint64_t value)
{
    std::string bytes;
    for (int shift = 56; shift >= 0; shift -= 8) bytes.push_back(static_cast<char>(value >> shift));
    return bytes;
}

std::string deadline(ClockTime time)
{
    return be64(static_cast<std::uint64_t>(take(encode_storage_timestamp(time))) ^ (1ULL << 63));
}

mdbxc::MappedBytes mapped(const std::string& value)
{
    return {reinterpret_cast<const unsigned char*>(value.data()), value.size()};
}

void add(ITransaction& tx, bool effect, const std::string& key, StorageRevision rev)
{
    auto view = dynamic_cast<Access&>(tx).index(effect);
    const auto value = be64(rev);
    check(view.table.store_bytes(mapped(key), mapped(value), view.txn), "index insert failed");
    ++stats.puts;
    stats.index_bytes += key.size() + value.size();
}

void remove(ITransaction& tx, bool effect, const std::string& key)
{
    auto view = dynamic_cast<Access&>(tx).index(effect);
    check(view.table.erase(key, view.txn), "missing old index entry");
    ++stats.drops;
    stats.index_bytes += key.size();
}

// This trial has <64 due candidates and deliberately never translates an
// ID cursor into a time cursor. Restart at the earliest deadline after commit.
// Check the upper timestamp before admission, not in the visitor.
Result<StorageScanPage> select(ITransaction& tx, std::string_view space,
                               std::string_view continuation, std::size_t limit)
{
    const bool effect = space == "outbox_effects";
    check(effect || space == "render_intents", "unexpected index");
    check(continuation.empty() && limit >= 16, "trial requires one candidate page");
    auto view = dynamic_cast<Access&>(tx).index(effect);
    std::vector<std::string> ids;
    auto upper = deadline(now);
    // Both fixture ID alphabets start below FF. Timestamp ties sort by ID.
    upper.push_back('\xff');
    static_cast<void>(view.table.count(view.txn));
    auto status = view.table.for_each_range_view(be64(0), upper, view.budget,
        [&](mdbxc::MappedBytes key, mdbxc::MappedBytes value) {
            check(key.size > 8 && value.size == 8, "malformed index");
            ids.emplace_back(reinterpret_cast<const char*>(key.data + 8), key.size - 8);
            return ids.size() < limit;
        }, view.txn);
    check(status == mdbxc::ReadStatus::Complete, "incomplete trial index range");
    // The provider forbids nested access in a mapped visitor.
    StorageScanPage page;
    for (const auto& id : ids) {
        auto base = take(tx.read(space, id));
        check(base.has_value(), "orphan reference");
        page.entries.push_back({id, std::move(*base)});
    }
    return page;
}

constexpr std::size_t ready = 10;

struct Workload {
    bool effect;
    std::size_t count;
    bool front;
    std::size_t repeat;
    std::vector<std::string> expected;
};

struct Timing {
    std::vector<long long> elapsed;
    Timer::time_point start = Timer::now();

    void finish(Timer::time_point opened)
    {
        elapsed.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(
            Timer::now() - opened).count());
    }

    void emit(std::ostream& out, const Workload& run, const char* phase)
    {
        const auto wall = std::chrono::duration_cast<std::chrono::nanoseconds>(Timer::now() - start).count();
        std::sort(elapsed.begin(), elapsed.end());
        long long total = 0;
        for (auto v : elapsed) total += v;
        auto first = stats.first == Timer::time_point{} ? 0
            : std::chrono::duration_cast<std::chrono::nanoseconds>(stats.first - start).count();
        const auto& c = stats.cursor;
        const auto& p = stats.point;
        out << (run.effect ? "outbox" : "render") << ',' << run.count << ','
            << (run.front ? "front" : "tail") << ',' << run.repeat << ','
            << (indexed ? "index" : "scan") << ',' << phase << ',' << elapsed.size()
            << ',' << total << ',' << elapsed[(elapsed.size()-1)/2]
            << ',' << elapsed[(elapsed.size()*95-1)/100] << ',' << elapsed.back()
            << ',' << first << ',' << c.probes << ',' << c.records << ',' << c.bytes
            << ',' << p.probes << ',' << p.records << ',' << p.bytes << ',' << stats.examined
            << ',' << stats.domain_decodes << ',' << stats.writes << ',' << stats.puts
            << ',' << stats.drops << ',' << stats.index_bytes << ',' << wall << '\n';
        out.flush();
        check(out.good(), "CSV write failed");
    }
};

OutboxEffect make_effect(const ConversationKey& owner, const RenderIntentId& id)
{
    const auto target = take(make_logical_target_identity(owner, "body"));
    ReconciliationInput input{id, target, EffectKind::Edit, "body", 1, 0,
                              RenderPolicy::OnChange, 1, std::string(128, 'x')};
    input.conversation = owner;
    input.session_revision = 1;
    input.desired_generation = 1;
    input.desired_generation_row_revision = 1;
    input.applied_target_revision = 0;
    input.context = ReconciliationContext{id, owner, 1, 1, 1, 1, target, EffectKind::Edit,
                                          "body", 0, 0, RenderPolicy::OnChange, ClaimToken{1}, 1};
    return take(ReconciliationPlanner{}.build(input)).effect;
}

void commit(UnitOfWork& unit)
{
    check(unit.commit().outcome == CommitOutcome::Committed, "commit failed");
}

UnitOfWork begin(IStorageBackend& db, TransactionMode mode = TransactionMode::ReadWrite)
{
    return take(UnitOfWork::begin(db, mode));
}

void seed(IStorageBackend& db, Workload& run, std::ostream& out)
{
    stats = {};
    Timing timing;
    std::string previous;
    for (std::size_t offset = 0; offset < run.count; offset += 1024) {
        const auto opened = Timer::now();
        auto unit = begin(db);
        auto& tx = *unit.transaction();
        for (auto i = offset; i < (std::min)(offset + 1024, run.count); ++i) {
            const bool due = run.front ? i < ready : i >= run.count - ready;
            const bool future = !due && i % 2 == 0;
            const auto time = future ? now + 1h : now;
            const ConversationKey owner{BotId{7}, ChatId{10000000 + static_cast<std::int64_t>(i)}, Chat{}};
            const auto intent = RenderIntentRepository::make_id(owner, 1);
            std::string id;
            if (run.effect) {
                auto row = make_effect(owner, intent);
                id = row.id.value;
                row.state = due || future ? OutboxEffectState::RetryableFailure : OutboxEffectState::Failed;
                row.claim_token = ClaimToken{1};
                row.attempt_count = 1;
                row.next_eligible_at = time;
                take(tx.create_if_absent("outbox_effects", id, take(encode_outbox_effect(row))));
            } else {
                id = intent.value;
                take(RenderIntentRepository{}.append({intent, owner, 1, "screen", std::nullopt}, tx));
                const auto state = due || future ? RenderIntentLifecycleState::Pending
                                                : RenderIntentLifecycleState::Completed;
                RenderIntentClaim row{intent, state, ClaimToken{1}, {}, time, 1, std::nullopt};
                take(tx.create_if_absent("render_intent_claims", id, take(fixture_claim(row))));
            }
            check(previous < id, "fixture ID order changed");
            if (due) run.expected.push_back(id);
            if (indexed && (due || future)) add(tx, run.effect, deadline(time) + id, 1);
            previous = std::move(id);
        }
        commit(unit);
        timing.finish(opened);
    }
    check(run.expected.size() == ready, "invalid fixture");
    timing.emit(out, run, "seed");
}

void discover(IStorageBackend& db, const Workload& run, std::ostream& out)
{
    const auto space = run.effect ? "outbox_effects" : "render_intents";
    std::string cursor;
    std::vector<std::string> hits;
    stats = {};
    Timing timing;
    while (hits.size() < ready) {
        const auto opened = Timer::now();
        auto unit = begin(db, TransactionMode::ReadOnly);
        auto& tx = *unit.transaction();
        for (int page = 0; page < 16 && hits.size() < ready; ++page) {
            const auto batch = take(tx.scan_page(space, cursor, 64));
            check(!batch.resume_after && !batch.entries.empty(), "unexpected discovery stop");
            for (const auto& entry : batch.entries) {
                ++stats.examined;
                cursor = entry.key;
                if (run.effect) {
                    ++stats.domain_decodes;
                    const auto row = take(decode_outbox_effect(entry.record.value));
                    check(row.id.value == cursor, "wrong effect");
                    if (delivery_eligibility(row.state, row.next_eligible_at <= now, now < row.lease_until)
                        != DeliveryEligibility::Claim) continue;
                } else {
                    const auto row = take(RenderIntentClaimRepository{}.inspect({cursor}, now, tx));
                    check(row.has_value(), "missing claim state");
                    if (row->state != RenderIntentLifecycleState::Pending || row->next_eligible_at > now) continue;
                }
                found();
                hits.push_back(cursor);
                if (hits.size() == ready) break;
            }
        }
        commit(unit);
        timing.finish(opened);
    }
    check(hits == run.expected, "read-only candidate set mismatch");
    timing.emit(out, run, "read");
}

void claim(IStorageBackend& db, const Workload& run, std::ostream& out, bool publish)
{
    stats = {};
    Timing timing;
    std::vector<std::string> hits;
    std::string cursor;
    while (hits.size() < ready) {
        const auto opened = Timer::now();
        auto unit = begin(db);
        auto& tx = *unit.transaction();
        const auto staged = [&](const std::string& id, ClaimToken token, StorageRevision rev, ClockTime until) {
            check(token.value == 2 && rev == 2 && until == now + 30s, "claim fence mismatch");
            if (indexed) {
                remove(tx, run.effect, deadline(now) + id);
                add(tx, run.effect, deadline(until) + id, rev);
            }
            hits.push_back(id);
        };
        if (run.effect) {
            const auto page = take(OutboxRepository{}.claim_outbox_effects(ready, now, 30s, cursor, tx));
            for (const auto& row : page.effects)
                staged(row.id.value, row.claim_token, row.revision, row.lease_until);
            cursor = page.continuation.value_or("");
            stats.examined += page.examined;
        } else {
            const auto page = take(RenderIntentClaimRepository{}.claim_render_intents(ready, now, 30s, cursor, tx));
            for (const auto& row : page.claims)
                staged(row.id.value, row.claim_token, row.row_revision, row.lease_until);
            cursor = page.continuation.value_or("");
            stats.examined += page.examined;
        }
        check(hits.size() == ready || (!cursor.empty() && !indexed), "lost progress");
        if (publish) commit(unit);
        else unit.rollback();
        timing.finish(opened);
    }
    check(hits == run.expected && stats.writes == ready, "wrong claimed set");
    check(stats.first != Timer::time_point{}, "missing first claim observation");
    check(stats.examined == (run.front || indexed ? ready : run.count), "unexpected traversal");
    check(stats.domain_decodes == stats.examined * (run.effect ? 1 : 3), "decode counter drift");
    timing.emit(out, run, publish ? "commit" : "rollback");
}

void verify(IStorageBackend& db, const Workload& run, bool claimed)
{
    auto unit = begin(db, TransactionMode::ReadOnly);
    auto& tx = *unit.transaction();
    const StorageRevision rev = claimed ? 2 : 1;
    for (const auto& id : run.expected) {
        if (run.effect) {
            const auto row = take(OutboxRepository{}.load({id}, tx));
            check(row && row->revision == rev && row->claim_token.value == rev
                  && row->state == (claimed ? OutboxEffectState::ClaimedBeforeDispatch
                                            : OutboxEffectState::RetryableFailure), "reopened effect");
        } else {
            const auto row = take(RenderIntentClaimRepository{}.inspect({id}, now, tx));
            check(row && row->row_revision == rev && row->claim_token.value == rev
                  && row->state == (claimed ? RenderIntentLifecycleState::Claimed
                                            : RenderIntentLifecycleState::Pending), "reopened intent");
        }
        if (indexed) {
            auto view = dynamic_cast<Access&>(tx).index(run.effect);
            const auto before = view.table.find(deadline(now) + id, view.txn);
            const auto after = view.table.find(deadline(now + 30s) + id, view.txn);
            check((claimed ? after : before) == be64(rev) && !(claimed ? before : after),
                  "reopened index mismatch");
        }
    }
    commit(unit);
}

// Equal known-ID writes, without discovery. Each renewal changes the deadline.
void renew(IStorageBackend& db, const Workload& run, std::ostream& out)
{
    stats = {};
    Timing timing;
    for (StorageRevision rev = 2; rev < 52; ++rev) {
        const auto opened = Timer::now();
        auto unit = begin(db);
        auto& tx = *unit.transaction();
        const auto until = now + 30s + std::chrono::seconds(rev - 1);
        for (const auto& id : run.expected) {
            const auto next = run.effect
                ? take(OutboxRepository{}.renew_outbox_effect({id}, {2}, rev, now, until, tx)).revision
                : take(RenderIntentClaimRepository{}.renew_render_intent(
                    {id}, {2}, rev, now, until, tx)).row_revision;
            check(next == rev + 1, "renew revision");
            if (indexed) {
                remove(tx, run.effect, deadline(until - 1s) + id);
                add(tx, run.effect, deadline(until) + id, next);
            }
        }
        commit(unit);
        timing.finish(opened);
    }
    check(stats.writes == 500 && stats.cursor.probes == 0
          && stats.domain_decodes == (run.effect ? 500 : 1500), "renewal work changed");
    timing.emit(out, run, "renew");
    if (indexed) {
        auto unit = begin(db, TransactionMode::ReadOnly);
        auto view = dynamic_cast<Access&>(*unit.transaction()).index(run.effect);
        check(view.table.count(view.txn) == (run.count + ready) / 2, "obsolete index keys remain");
        for (const auto& id : run.expected)
            check(view.table.find(deadline(now + 80s) + id, view.txn) == be64(52), "renewed index");
        commit(unit);
    }
}

void run_one(Workload run, std::ostream& out, const std::filesystem::path& directory)
{
    MdbxStorageConfig config;
    const auto path = directory / "fixture.mdbx";
    check(!std::filesystem::exists(path), "fixture path occupied");
    config.path = path.string();
    config.geometry = MdbxGeometry{};
    config.geometry->size_upper = 8ULL << 30;
    auto db = take(MdbxStorageBackend::open(config));
    const auto reopen = [&] {
        check(bool(db->close()), "close failed");
        db.reset();
        db = take(MdbxStorageBackend::open(config));
    };
    seed(*db, run, out);
    reopen();
    discover(*db, run, out);
    claim(*db, run, out, false);
    reopen();
    verify(*db, run, false);
    claim(*db, run, out, true);
    reopen();
    verify(*db, run, true);
    renew(*db, run, out);
    check(bool(db->close()), "final close failed");
    db.reset();
    std::filesystem::remove(path);
}

// Separate from the timed workload: transitions with non-uniform deadlines.
// The authoritative row, not membership in the index, decides eligibility.
void recovery(const std::filesystem::path& directory)
{
    indexed = true;
    MdbxStorageConfig config;
    const auto path = directory / "recovery.mdbx";
    config.path = path.string();
    const auto start = now;
    const ConversationKey owner{BotId{7}, ChatId{42}, Chat{}};
    const auto intent = RenderIntentRepository::make_id(owner, 1);
    auto effect = make_effect(owner, intent);
    effect.next_eligible_at = start;
    const auto& id = effect.id;
    OutboxRepository repo;
    RenderIntentClaimRepository claims;
    auto db = take(MdbxStorageBackend::open(config));
    {
        auto unit = begin(*db);
        auto& tx = *unit.transaction();
        SessionRecord session;
        session.conversation = owner;
        session.state = FsmStateId{"state", 1};
        session.screen = ScreenIdentity{"screen", 1};
        take(tx.create_if_absent("sessions", owner.encode(), take(encode_session_record(session))));
        take(RenderIntentRepository{}.append({intent, owner, 1, "screen", std::nullopt}, tx));
        take(repo.create_or_validate(effect, tx));
        add(tx, true, deadline(now) + id.value, 1);
        add(tx, false, deadline(now) + intent.value, 0);
        commit(unit);
    }
    {
        auto unit = begin(*db);
        auto& tx = *unit.transaction();
        const auto e = take(repo.claim_outbox_effects(4, now, 30s, {}, tx)).effects.at(0);
        const auto r = take(claims.claim_render_intents(4, now, 30s, {}, tx)).claims.at(0);
        remove(tx, true, deadline(now) + id.value);
        remove(tx, false, deadline(now) + intent.value);
        add(tx, true, deadline(e.lease_until) + id.value, e.revision);
        add(tx, false, deadline(r.lease_until) + intent.value, r.row_revision);
        commit(unit);
    }
    {
        auto unit = begin(*db);
        auto& tx = *unit.transaction();
        const auto admitted = take(repo.mark_dispatch_admitted(id, {1}, 2, now, tx));
        add(tx, true, deadline(admitted.lease_until) + id.value, admitted.revision);
        commit(unit);
    }
    now += 30s;
    for (bool publish : {false, true}) {
        auto unit = begin(*db);
        auto& tx = *unit.transaction();
        const auto page = take(repo.claim_outbox_effects(4, now, 30s, {}, tx));
        check(page.effects.empty() && page.examined == 1, "blind retry");
        const auto unknown = take(repo.load(id, tx));
        check(unknown && unknown->state == OutboxEffectState::UnknownOutcome
              && unknown->revision == 4, "not quarantined");
        remove(tx, true, deadline(now) + id.value);
        const auto next = take(claims.claim_render_intents(4, now, 30s, {}, tx)).claims.at(0);
        check(next.claim_token.value == 2 && next.row_revision == 2, "lost lease fence");
        remove(tx, false, deadline(now) + intent.value);
        add(tx, false, deadline(next.lease_until) + intent.value, next.row_revision);
        if (publish) commit(unit);
        else unit.rollback();
        check(bool(db->close()), "recovery close");
        db.reset();
        db = take(MdbxStorageBackend::open(config));
    }
    {
        auto unit = begin(*db);
        auto& tx = *unit.transaction();
        check(take(repo.claim_outbox_effects(4, now, 30s, {}, tx)).examined == 0, "quarantine due");
        const auto row = take(repo.load(id, tx));
        check(row && row->state == OutboxEffectState::UnknownOutcome, "lost quarantine");
        const auto old_token = claims.complete_render_intent(intent, {1}, 2, now, tx);
        check(!old_token && old_token.error().code == ErrorCode::StorageStaleClaim, "stale token");
        unit.rollback();
    }
    {
        auto unit = begin(*db);
        const auto old_rev = claims.complete_render_intent(intent, {2}, 1, now, *unit.transaction());
        check(!old_rev && old_rev.error().code == ErrorCode::StorageStaleClaim, "stale revision");
        unit.rollback();
    }
    {
        auto unit = begin(*db);
        auto& tx = *unit.transaction();
        // A stale early entry is only a hint. It cannot grant an unexpired lease.
        add(tx, false, deadline(now) + intent.value, 1);
        add(tx, true, deadline(now) + id.value, 3);
        check(take(claims.claim_render_intents(4, now, 30s, {}, tx)).claims.empty(), "double claim");
        check(take(repo.claim_outbox_effects(4, now, 30s, {}, tx)).effects.empty(), "unknown replay");
        unit.rollback();
    }
    {
        auto unit = begin(*db);
        auto& tx = *unit.transaction();
        take(claims.complete_render_intent(intent, {2}, 2, now, tx));
        remove(tx, false, deadline(now + 30s) + intent.value);
        commit(unit);
    }
    now += 1h;
    {
        auto unit = begin(*db);
        auto& tx = *unit.transaction();
        check(take(claims.claim_render_intents(4, now, 30s, {}, tx)).examined == 0, "completed due");
        check(take(repo.claim_outbox_effects(4, now, 30s, {}, tx)).examined == 0, "unknown due");
        unit.rollback();
    }
    check(bool(db->close()), "recovery close");
    db.reset();
    std::filesystem::remove(path);
    now = start;
}

// CTest invokes the phases in distinct processes. Reconstruct the expected
// IDs independently; never read an expectation out of the index under test.
void restart(const std::filesystem::path& directory, const std::string& phase, bool effect)
{
    indexed = true;
    Workload run{effect, 1000, false, 1, {}};
    MdbxStorageConfig config;
    config.path = (directory / "restart.mdbx").string();
    config.schema = {1, {{effect ? "trial_effect" : "trial_render", 1}}};
    if (phase == "seed") {
        check(std::filesystem::create_directory(directory), "use a fresh directory");
    } else {
        check((phase == "publish" || phase == "interrupt" || phase == "verify")
              && std::filesystem::is_regular_file(config.path),
              "missing restart fixture");
        for (auto i = run.count - ready; i < run.count; ++i) {
            const ConversationKey owner{BotId{7}, ChatId{10000000 + static_cast<std::int64_t>(i)}, Chat{}};
            const auto intent = RenderIntentRepository::make_id(owner, 1);
            run.expected.push_back(effect ? make_effect(owner, intent).id.value : intent.value);
        }
    }
    auto db = take(MdbxStorageBackend::open(config));
    if (phase == "seed") {
        seed(*db, run, std::cout);
        claim(*db, run, std::cout, false);
    } else if (phase == "interrupt") {
        verify(*db, run, false);
        auto unit = begin(*db);
        auto& tx = *unit.transaction();
        const auto id = effect
            ? take(OutboxRepository{}.claim_outbox_effects(1, now, 30s, {}, tx)).effects.at(0).id.value
            : take(RenderIntentClaimRepository{}.claim_render_intents(1, now, 30s, {}, tx)).claims.at(0).id.value;
        check(id == run.expected.front(), "interrupted wrong candidate");
        remove(tx, effect, deadline(now) + id);
        std::_Exit(83); // Exit between erase and replacement without rollback.
    } else if (phase == "publish") {
        verify(*db, run, false);
        claim(*db, run, std::cout, true);
        std::_Exit(84); // Commit returned, but no normal backend shutdown.
    } else {
        verify(*db, run, true);
    }
    check(bool(db->close()), "restart close");
}

} // namespace trial

int main(int argc, char** argv)
try {
    using namespace trial;
    if (argc == 5 && std::string(argv[1]) == "--restart") {
        const std::string domain = argv[4];
        check(domain == "outbox" || domain == "render", "unknown restart domain");
        restart(argv[2], argv[3], domain == "outbox");
        return 0;
    }
    check(argc == 4, "usage: due_experiment NEW_DIRECTORY MAX_ROWS REPEATS");
    const std::filesystem::path directory(argv[1]);
    const auto maximum = std::stoull(argv[2]);
    const auto repeats = std::stoull(argv[3]);
    check(maximum >= 1000 && repeats, "no trials requested");
    check(std::filesystem::create_directory(directory), "use a fresh directory");
    recovery(directory);
    std::ofstream out(directory / "samples.csv", std::ios::binary);
    out << "domain,rows,position,repeat,method,phase,tx,total_ns,median_ns,p95_ns,max_ns,first_ns,"
           "cursor_probes,cursor_rows,cursor_bytes,point_probes,point_rows,point_bytes,examined,"
           "domain_decodes,writes,index_puts,index_drops,index_bytes,wall_ns\n";
    for (std::size_t n = 1000; n <= maximum && n <= 1000000; n *= 10) {
        for (std::size_t r = 1; r <= repeats; ++r) {
            for (const bool effect : {true, false}) {
                for (const bool front : {false, true}) {
                    if (front && n != (std::min)(maximum, 100000ULL)) continue;
                    for (int step = 0; step < 2; ++step) {
                        indexed = (r + step) % 2 == 0;
                        std::cerr << n << " repeat=" << r << " outbox=" << effect
                                  << " front=" << front << " index=" << indexed << '\n';
                        run_one({effect, n, front, r, {}}, out, directory);
                    }
                }
            }
        }
    }
    std::cerr << "verified\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
