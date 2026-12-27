#include "imtg/storage/storage.hpp"

#if defined(IMTG_TEST_MDBX)
#include "imtg/storage/mdbx_storage.hpp"
#endif

#include "test_support.hpp"
#include <imtg/sessions.hpp>

#include <atomic>
#include <chrono>
#include <exception>
#include <filesystem>
#include <functional>
#include <limits>
#include <memory>
#include <thread>
#include <utility>

namespace {

using BackendFactory = std::function<std::unique_ptr<imtg::IStorageBackend>(imtg::StorageSchema)>;

#if defined(IMTG_TEST_MDBX)

class MdbxTestBackend final : public imtg::IStorageBackend {
public:
    MdbxTestBackend(std::unique_ptr<imtg::MdbxStorageBackend> backend,
                    std::filesystem::path path)
        : m_backend(std::move(backend)), m_path(std::move(path))
    {
    }

    ~MdbxTestBackend() override
    {
        if (m_backend) static_cast<void>(m_backend->close());
        std::error_code error;
        std::filesystem::remove(m_path, error);
    }

    imtg::Result<std::unique_ptr<imtg::ITransaction>> begin_transaction(
        imtg::TransactionMode mode) override
    {
        return m_backend->begin_transaction(mode);
    }

    imtg::Result<imtg::StorageSchema> schema() const override
    {
        return m_backend->schema();
    }

    imtg::Result<void> validate_schema(const imtg::StorageSchema& expected) const override
    {
        return m_backend->validate_schema(expected);
    }

private:
    std::unique_ptr<imtg::MdbxStorageBackend> m_backend;
    std::filesystem::path m_path;
};

std::unique_ptr<imtg::IStorageBackend> make_mdbx_backend(imtg::StorageSchema schema)
{
    static std::atomic<unsigned> next_id{0};
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto path = std::filesystem::temp_directory_path()
        / (std::string("imtg_storage_fixture_") + std::to_string(stamp) + "_"
           + std::to_string(next_id.fetch_add(1)));
    imtg::MdbxStorageConfig config;
    config.path = path.string();
    config.schema = std::move(schema);
    auto opened = imtg::MdbxStorageBackend::open(std::move(config));
    CHECK(opened);
    return std::make_unique<MdbxTestBackend>(std::move(opened).value(), path);
}

#endif

struct BackendFixture {
    BackendFactory create_backend;
    bool supports_multiple_active_writers = false;
};

imtg::StorageSchema stable_schema()
{
    return imtg::StorageSchema{1, {{"meta", 1}, {"sessions", 1}}};
}

imtg::UnitOfWork begin(imtg::IStorageBackend& backend,
                       imtg::TransactionMode mode = imtg::TransactionMode::ReadWrite)
{
    auto result = imtg::UnitOfWork::begin(backend, mode);
    CHECK(result);
    return std::move(result).value();
}

imtg::StorageRevision create_record(imtg::IStorageBackend& backend,
                                    const char* key,
                                    const char* value)
{
    auto work = begin(backend);
    const auto revision = work.transaction()->create_if_absent("sessions", key, value);
    CHECK(revision);
    CHECK(work.commit().outcome == imtg::CommitOutcome::Committed);
    return revision.value();
}

void test_schema_and_revision_boundaries(const BackendFixture& fixture)
{
    auto backend = fixture.create_backend(stable_schema());
    CHECK(backend->validate_schema(stable_schema()));
    CHECK(!backend->validate_schema(imtg::StorageSchema{2, {{"meta", 1}}}));

    const auto first = imtg::next_storage_revision(0);
    CHECK(first && first.value() == 1);
    const auto last = imtg::next_storage_revision(
        std::numeric_limits<imtg::StorageRevision>::max() - 1);
    CHECK(last && last.value() == std::numeric_limits<imtg::StorageRevision>::max());
    const auto exhausted = imtg::next_storage_revision(
        std::numeric_limits<imtg::StorageRevision>::max());
    CHECK(!exhausted);
    CHECK(exhausted.error().code == imtg::ErrorCode::StorageRevisionExhausted);

    CHECK(create_record(*backend, "zero", "value") == 1);
    auto zero = begin(*backend);
    const auto rejected = zero.transaction()->write("sessions", "zero", "bad", 0);
    CHECK(!rejected && rejected.error().code == imtg::ErrorCode::StorageConflict);
    zero.rollback();

    for (const auto state : {imtg::MigrationState::Migrating,
                             imtg::MigrationState::RecoveryRequired}) {
        auto schema = stable_schema();
        schema.migration_state = state;
        auto unavailable = fixture.create_backend(schema);
        CHECK(!unavailable->validate_schema(schema));
        const auto intake = unavailable->begin_transaction(imtg::TransactionMode::ReadOnly);
        CHECK(!intake && intake.error().code == imtg::ErrorCode::StorageSchemaFailure);
    }
}

void test_read_your_writes_and_revisions(const BackendFixture& fixture)
{
    auto backend = fixture.create_backend(stable_schema());
    auto create = begin(*backend);
    const auto created = create.transaction()->create_if_absent("sessions", "one", "alpha");
    CHECK(created && created.value() == 1);
    const auto rewritten_create = create.transaction()->write("sessions", "one", "beta", 1);
    CHECK(rewritten_create && rewritten_create.value() == 1);
    const auto pending_create = create.transaction()->read("sessions", "one");
    CHECK(pending_create && pending_create.value()->value == "beta"
          && pending_create.value()->revision == 1);
    CHECK(create.commit().outcome == imtg::CommitOutcome::Committed);

    auto repeated = begin(*backend);
    const auto first_write = repeated.transaction()->write("sessions", "one", "gamma", 1);
    CHECK(first_write && first_write.value() == 2);
    const auto second_write = repeated.transaction()->write("sessions", "one", "delta", 2);
    CHECK(second_write && second_write.value() == 2);
    const auto pending = repeated.transaction()->read("sessions", "one");
    CHECK(pending && pending.value()->value == "delta" && pending.value()->revision == 2);
    CHECK(repeated.commit().outcome == imtg::CommitOutcome::Committed);

    auto follow_up = begin(*backend);
    const auto committed = follow_up.transaction()->read("sessions", "one");
    CHECK(committed && committed.value()->value == "delta"
          && committed.value()->revision == second_write.value());
    const auto next = follow_up.transaction()->write(
        "sessions", "one", "epsilon", second_write.value());
    CHECK(next && next.value() == 3);
    CHECK(follow_up.commit().outcome == imtg::CommitOutcome::Committed);

    auto verify = begin(*backend, imtg::TransactionMode::ReadOnly);
    const auto final = verify.transaction()->read("sessions", "one");
    CHECK(final && final.value()->value == "epsilon"
          && final.value()->revision == next.value());
}

void test_snapshot_and_basic_constraints(const BackendFixture& fixture)
{
    auto backend = fixture.create_backend(stable_schema());
    CHECK(create_record(*backend, "snapshot", "old") == 1);

    auto old_snapshot = begin(*backend, imtg::TransactionMode::ReadOnly);
    if (fixture.supports_multiple_active_writers) {
        auto writer = begin(*backend);
        const auto updated = writer.transaction()->write("sessions", "snapshot", "new", 1);
        CHECK(updated && updated.value() == 2);
        CHECK(writer.commit().outcome == imtg::CommitOutcome::Committed);
    } else {
        // MDBX binds a transaction to its creating thread and does not allow
        // that thread to open a writer while its snapshot is still active.
        std::exception_ptr writer_failure;
        std::thread writer_thread([&] {
            try {
                auto writer = begin(*backend);
                const auto updated = writer.transaction()->write(
                    "sessions", "snapshot", "new", 1);
                CHECK(updated && updated.value() == 2);
                CHECK(writer.commit().outcome == imtg::CommitOutcome::Committed);
            } catch (...) {
                writer_failure = std::current_exception();
            }
        });
        writer_thread.join();
        if (writer_failure) std::rethrow_exception(writer_failure);
    }

    const auto old_value = old_snapshot.transaction()->read("sessions", "snapshot");
    CHECK(old_value && old_value.value()->value == "old"
          && old_value.value()->revision == 1);
    CHECK(old_snapshot.commit().outcome == imtg::CommitOutcome::Committed);
    auto current = begin(*backend, imtg::TransactionMode::ReadOnly);
    const auto current_value = current.transaction()->read("sessions", "snapshot");
    CHECK(current_value && current_value.value()->value == "new"
          && current_value.value()->revision == 2);
    CHECK(current.commit().outcome == imtg::CommitOutcome::Committed);

    auto duplicate = begin(*backend);
    const auto duplicate_result = duplicate.transaction()->create_if_absent(
        "sessions", "snapshot", "duplicate");
    CHECK(!duplicate_result
          && duplicate_result.error().code == imtg::ErrorCode::StorageConflict);
    duplicate.rollback();

    auto read_only = begin(*backend, imtg::TransactionMode::ReadOnly);
    const auto forbidden = read_only.transaction()->write("sessions", "snapshot", "bad", 2);
    CHECK(!forbidden && forbidden.error().code == imtg::ErrorCode::StorageReadOnly);
    read_only.rollback();

    {
        auto automatic_rollback = begin(*backend);
        CHECK(automatic_rollback.transaction()->create_if_absent(
            "sessions", "rollback", "pending"));
    }
    auto rollback_verify = begin(*backend, imtg::TransactionMode::ReadOnly);
    const auto absent = rollback_verify.transaction()->read("sessions", "rollback");
    CHECK(absent && !absent.value().has_value());
}

void test_delete_recreate_aba(const BackendFixture& fixture)
{
    auto backend = fixture.create_backend(stable_schema());
    CHECK(create_record(*backend, "aba", "generation-one") == 1);
    auto deleting = begin(*backend);
    CHECK(deleting.transaction()->erase("sessions", "aba", 1));
    CHECK(deleting.commit().outcome == imtg::CommitOutcome::Committed);

    auto recreating = begin(*backend);
    const auto recreated = recreating.transaction()->create_if_absent(
        "sessions", "aba", "generation-three");
    CHECK(recreated && recreated.value() == 3);
    const auto visible_scan = recreating.transaction()->scan("sessions", {}, 10);
    CHECK(visible_scan && visible_scan.value().size() == 1
          && visible_scan.value().front().key == "aba"
          && visible_scan.value().front().record.value == "generation-three");
    CHECK(recreating.commit().outcome == imtg::CommitOutcome::Committed);

    auto stale_cas = begin(*backend);
    const auto rejected = stale_cas.transaction()->write(
        "sessions", "aba", "stale-overwrite", 1);
    CHECK(!rejected && rejected.error().code == imtg::ErrorCode::StorageConflict);
    stale_cas.rollback();

    auto verify = begin(*backend, imtg::TransactionMode::ReadOnly);
    const auto current = verify.transaction()->read("sessions", "aba");
    CHECK(current && current.value()->value == "generation-three"
          && current.value()->revision == 3);
    CHECK(verify.commit().outcome == imtg::CommitOutcome::Committed);

    if (!fixture.supports_multiple_active_writers) return;

    CHECK(create_record(*backend, "aba-active", "generation-one") == 1);
    auto stale = begin(*backend);
    const auto original = stale.transaction()->read("sessions", "aba-active");
    CHECK(original && original.value()->revision == 1);
    auto active_delete = begin(*backend);
    CHECK(active_delete.transaction()->erase("sessions", "aba-active", 1));
    CHECK(active_delete.commit().outcome == imtg::CommitOutcome::Committed);
    auto active_recreate = begin(*backend);
    const auto active_recreated = active_recreate.transaction()->create_if_absent(
        "sessions", "aba-active", "generation-three");
    CHECK(active_recreated && active_recreated.value() == 3);
    CHECK(active_recreate.commit().outcome == imtg::CommitOutcome::Committed);
    const auto stale_write = stale.transaction()->write(
        "sessions", "aba-active", "stale-overwrite", 1);
    CHECK(stale_write && stale_write.value() == 2);
    CHECK(stale.commit().outcome == imtg::CommitOutcome::RejectedConflict);
}

void test_bounded_scan_visibility(const BackendFixture& fixture)
{
    auto backend = fixture.create_backend(stable_schema());
    CHECK(create_record(*backend, "scan-a", "a") == 1);
    CHECK(create_record(*backend, "scan-b", "b") == 1);
    auto work = begin(*backend);
    const auto updated = work.transaction()->write("sessions", "scan-a", "updated", 1);
    CHECK(updated && updated.value() == 2);
    CHECK(work.transaction()->erase("sessions", "scan-b", 1));
    CHECK(work.transaction()->create_if_absent("sessions", "scan-c", "c"));
    const auto first = work.transaction()->scan("sessions", {}, 1);
    CHECK(first && first.value().size() == 1 && first.value().front().key == "scan-a");
    const auto second = work.transaction()->scan("sessions", first.value().front().key, 10);
    CHECK(second && second.value().size() == 1 && second.value().front().key == "scan-c");
    const std::string binary("scan-a\0\xff", 8);
    CHECK(work.transaction()->create_if_absent("sessions", binary, "nested"));
    const auto between = work.transaction()->scan_range_page("sessions", "scan-a", binary, 2);
    CHECK(between && !between.value().resume_after && between.value().entries.size() == 1);
    CHECK(between.value().entries.front().key == binary);
    const auto prefix = work.transaction()->scan_range_page("sessions", {}, "scan-a", 3);
    CHECK(prefix && prefix.value().entries.size() == 1);
    CHECK(prefix.value().entries.front().record.value == "updated");
    const auto hidden = work.transaction()->scan_range_page("sessions", binary, "scan-b", 3);
    CHECK(hidden && hidden.value().entries.empty() && !hidden.value().resume_after);
    const auto equal = work.transaction()->scan_range_page("sessions", binary, binary, 1);
    CHECK(equal && equal.value().entries.empty());
    const auto invalid = work.transaction()->scan_range_page("sessions", "scan-c", binary, 1);
    CHECK(!invalid && invalid.error().code == imtg::ErrorCode::InvalidArgument);
    const auto rest = work.transaction()->scan_range_page("sessions", binary, {}, 2);
    CHECK(rest && rest.value().entries.size() == 1 && rest.value().entries.front().key == "scan-c");
    work.rollback();
}

void test_create_erase_preserves_absent_generation(const BackendFixture& fixture)
{
    for (const bool tombstone : {false, true}) {
        for (const bool watch_before : {false, true}) {
            auto backend = fixture.create_backend(stable_schema());
            const imtg::StorageRevision original_revision = tombstone ? 2 : 0;
            if (tombstone) {
                CHECK(create_record(*backend, "net-no-op", "original") == 1);
                auto deleting = begin(*backend);
                CHECK(deleting.transaction()->erase("sessions", "net-no-op", 1));
                CHECK(deleting.commit().outcome == imtg::CommitOutcome::Committed);
            }
            for (unsigned commit = 0; commit != 2; ++commit) {
                auto work = begin(*backend);
                if (watch_before) {
                    CHECK(work.transaction()->watch("sessions", "net-no-op", original_revision));
                }
                for (unsigned repeat = 0; repeat != 2; ++repeat) {
                    const auto candidate = work.transaction()->create_if_absent(
                        "sessions", "net-no-op", "temporary");
                    CHECK(candidate && candidate.value() == original_revision + 1);
                    CHECK(work.transaction()->watch("sessions", "net-no-op", candidate.value()));
                    const auto rewritten = work.transaction()->write(
                        "sessions", "net-no-op", "rewritten", candidate.value());
                    CHECK(rewritten && rewritten.value() == candidate.value());
                    CHECK(work.transaction()->erase("sessions", "net-no-op", candidate.value()));
                    const auto absent = work.transaction()->read("sessions", "net-no-op");
                    CHECK(absent && !absent.value());
                    const auto page = work.transaction()->scan("sessions", {}, 1);
                    CHECK(page && page.value().empty());
                    CHECK(work.transaction()->watch("sessions", "net-no-op", original_revision));
                    CHECK(!work.transaction()->watch("sessions", "net-no-op", candidate.value()));
                }
                CHECK(work.commit().outcome == imtg::CommitOutcome::Committed);
            }
            CHECK(create_record(*backend, "net-no-op", "persistent") == original_revision + 1);
        }
    }

    auto backend = fixture.create_backend(stable_schema());
    CHECK(create_record(*backend, "originally-visible", "original") == 1);
    auto deleting = begin(*backend);
    CHECK(deleting.transaction()->erase("sessions", "originally-visible", 1));
    const auto recreated = deleting.transaction()->create_if_absent(
        "sessions", "originally-visible", "temporary");
    CHECK(recreated && recreated.value() == 2);
    CHECK(deleting.transaction()->erase("sessions", "originally-visible", 2));
    CHECK(deleting.commit().outcome == imtg::CommitOutcome::Committed);
    CHECK(create_record(*backend, "originally-visible", "persistent") == 3);
}

void test_scan_sees_tombstone_recreation(const BackendFixture& fixture)
{
    auto backend = fixture.create_backend(stable_schema());
    CHECK(create_record(*backend, "scan-recreated", "first") == 1);
    auto erase = begin(*backend);
    CHECK(erase.transaction()->erase("sessions", "scan-recreated", 1));
    CHECK(erase.commit().outcome == imtg::CommitOutcome::Committed);

    auto recreate = begin(*backend);
    const auto created = recreate.transaction()->create_if_absent(
        "sessions", "scan-recreated", "third");
    CHECK(created && created.value() == 3);
    const auto page = recreate.transaction()->scan("sessions", {}, 1);
    CHECK(page && page.value().size() == 1
          && page.value().front().key == "scan-recreated"
          && page.value().front().record.value == "third"
          && page.value().front().record.revision == 3);
    recreate.rollback();
}

void test_atomicity_and_conflicts(const BackendFixture& fixture)
{
    {
        auto backend = fixture.create_backend(stable_schema());
        auto multi = begin(*backend);
        CHECK(multi.transaction()->create_if_absent("sessions", "atomic-a", "a"));
        CHECK(multi.transaction()->create_if_absent("sessions", "atomic-b", "b"));
        CHECK(multi.commit().outcome == imtg::CommitOutcome::Committed);
        auto verify = begin(*backend, imtg::TransactionMode::ReadOnly);
        CHECK(verify.transaction()->read("sessions", "atomic-a").value().has_value());
        CHECK(verify.transaction()->read("sessions", "atomic-b").value().has_value());
    }

    if (!fixture.supports_multiple_active_writers) return;

    {
        auto backend = fixture.create_backend(stable_schema());
        CHECK(create_record(*backend, "conflict", "base") == 1);
        auto first = begin(*backend);
        auto second = begin(*backend);
        CHECK(first.transaction()->write("sessions", "conflict", "first", 1));
        CHECK(second.transaction()->write("sessions", "conflict", "second", 1));
        CHECK(first.commit().outcome == imtg::CommitOutcome::Committed);
        CHECK(second.commit().outcome == imtg::CommitOutcome::RejectedConflict);
    }

    {
        auto backend = fixture.create_backend(stable_schema());
        auto multi = begin(*backend);
        CHECK(multi.transaction()->create_if_absent("sessions", "conflict-a", "a"));
        CHECK(multi.transaction()->create_if_absent("sessions", "conflict-b", "b"));
        auto competing = begin(*backend);
        CHECK(competing.transaction()->create_if_absent("sessions", "conflict-b", "other"));
        CHECK(competing.commit().outcome == imtg::CommitOutcome::Committed);
        CHECK(multi.commit().outcome == imtg::CommitOutcome::RejectedConflict);
        auto verify = begin(*backend, imtg::TransactionMode::ReadOnly);
        const auto absent = verify.transaction()->read("sessions", "conflict-a");
        CHECK(absent && !absent.value().has_value());
    }
}

void test_thread_ownership(const BackendFixture& fixture)
{
    auto backend = fixture.create_backend(stable_schema());
    auto owner = begin(*backend);
    std::atomic<bool> rejected{false};
    std::thread other([&owner, &rejected] {
        const auto result = owner.transaction()->read("sessions", "one");
        rejected = !result && result.error().code == imtg::ErrorCode::StoragePermissionDenied;
    });
    other.join();
    CHECK(rejected.load());
}

struct TrackingState {
    int rollback_calls = 0;
    int destruction_calls = 0;
};

class TrackingTransaction final : public imtg::ITransaction {
public:
    TrackingTransaction(TrackingState& tracking, imtg::TransactionState state)
        : m_tracking(tracking), m_state(state)
    {
    }

    ~TrackingTransaction() override { ++m_tracking.destruction_calls; }

    imtg::TransactionMode mode() const noexcept override
    {
        return imtg::TransactionMode::ReadWrite;
    }
    imtg::TransactionState state() const noexcept override { return m_state; }
    imtg::Result<std::optional<imtg::StorageRecord>> read(
        std::string_view, std::string_view) override
    {
        return imtg::Error{imtg::ErrorCode::InvalidState, "tracking transaction"};
    }
    imtg::Result<imtg::StorageRevision> create_if_absent(
        std::string_view, std::string_view, std::string_view) override
    {
        return imtg::Error{imtg::ErrorCode::InvalidState, "tracking transaction"};
    }
    imtg::Result<imtg::StorageRevision> write(
        std::string_view, std::string_view, std::string_view,
        imtg::StorageRevision) override
    {
        return imtg::Error{imtg::ErrorCode::InvalidState, "tracking transaction"};
    }
    imtg::Result<void> erase(
        std::string_view, std::string_view, imtg::StorageRevision) override
    {
        return imtg::Error{imtg::ErrorCode::InvalidState, "tracking transaction"};
    }
    imtg::CommitResult commit() override
    {
        return imtg::CommitResult{imtg::CommitOutcome::Failed,
                                  imtg::Error{imtg::ErrorCode::InvalidState,
                                              "tracking transaction"}};
    }
    void rollback() noexcept override
    {
        ++m_tracking.rollback_calls;
        m_state = imtg::TransactionState::RolledBack;
    }

private:
    TrackingState& m_tracking;
    imtg::TransactionState m_state;
};

imtg::UnitOfWork tracked_work(TrackingState& tracking, imtg::TransactionState state)
{
    return imtg::UnitOfWork(std::make_unique<TrackingTransaction>(tracking, state));
}

void test_unsupported_range()
{
    TrackingState state;
    auto unit = tracked_work(state, imtg::TransactionState::Active);
    const auto unsupported = unit.transaction()->scan_range_page("sessions", {}, "z", 1);
    CHECK(!unsupported && unsupported.error().code == imtg::ErrorCode::StorageUnavailable);
}

void test_unit_of_work_move_assignment()
{
    {
        TrackingState replaced;
        TrackingState incoming;
        {
            auto left = tracked_work(replaced, imtg::TransactionState::Active);
            auto right = tracked_work(incoming, imtg::TransactionState::Active);
            left = std::move(right);
            CHECK(replaced.rollback_calls == 1 && replaced.destruction_calls == 1);
            CHECK(!right.valid() && left.valid());
        }
        CHECK(incoming.rollback_calls == 1 && incoming.destruction_calls == 1);
    }
    {
        TrackingState committed;
        TrackingState incoming;
        {
            auto left = tracked_work(committed, imtg::TransactionState::Committed);
            auto right = tracked_work(incoming, imtg::TransactionState::Unknown);
            left = std::move(right);
            CHECK(committed.rollback_calls == 0 && committed.destruction_calls == 1);
        }
        CHECK(incoming.rollback_calls == 0 && incoming.destruction_calls == 1);
    }
    {
        TrackingState unknown;
        TrackingState incoming;
        {
            auto left = tracked_work(unknown, imtg::TransactionState::Unknown);
            auto right = tracked_work(incoming, imtg::TransactionState::Committed);
            left = std::move(right);
            CHECK(unknown.rollback_calls == 0 && unknown.destruction_calls == 1);
        }
        CHECK(incoming.rollback_calls == 0 && incoming.destruction_calls == 1);
    }
    {
        TrackingState self;
        {
            auto work = tracked_work(self, imtg::TransactionState::Active);
            work = std::move(work);
            CHECK(work.valid() && self.rollback_calls == 0 && self.destruction_calls == 0);
        }
        CHECK(self.rollback_calls == 1 && self.destruction_calls == 1);
    }
    {
        TrackingState committed;
        TrackingState unknown;
        auto committed_work = tracked_work(committed, imtg::TransactionState::Committed);
        auto unknown_work = tracked_work(unknown, imtg::TransactionState::Unknown);
        committed_work.rollback();
        unknown_work.rollback();
        CHECK(committed.rollback_calls == 0 && unknown.rollback_calls == 0);
    }
}

void test_session_invariants(const BackendFixture& fixture)
{
    auto backend = fixture.create_backend(imtg::StorageSchema{1,
        {{"sessions", 1}, {"processed_updates", 1}, {"render_intents", 1}}});
    imtg::SessionRepository sessions;
    imtg::ProcessedUpdateRepository processed;
    imtg::RenderIntentRepository intents;
    imtg::AtomicUpdateProcessor processor(*backend, sessions, processed, intents);
    imtg::Fsm fsm;
    CHECK(fsm.add_transition({"idle", 1}, {"refresh", 1}, {"idle", 1}));
    for (int mode = 0; mode != 8; ++mode) {
        const imtg::ConversationKey key{imtg::BotId{731}, imtg::ChatId{mode}, imtg::Chat{}};
        const imtg::UpdateIdentity update{key.bot_id, static_cast<std::uint64_t>(mode)};
        const imtg::SessionRecord initial{key, 1, {"idle", 1}, {"idle", 1}};
        imtg::UpdateProcessOptions options;
        switch (mode) {
        case 0: options.pending_input_patch.mode = imtg::MetadataPatchMode::Set; break;
        case 1: options.deadline_patch.mode = imtg::MetadataPatchMode::Set; break;
        case 2: options.screen_patch.mode = imtg::MetadataPatchMode::Set; break;
        case 3: options.pending_input_patch.value = imtg::PendingInput{"bad", 1}; break;
        case 4: options.deadline_patch = {imtg::MetadataPatchMode::Clear, imtg::ClockTime{}}; break;
        case 5: options.screen_patch = imtg::MetadataPatch<imtg::ScreenIdentity>::clear(); break;
        case 6: options.pending_input_patch.mode = static_cast<imtg::MetadataPatchMode>(99); break;
        case 7: options.screen_patch.value = imtg::ScreenIdentity{"bad", 1}; break;
        }
        const imtg::FsmEvent event{{"refresh", 1}, imtg::FsmEventKind::Normal, {}};
        const auto failed = processor.process(update, key, fsm, event, {}, initial, options);
        CHECK(failed.outcome == imtg::UpdateProcessOutcome::Failed);
        CHECK(failed.error && failed.error->code == imtg::ErrorCode::InvalidArgument);
        {
            auto read = begin(*backend, imtg::TransactionMode::ReadOnly);
            const auto marker = read.transaction()->read("processed_updates", update.encode());
            const auto session = sessions.load(key, *read.transaction());
            const auto intent = read.transaction()->scan("render_intents", {}, 10);
            CHECK(marker && !marker.value());
            CHECK(session && !session.value());
            CHECK(intent && intent.value().size() == static_cast<std::size_t>(mode));
        }
        const auto retry = processor.process(update, key, fsm, event, {}, initial);
        CHECK(retry.outcome == imtg::UpdateProcessOutcome::Committed);
        CHECK(retry.session && retry.session->revision == 1 && retry.render_intent);
        {
            auto read = begin(*backend, imtg::TransactionMode::ReadOnly);
            const auto intent = intents.load(*retry.render_intent, *read.transaction());
            CHECK(intent && intent.value() && intent.value()->session_revision == 1);
        }
        CHECK(processor.process(update, key, fsm, event, {}).outcome
              == imtg::UpdateProcessOutcome::Duplicate);
    }
    const imtg::ConversationKey key{imtg::BotId{732}, imtg::ChatId{1}, imtg::Chat{}};
    const imtg::RenderIntent invalid{imtg::RenderIntentRepository::make_id(key, 0), key, 0, {}, {}};
    {
        auto work = begin(*backend);
        const auto rejected = intents.append(invalid, *work.transaction());
        CHECK(!rejected && rejected.error().code == imtg::ErrorCode::InvalidArgument);
        auto encoded = key.encode();
        encoded.append(14, '\0'); // separator, zero revision, empty metadata, no origin
        CHECK(work.transaction()->create_if_absent("render_intents", invalid.id.value, encoded));
        CHECK(work.commit().outcome == imtg::CommitOutcome::Committed);
    }
    {
        auto read = begin(*backend);
        const auto rejected = intents.load(invalid.id, *read.transaction());
        CHECK(!rejected && rejected.error().code == imtg::ErrorCode::StorageSerializationFailure);
        imtg::RenderIntentClaimRepository claims;
        CHECK(!claims.inspect(invalid.id, {}, *read.transaction()));
        CHECK(!claims.admit_legacy_intents(*read.transaction()));
    }
}

void run_conformance(const BackendFixture& fixture)
{
    test_session_invariants(fixture);
    test_schema_and_revision_boundaries(fixture);
    test_read_your_writes_and_revisions(fixture);
    test_snapshot_and_basic_constraints(fixture);
    test_delete_recreate_aba(fixture);
    test_create_erase_preserves_absent_generation(fixture);
    test_bounded_scan_visibility(fixture);
    test_scan_sees_tombstone_recreation(fixture);
    test_atomicity_and_conflicts(fixture);
    test_thread_ownership(fixture);
}

void run_in_memory_failure_tests()
{
    {
        imtg::InMemoryStorageBackend backend(stable_schema());
        CHECK(create_record(backend, "no-op-failed", "original") == 1);
        imtg::InMemoryFailureInjection injection;
        injection.fail_before_publish = true;
        backend.set_failure_injection(injection);

        auto no_op = begin(backend, imtg::TransactionMode::ReadOnly);
        const auto original = no_op.transaction()->read("sessions", "no-op-failed");
        CHECK(original && original.value()->value == "original"
              && original.value()->revision == 1);
        CHECK(no_op.commit().outcome == imtg::CommitOutcome::Committed);
        CHECK(no_op.transaction()->state() == imtg::TransactionState::Committed);
        CHECK(backend.record_count() == 1);

        auto failed = begin(backend);
        CHECK(failed.transaction()->write("sessions", "no-op-failed", "changed", 1));
        CHECK(failed.commit().outcome == imtg::CommitOutcome::Failed);
        auto verify = begin(backend, imtg::TransactionMode::ReadOnly);
        const auto unchanged = verify.transaction()->read("sessions", "no-op-failed");
        CHECK(unchanged && unchanged.value()->value == "original"
              && unchanged.value()->revision == 1);
    }
    {
        imtg::InMemoryStorageBackend backend(stable_schema());
        CHECK(create_record(backend, "no-op-unknown-before", "original") == 1);
        imtg::InMemoryFailureInjection injection;
        injection.unknown_before_publish = true;
        backend.set_failure_injection(injection);

        auto no_op = begin(backend);
        CHECK(no_op.commit().outcome == imtg::CommitOutcome::Committed);
        auto unknown = begin(backend);
        CHECK(unknown.transaction()->write(
            "sessions", "no-op-unknown-before", "changed", 1));
        CHECK(unknown.commit().outcome == imtg::CommitOutcome::Unknown);
        auto verify = begin(backend, imtg::TransactionMode::ReadOnly);
        const auto unchanged = verify.transaction()->read(
            "sessions", "no-op-unknown-before");
        CHECK(unchanged && unchanged.value()->value == "original"
              && unchanged.value()->revision == 1);
    }
    {
        imtg::InMemoryStorageBackend backend(stable_schema());
        CHECK(create_record(backend, "no-op-unknown-after", "original") == 1);
        imtg::InMemoryFailureInjection injection;
        injection.unknown_after_publish = true;
        backend.set_failure_injection(injection);

        auto no_op = begin(backend);
        CHECK(no_op.commit().outcome == imtg::CommitOutcome::Committed);
        auto unknown = begin(backend);
        CHECK(unknown.transaction()->write(
            "sessions", "no-op-unknown-after", "changed", 1));
        CHECK(unknown.commit().outcome == imtg::CommitOutcome::Unknown);
        auto verify = begin(backend, imtg::TransactionMode::ReadOnly);
        const auto published = verify.transaction()->read(
            "sessions", "no-op-unknown-after");
        CHECK(published && published.value()->value == "changed"
              && published.value()->revision == 2);
    }
    imtg::InMemoryStorageBackend backend(stable_schema());
    {
        imtg::InMemoryFailureInjection injection;
        injection.unknown_before_publish = true;
        backend.set_failure_injection(injection);
        auto unknown = begin(backend);
        CHECK(unknown.transaction()->create_if_absent("sessions", "unknown-before", "x"));
        CHECK(unknown.commit().outcome == imtg::CommitOutcome::Unknown);
        CHECK(unknown.transaction()->state() == imtg::TransactionState::Unknown);
        CHECK(unknown.commit().outcome == imtg::CommitOutcome::Unknown);
        unknown.rollback();
        CHECK(unknown.transaction()->state() == imtg::TransactionState::Unknown);
        auto verify = begin(backend, imtg::TransactionMode::ReadOnly);
        const auto absent = verify.transaction()->read("sessions", "unknown-before");
        CHECK(absent && !absent.value().has_value());
    }
    {
        imtg::InMemoryFailureInjection injection;
        injection.unknown_after_publish = true;
        backend.set_failure_injection(injection);
        auto unknown = begin(backend);
        CHECK(unknown.transaction()->create_if_absent("sessions", "unknown-after", "x"));
        CHECK(unknown.commit().outcome == imtg::CommitOutcome::Unknown);
        unknown.rollback();
        CHECK(unknown.transaction()->state() == imtg::TransactionState::Unknown);
        auto verify = begin(backend, imtg::TransactionMode::ReadOnly);
        const auto present = verify.transaction()->read("sessions", "unknown-after");
        CHECK(present && present.value().has_value());
    }
    {
        imtg::InMemoryFailureInjection injection;
        injection.fail_write_set_preparation = true;
        backend.set_failure_injection(injection);
        auto failed = begin(backend);
        const auto result = failed.transaction()->create_if_absent(
            "sessions", "prepare-failure", "x");
        CHECK(!result && result.error().code == imtg::ErrorCode::StorageUnavailable);
    }
    {
        imtg::InMemoryFailureInjection injection;
        injection.fail_before_publish = true;
        backend.set_failure_injection(injection);
        auto failed = begin(backend);
        CHECK(failed.transaction()->create_if_absent("sessions", "commit-failure", "x"));
        CHECK(failed.commit().outcome == imtg::CommitOutcome::Failed);
        CHECK(failed.transaction()->state() == imtg::TransactionState::RolledBack);
        auto verify = begin(backend, imtg::TransactionMode::ReadOnly);
        const auto absent = verify.transaction()->read("sessions", "commit-failure");
        CHECK(absent && !absent.value().has_value());
    }
}

} // namespace

int main()
{
    const BackendFixture in_memory{
        [](imtg::StorageSchema schema) {
            return std::make_unique<imtg::InMemoryStorageBackend>(std::move(schema));
        },
        true,
    };
    run_conformance(in_memory);

#if defined(IMTG_TEST_MDBX)
    const BackendFixture mdbx{
        [](imtg::StorageSchema schema) {
            return make_mdbx_backend(std::move(schema));
        },
        false,
    };
    run_conformance(mdbx);
#endif

    run_in_memory_failure_tests();
    test_unsupported_range();
    test_unit_of_work_move_assignment();
    return 0;
}
