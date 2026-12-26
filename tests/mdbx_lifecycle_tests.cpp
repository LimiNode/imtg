#include <imtg/storage/mdbx_storage.hpp>
#include "test_support.hpp"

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
        return connections == 1 && bootstraps == 1 && creations == 5
            && attachments == 6 && validations == 1;
    }
};

Counts counts;
unsigned interrupt_at_creation = 0;
std::string participant;
std::string location;

void rendezvous()
{
    std::ofstream(location + participant).put('1');
    const auto peer = location + (participant == ".a" ? ".b" : ".a");
    const auto stop = Clock::now() + std::chrono::seconds(30);
    while (!std::filesystem::exists(peer)) {
        CHECK(Clock::now() < stop);
        std::this_thread::yield();
    }
}

} // namespace

namespace imtg {

void mdbx_test_checkpoint(const char* step)
{
    const std::string_view event(step);
    if (event == "connected") ++counts.connections;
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
int after_environment_close_for_test() noexcept { return MDBX_SUCCESS; }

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
    if (command == ".a" || command == ".b") participant = command;
    auto opened = Backend::open(config);
    CHECK(opened);
    auto& backend = *opened.value();
    if (!participant.empty()) {
        CHECK(counts.connections == 1 && counts.attachments == 6);
        CHECK(counts.bootstraps <= 1);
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
        CHECK(command == "verify" && !counts.bootstraps);
        auto unit = begin(backend, Mode::ReadOnly);
        for (const auto* key : {".a", ".b"}) {
            CHECK(unit.transaction()->read("sessions", key).value().value().value == "present");
        }
        for (const auto* name : {"sessions", "outbox"}) {
            CHECK(!unit.transaction()->read(name, "before").value());
            CHECK(unit.transaction()->read(name, "after").value().has_value());
        }
    }
    CHECK(backend.close());
}

void exercise(Backend& backend)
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
    CHECK(counts.prepared_once() && counts.transactions == 10001);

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
    CHECK(counts.prepared_once() && counts.transactions == 10007);
}

void lifecycle()
{
    Config config;
    config.path = location;
    auto opened = Backend::open(config);
    CHECK(opened && counts.prepared_once());
    exercise(*opened.value());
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
            stale_binding();
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
