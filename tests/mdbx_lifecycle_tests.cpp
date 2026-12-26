#include <imtg/storage/mdbx_storage.hpp>
#include "test_support.hpp"
#include "mdbx_repository_workload.hpp"
#ifdef IMTG_TEST_MODERATION
#include "guardian_fixture.hpp"
#endif

#include <mdbx_containers/KeyValueTable.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using Backend = imtg::MdbxStorageBackend;
using Config = imtg::MdbxStorageConfig;
using Table = mdbxc::KeyValueTable<std::string, std::string>;
using Mode = imtg::TransactionMode;
using Clock = std::chrono::steady_clock;

struct Counts {
    unsigned connections = 0;
    unsigned bootstraps = 0;
    unsigned creations = 0;
    unsigned attachments = 0;
    unsigned validations = 0;
    std::atomic<unsigned> transactions{0};

    bool prepared_once() const
    {
        return connections == 1 && bootstraps == 1 && creations == 6
            && attachments == 6 && validations == 1;
    }
};

Counts counts;
unsigned interrupt_at_creation = 0;
bool fail_final_flush = false;
bool busy_disconnect = false;
std::string participant;
std::string location;

void wait_for_marker(const std::string& peer)
{
    const auto stop = Clock::now() + std::chrono::seconds(30);
    while (!std::filesystem::exists(peer)) {
        CHECK(Clock::now() < stop);
        std::this_thread::yield();
    }
}

void rendezvous()
{
    std::ofstream(location + participant).put('1');
    wait_for_marker(location + (participant == ".a" ? ".b" : ".a"));
}

constexpr std::uint64_t mib = 1024 * 1024;

imtg::MdbxGeometry creation_profile()
{
    imtg::MdbxGeometry profile;
    profile.size_upper = 64 * mib;
    profile.growth_step = 4 * mib;
    return profile;
}

void check_geometry(const imtg::MdbxGeometry& actual, const imtg::MdbxGeometry& expected)
{
    CHECK(actual.size_lower == expected.size_lower && actual.size_now == expected.size_now);
    CHECK(actual.size_upper == expected.size_upper && actual.page_size == expected.page_size);
    CHECK(actual.growth_step == expected.growth_step && actual.shrink_threshold == expected.shrink_threshold);
}

} // namespace

namespace imtg {

void mdbx_test_checkpoint(const char* step)
{
    const std::string_view event(step);
    if (event == "connected") ++counts.connections;
    else if (event == "disconnect" && busy_disconnect) {
        throw mdbxc::MdbxException("busy test handle", MDBX_BUSY);
    }
    else if (event == "empty" && !participant.empty()) rendezvous();
    else if (event == "bootstrap") ++counts.bootstraps;
    else if (event == "created") {
        ++counts.creations;
        if (counts.creations == interrupt_at_creation) throw std::bad_alloc();
    } else if (event == "attached") ++counts.attachments;
    else if (event == "validated") ++counts.validations;
    else if (event == "transaction") ++counts.transactions;
}

} // namespace imtg

namespace mdbxc::detail {

void before_binding_publication_for_test() noexcept {}
void before_binding_wait_for_test() noexcept {}
int after_environment_close_for_test() noexcept { return fail_final_flush ? MDBX_EIO : MDBX_SUCCESS; }

} // namespace mdbxc::detail

namespace {

imtg::UnitOfWork begin(Backend& backend, Mode mode)
{
    auto unit = imtg::UnitOfWork::begin(backend, mode);
    CHECK(unit);
    return std::move(unit).value();
}

void run_child(const std::string& command)
{
    Config config;
    config.path = location;
    if (command == ".a" || command == ".b") {
        participant = command;
        config.geometry = creation_profile();
    }
    if (command == "read-only") config.read_only = true;
    auto opened = Backend::open(config);
    if (!opened) std::cerr << command << ": " << opened.error().message << '\n';
    CHECK(opened);
    auto& backend = *opened.value();
    check_geometry(backend.opening_geometry(), creation_profile());
    if (!participant.empty()) {
        CHECK(counts.connections == 1 && counts.attachments == 6);
        CHECK(counts.bootstraps <= 1 && counts.creations == 6 * counts.bootstraps);
        CHECK(counts.validations == 1);
        std::ofstream(location + participant + ".result").put(counts.bootstraps ? '1' : '0');
        auto unit = begin(backend, Mode::ReadWrite);
        CHECK(unit.transaction()->create_if_absent("sessions", command, "present"));
        CHECK(unit.commit().outcome == imtg::CommitOutcome::Committed);
    } else if (command == "before" || command == "after") {
        auto unit = begin(backend, Mode::ReadWrite);
        CHECK(unit.transaction()->create_if_absent("sessions", command, "session"));
        CHECK(unit.transaction()->create_if_absent("outbox", command, "effect"));
        if (command == "before") std::_Exit(83);
        CHECK(unit.commit().outcome == imtg::CommitOutcome::Committed);
        std::_Exit(84);
    } else {
        CHECK((command == "verify" || config.read_only) && !counts.bootstraps);
        auto unit = begin(backend, Mode::ReadOnly);
        for (const auto* key : {".a", ".b"}) {
            CHECK(unit.transaction()->read("sessions", key).value().value().value == "present");
        }
        for (const auto* name : {"sessions", "outbox"}) {
            CHECK(!unit.transaction()->read(name, "before").value());
            CHECK(unit.transaction()->read(name, "after").value().has_value() == !config.read_only);
        }
    }
    if (command == ".a") {
        std::ofstream(location + ".ready").put('1');
        wait_for_marker(location + ".checked");
    }
    CHECK(backend.close());
    if (command == ".b") {
        // A remains connected, with no writer active. A different profile
        // must be refused before a second writable connection is created.
        wait_for_marker(location + ".ready");
        const auto size = std::filesystem::file_size(location);
        config.geometry->size_upper /= 2;
        const auto mismatch = Backend::open(config);
        CHECK(!mismatch && mismatch.error().code == imtg::ErrorCode::StorageSchemaFailure);
        CHECK(counts.connections == 1 && std::filesystem::file_size(location) == size);
        std::ofstream(location + ".checked").put('1');
    }
}

void exercise(Backend& backend, unsigned earlier)
{
    auto first = begin(backend, Mode::ReadWrite);
    CHECK(first.transaction()->create_if_absent("sessions", "counter", "0"));
    CHECK(first.transaction()->create_if_absent("outbox", "effect", "0"));
    CHECK(first.commit().outcome == imtg::CommitOutcome::Committed);
    for (unsigned i = 0; i < 10000; ++i) {
        auto read = begin(backend, Mode::ReadOnly);
        const auto row = read.transaction()->read("sessions", "counter");
        CHECK(row && row.value() && row.value()->value == "0");
    }
    CHECK(counts.prepared_once() && counts.transactions == earlier + 10001);

    // All four readers hold the same old snapshot while a writer commits.
    std::array<std::future<void>, 4> readers;
    std::atomic<unsigned> ready{0};
    std::promise<void> published;
    auto done = published.get_future().share();
    for (auto& reader : readers) {
        reader = std::async(std::launch::async, [&backend, &ready, done] {
            auto unit = begin(backend, Mode::ReadOnly);
            ++ready;
            CHECK(done.wait_for(std::chrono::seconds(15)) == std::future_status::ready);
            CHECK(unit.transaction()->read("sessions", "counter").value().value().value == "0");
            // First DBI access in each old snapshot is a continuation, even
            // though the writer has already published the new outbox value.
            const auto page = unit.transaction()->scan("outbox", "e", 1);
            CHECK(page && page.value().size() == 1 && page.value().front().key == "effect");
            CHECK(page.value().front().record.value == "0");
            CHECK(unit.transaction()->scan("outbox", {}, 1).value().at(0).record.value == "0");
        });
    }
    const auto stop = Clock::now() + std::chrono::seconds(10);
    while (ready != readers.size()) {
        CHECK(Clock::now() < stop);
        std::this_thread::yield();
    }
    auto write = begin(backend, Mode::ReadWrite);
    CHECK(write.transaction()->write("sessions", "counter", "1", 1));
    CHECK(write.transaction()->write("outbox", "effect", "1", 1));
    CHECK(write.commit().outcome == imtg::CommitOutcome::Committed);
    published.set_value();
    for (auto& reader : readers) reader.get();
    auto fresh = begin(backend, Mode::ReadOnly);
    CHECK(fresh.transaction()->read("sessions", "counter").value().value().value == "1");
    CHECK(fresh.transaction()->read("outbox", "effect").value().value().value == "1");
    CHECK(counts.prepared_once() && counts.transactions == earlier + 10007);
}

void lifecycle()
{
    Config config;
    config.path = location;
    auto opened = Backend::open(config);
    CHECK(opened && counts.prepared_once());
    mdbx_repository_workload(opened.value(), [](Backend& db, Mode mode = Mode::ReadWrite) {
        return begin(db, mode);
    }, [] {});
    CHECK(counts.prepared_once() && counts.transactions == 12);
    const auto earlier = counts.transactions.load();
    exercise(*opened.value(), earlier);
#ifdef IMTG_TEST_MODERATION
    const auto before_guardian = counts.transactions.load();
    {
        guardian_test::Fixture fixture(*opened.value());
        const auto id = fixture.begin();
        fixture.solve();
        fixture.confirm(fixture.admit(id));
        fixture.confirm(fixture.admit("#" + id));
        CHECK(!guardian_test::get(fixture.repo.active(guardian_test::user)));
    }
    CHECK(counts.prepared_once() && counts.transactions > before_guardian);
    std::cout << "guardian transactions=" << counts.transactions - before_guardian << '\n';
#endif
    std::cout << "connections=" << counts.connections << " bootstraps=" << counts.bootstraps
              << " creations=" << counts.creations << " attachments=" << counts.attachments
              << " validations=" << counts.validations << " transactions=" << counts.transactions << '\n';
    CHECK(opened.value()->close());

    const auto prior = counts.attachments;
    auto reopened = Backend::open(config);
    CHECK(reopened && !counts.prepared_once()); // Deliberate extra open detected.
    CHECK(counts.connections == 2 && counts.bootstraps == 1 && counts.attachments == prior + 6);
    auto uncertain = begin(*reopened.value(), Mode::ReadWrite);
    CHECK(uncertain.transaction()->create_if_absent("sessions", "subject", "session"));
    CHECK(uncertain.transaction()->create_if_absent("outbox", "action", "effect"));
    mdbxc::detail::fail_next_transaction_commit_for_test(MDBX_MAP_FULL);
    CHECK(uncertain.commit().outcome == imtg::CommitOutcome::Unknown);
    auto verify = begin(*reopened.value(), Mode::ReadOnly);
    CHECK(!verify.transaction()->read("sessions", "subject").value());
    CHECK(!verify.transaction()->read("outbox", "action").value());
    verify.rollback();
    CHECK(reopened.value()->close());

    ++config.schema.profile_version;
    const auto mismatch = Backend::open(config);
    CHECK(!mismatch && mismatch.error().code == imtg::ErrorCode::StorageSchemaFailure);
    CHECK(counts.bootstraps == 1);
    std::filesystem::remove(location);
}

void geometry()
{
    Config config;
    config.path = location + "-geometry";
    auto bounded_profile = creation_profile();
    bounded_profile.page_size = 32768;
    config.geometry = bounded_profile;
    auto opened = Backend::open(config);
    CHECK(opened);
    const auto initial = opened.value()->opening_geometry();
    check_geometry(initial, bounded_profile);
    auto work = begin(*opened.value(), Mode::ReadWrite);
    CHECK(work.transaction()->create_if_absent("sessions", "large", std::string(6 * mib, 'v')));
    CHECK(work.commit().outcome == imtg::CommitOutcome::Committed);
    CHECK(opened.value()->close());

    // Measure the grown store before any writable reopen can affect it.
    const auto bytes = std::filesystem::file_size(config.path);
    config.read_only = true;
    auto read = Backend::open(config);
    CHECK(read);
    auto expected = initial;
    expected.size_now = read.value()->opening_geometry().size_now;
    CHECK(expected.size_now > initial.size_now);
    check_geometry(read.value()->opening_geometry(), expected);
    CHECK(read.value()->close());
    config.read_only = false;
    const auto connections = counts.connections;
    config.geometry->size_upper = 32 * mib;
    const auto mismatch = Backend::open(config);
    CHECK(!mismatch && mismatch.error().code == imtg::ErrorCode::StorageSchemaFailure);
    CHECK(counts.connections == connections && std::filesystem::file_size(config.path) == bytes);
    config.geometry.reset();
    auto grown = Backend::open(config);
    CHECK(grown);
    check_geometry(grown.value()->opening_geometry(), expected);
    CHECK(grown.value()->close());
    config.geometry = bounded_profile;
    auto attached = Backend::open(config);
    CHECK(attached);
    check_geometry(attached.value()->opening_geometry(), expected);
    auto verify = begin(*attached.value(), Mode::ReadOnly);
    CHECK(verify.transaction()->read("sessions", "large").value().value().value == std::string(6 * mib, 'v'));
    verify.rollback();
    CHECK(attached.value()->close());
    CHECK(std::filesystem::file_size(config.path) == bytes);
    std::filesystem::remove(config.path);

    config.geometry->size_now = 128 * mib;
    CHECK(!Backend::open(config));
    config.geometry = bounded_profile;
    config.geometry->page_size = 10000;
    CHECK(!Backend::open(config));
    CHECK(!std::filesystem::exists(config.path));
    config.geometry.reset();
    std::ofstream(config.path).put('x');
    CHECK(!Backend::open(config));
    CHECK(std::filesystem::file_size(config.path) == 1);
    std::filesystem::remove(config.path);
}

void terminal_close()
{
    Config config;
    config.path = location + "-terminal";
    auto opened = Backend::open(config);
    CHECK(opened);
    auto& backend = *opened.value();
    fail_final_flush = true;
    const auto closed = backend.close();
    fail_final_flush = false;
    CHECK(!closed && !backend.is_open());
    CHECK(!backend.begin_transaction(Mode::ReadOnly));
    const auto again = backend.close();
    CHECK(!again && again.error().code == closed.error().code);
    auto reopened = Backend::open(config);
    CHECK(reopened);
    busy_disconnect = true;
    CHECK(!reopened.value()->close() && !reopened.value()->is_open());
    CHECK(!reopened.value()->begin_transaction(Mode::ReadWrite));
    busy_disconnect = false;
    CHECK(reopened.value()->close() && reopened.value()->close());
    std::filesystem::remove(config.path);
}

void stale_binding()
{
    mdbxc::Config config;
    config.pathname = location + "-generation";
    config.no_subdir = true;
    config.page_size = 16384;
    auto connection = mdbxc::Connection::create(config);
    {
        auto setup = connection->transaction(mdbxc::TransactionMode::WRITABLE);
        Table::create_only(connection, "rows", setup, {{"key", "value"}});
        setup.commit();
    }
    {
        auto stale = [connection] {
            auto reader = connection->transaction(mdbxc::TransactionMode::READ_ONLY);
            auto rows = Table::open_existing(connection, "rows", reader);
            reader.commit();
            return rows;
        }();
        connection->disconnect();
        connection->connect();
        auto reader = connection->transaction(mdbxc::TransactionMode::READ_ONLY);
        auto fresh = Table::open_existing(connection, "rows", reader);
        bool rejected = false;
        try {
            (void)stale.at("key", reader);
        } catch (const std::invalid_argument&) {
            rejected = true;
        }
        CHECK(rejected && fresh.at("key", reader) == "value");
    }
    connection->disconnect();
    std::filesystem::remove(config.pathname);
}

// An independent native fixture deliberately damages a committed catalog.
// Neither a writable nor a read-only reopen may repair it.
void incompatible_profile()
{
    for (const std::string defect : {"missing", "flags", "schema"}) {
        Config config;
        config.path = location + "-" + defect;
        auto initial = Backend::open(config);
        CHECK(initial && initial.value()->close());
        mdbxc::Config native;
        native.pathname = config.path;
        native.page_size = 16384;
        auto connection = mdbxc::Connection::create(native);
        {
            auto writer = connection->transaction(mdbxc::TransactionMode::WRITABLE);
            MDBX_dbi dbi{};
            if (defect == "schema") {
                CHECK(mdbx_dbi_open(writer.handle(), "meta", MDBX_DB_DEFAULTS, &dbi) == MDBX_SUCCESS);
                std::string key = std::string("\x01\0", 2) + "imtg/schema/v1";
                std::string value = "IMS1";
                MDBX_val id{key.data(), key.size()}, bytes{value.data(), value.size()};
                CHECK(mdbx_put(writer.handle(), dbi, &id, &bytes, MDBX_UPSERT) == MDBX_SUCCESS);
            } else {
                CHECK(mdbx_dbi_open(writer.handle(), "sessions", MDBX_DB_DEFAULTS, &dbi) == MDBX_SUCCESS);
                CHECK(mdbx_drop(writer.handle(), dbi, true) == MDBX_SUCCESS);
                if (defect == "flags") {
                    CHECK(mdbx_dbi_open(writer.handle(), "sessions", MDBX_CREATE | MDBX_DUPSORT, &dbi)
                          == MDBX_SUCCESS);
                }
            }
            writer.commit();
        }
        connection->disconnect();
        const auto previous = counts.creations;
        for (bool read_only : {false, true}) {
            config.read_only = read_only;
            auto rejected = Backend::open(config);
            CHECK(!rejected && rejected.error().code == imtg::ErrorCode::StorageSchemaFailure);
        }
        CHECK(counts.creations == previous);
        connection->connect();
        {
            auto reader = connection->transaction(mdbxc::TransactionMode::READ_ONLY);
            if (defect == "schema") {
                auto meta = Table::open_existing(connection, "meta", reader);
                CHECK(meta.at(std::string("\x01\0", 2) + "imtg/schema/v1", reader) == "IMS1");
            } else {
                CHECK(connection->inspect_table("sessions", reader).status ==
                      (defect == "missing" ? mdbxc::TableStatus::Missing : mdbxc::TableStatus::Incompatible));
            }
        }
        connection->disconnect();
        std::filesystem::remove(config.path);
    }
}

void interrupted_setup()
{
    Config config;
    config.path = location + "-interrupt";
    const auto previous = counts.creations;
    interrupt_at_creation = previous + 2;
    CHECK(!Backend::open(config));
    interrupt_at_creation = 0;
    CHECK(counts.creations == previous + 2);
    mdbxc::Config native;
    native.pathname = config.path;
    native.no_subdir = true;
    native.page_size = 16384;
    auto connection = mdbxc::Connection::create(native);
    {
        auto reader = connection->transaction(mdbxc::TransactionMode::READ_ONLY);
        CHECK(connection->inspect_environment(reader).catalog_entries == 0);
    }
    connection->disconnect();
    auto recovered = Backend::open(config);
    CHECK(recovered && recovered.value()->close());
    std::filesystem::remove(config.path);
}

} // namespace

int main(int argc, char** argv)
{
    try {
        if (argc == 3) {
            location = argv[2];
            run_child(argv[1]);
        } else {
            CHECK(argc == 1);
            location = "imtg-lifecycle-" + std::to_string(Clock::now().time_since_epoch().count());
            lifecycle();
            interrupted_setup();
            incompatible_profile();
            stale_binding();
            terminal_close();
            geometry();
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
