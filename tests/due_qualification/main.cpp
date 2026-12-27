#include "measurement.hpp"
#include "due_fixture.hpp"
#include <imtg/storage/mdbx_storage.hpp>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <thread>

namespace {
namespace fs = std::filesystem;
using namespace due_test;
using namespace measurement;

#ifdef IMTG_DUE_COUNTERS
constexpr const char* build = "counted";
#else
constexpr const char* build = "stock";
#endif

constexpr std::size_t batch = 1024;
constexpr std::size_t page = 64;
constexpr auto later = ClockTime{24h};

template<class T>
T require(Result<T> result)
{
    if (!result) throw std::runtime_error(result.error().message);
    return std::move(result).value();
}

std::string position(std::size_t n)
{
    auto s = std::to_string(n);
    return std::string(9 - s.size(), '0') + s;
}

// One committed session/intent supplies the shared ownership context.
// Only the fixed-width slot position varies, giving predictable ID order.
OutboxEffect candidate(std::size_t n)
{
    static const auto prototype = effect("000000000");
    auto result = prototype;
    result.slot.effect_position = position(n);
    result.id = OutboxEffectId::from_slot(result.slot);
    return result;
}

struct Trial {
    std::ofstream& output;
    const std::size_t n;
    const bool indexed;
    const unsigned repetition;
    MdbxStorageConfig config;
    std::unique_ptr<MdbxStorageBackend> db;

    Trial(std::ofstream& out, const fs::path& path, std::size_t rows, bool indexed_profile, unsigned number)
        : output(out), n(rows), indexed(indexed_profile), repetition(number)
    {
        config.path = path.string();
        config.max_dbs = 12;
        MdbxGeometry geometry;
        geometry.size_upper = std::uint64_t{8} << 30;
        geometry.growth_step = std::uint64_t{32} << 20;
        config.geometry = geometry;
        CHECK(!fs::exists(path));
        if (indexed) config.schema = schema(1);
        db = require(MdbxStorageBackend::open(config));
        seed_context(*db);
    }

    template<class Work>
    void measure(const std::string& phase, Work work)
    {
        current = {};
        started = Timer::now();
        work();
        current.elapsed_ns = since(started);
        const auto& c = current;
        output << build << ',' << (indexed ? "IMS2" : "IMS1") << ',' << n << ',' << repetition
               << ',' << phase << ',' << c.elapsed_ns << ',' << c.claims << ',' << c.examined
               << ',' << fs::file_size(config.path);
#ifdef IMTG_DUE_COUNTERS
        output << ',' << c.writers << ',' << c.hold_ns << ',' << c.longest_ns << ',' << c.first_ns
               << ',' << c.probes << ',' << c.scanned << ',' << c.points << ',' << c.hits
               << ',' << c.bytes << ',' << c.decodes << ',' << c.canonical << ',' << c.puts
               << ',' << c.erases;
#else
        output << ",,,,,,,,,,,,,";
#endif
        output << '\n' << std::flush;
        CHECK(output.good());
        std::cout << build << ' ' << n << ' ' << (indexed ? "indexed" : "legacy") << ' '
                  << phase << " us=" << c.elapsed_ns / 1000 << " examined=" << c.examined << '\n' << std::flush;
    }

    void populate(bool dense)
    {
        for (std::size_t base = 0; base < n; base += batch) {
            auto work = begin(*db);
            auto& tx = *work.transaction();
            for (auto i = base; i < std::min(n, base + batch); ++i) {
                auto row = candidate(i);
                if (dense) {
                    const auto old = require(tx.read("outbox_effects", row.id.value));
                    CHECK(old);
                    change(tx, row, old->revision);
                } else {
                    if (i % 8) row.state = OutboxEffectState::Failed;
                    else row.next_eligible_at = later;
                    create(tx, row);
                }
            }
            commit(work);
        }
    }

    // Only the synthetic fixture rewrites old rows. All measured delivery
    // transitions below use the ordinary repository and confirmed writers.
    void prepare(const std::vector<std::size_t>& positions, bool due)
    {
        auto setup = begin(*db);
        auto& tx = *setup.transaction();
        for (const auto i : positions) {
            auto row = candidate(i);
            if (!due) {
                if (i % 8) row.state = OutboxEffectState::Failed;
                else row.next_eligible_at = later;
            }
            const auto before = require(tx.read("outbox_effects", row.id.value));
            CHECK(before);
            change(tx, row, before->revision);
        }
        commit(setup);
    }

    std::vector<OutboxEffect> claim(std::size_t count, ClockTime now = {})
    {
        OutboxRepository repo{page, batch, 100000};
        std::string cursor;
        std::vector<OutboxEffect> claimed;
        std::size_t turns = 0;
        do {
            CHECK(++turns <= n / page + 16);
            auto work = begin(*db);
            auto found = require(repo.claim_outbox_effects(count ? std::min(count - claimed.size(), page) : page,
                                                          now, 10s, cursor, *work.transaction()));
            commit(work);
            current.examined += found.examined;
            current.claims += found.effects.size();
            for (auto& row : found.effects) claimed.push_back(std::move(row));
            if (!found.continuation || (count && claimed.size() == count)) break;
            cursor = *found.continuation;
        } while (true);
        CHECK(claimed.size() == count);
        return claimed;
    }

    void sparse(const std::string& phase, const std::vector<std::size_t>& positions)
    {
        prepare(positions, true);
        std::vector<OutboxEffect> claimed;
        measure(phase, [&] { claimed = claim(positions.size()); });
        if (indexed) CHECK(current.examined == positions.size());
        for (std::size_t i = 0; i < positions.size(); ++i) {
            CHECK(claimed[i].id == candidate(positions[i]).id);
            CHECK(claimed[i].claim_token.value == 1);
        }
        prepare(positions, false);
    }

    void churn()
    {
        prepare({0}, true);
        auto live = claim(1).front();
        OutboxRepository repo{page, batch, 100000};
        measure("renew_1000", [&] {
            for (int i = 1; i <= 1000; ++i) {
                auto writer = begin(*db);
                live = require(repo.renew_outbox_effect(live.id, live.claim_token, live.revision, {},
                    ClockTime{10s + std::chrono::milliseconds{i}}, *writer.transaction()));
                commit(writer);
            }
        });
        CHECK(live.claim_token.value == 1 && live.lease_until == ClockTime{11s});
        measure("retry_1000", [&] {
            for (int i = 0; i < 1000; ++i) {
                const ClockTime now{std::chrono::milliseconds{i}};
                auto writer = begin(*db);
                require(repo.record_retryable_failure(live.id, live.claim_token, live.revision,
                                                       now, now + 1ms, *writer.transaction()));
                commit(writer);
                live = claim(1, now + 1ms).front();
            }
        });
        CHECK(live.claim_token.value == 1001);
        prepare({0}, false);
    }

    void compete()
    {
        std::vector<std::vector<OutboxEffect>> effects(4);
        std::vector<Counts> counters(4);
        std::atomic<unsigned> ready{0};
        std::atomic<bool> failed{false};
        measure("four_writers", [&] {
            std::vector<std::thread> threads;
            const auto origin = started;
            for (std::size_t i = 0; i < effects.size(); ++i) {
                threads.emplace_back([&, i, origin] {
                    current = {};
                    started = origin;
                    ++ready;
                    while (ready.load() < effects.size()) std::this_thread::yield();
                    try {
                        effects[i] = claim(page);
                        counters[i] = current;
                    } catch (...) {
                        failed = true;
                    }
                });
            }
            for (auto& worker : threads) worker.join();
            CHECK(!failed);
            for (auto& c : counters) current.merge(c);
        });
        std::set<std::string> unique;
        for (auto& group : effects) {
            for (auto& row : group) {
                CHECK(row.claim_token.value == 1 && unique.insert(row.id.value).second);
            }
        }
        CHECK(unique.size() == page * 4);
        for (std::size_t i = 4 * page; i < 8 * page; ++i) CHECK(unique.count(candidate(i).id.value));
    }

    void run()
    {
        measure("seed", [&] { populate(false); });
        sparse("zero", {});
        std::vector<std::size_t> early, late, uniform, pages;
        for (std::size_t i = 0; i < 10; ++i) {
            early.push_back(i);
            late.push_back(n - 10 + i);
            uniform.push_back((2 * i + 1) * n / 20);
        }
        for (std::size_t i = 0; i < 257; ++i) pages.push_back(i * n / 257);
        sparse("head10", early);
        sparse("tail10", late);
        sparse("uniform10", uniform);
        sparse("multi257", pages);
        churn();
        measure("reschedule_dense", [&] { populate(true); });
        std::vector<OutboxEffect> dense;
        measure("dense256", [&] { dense = claim(4 * page); });
        for (std::size_t i = 0; i < dense.size(); ++i) CHECK(dense[i].id == candidate(i).id);
        compete();
        CHECK(db->close());
        db.reset();
        measure("restart64", [&] {
            db = require(MdbxStorageBackend::open(config));
            const auto group = claim(page);
            CHECK(group.front().id == candidate(8 * page).id);
        });
        CHECK(db->close());
        db.reset();
        config.schema = schema(2);
        measure(indexed ? "rebuild" : "convert", [&] {
            const auto ready = require(MdbxStorageBackend::rebuild_outbox_offline(config, batch, n));
            CHECK(ready.phase == MdbxIndexProgress::Phase::Ready);
            CHECK(ready.effects == n && ready.hints == n);
        });
        db = require(MdbxStorageBackend::open(config));
        const auto group = claim(page);
        CHECK(group.front().id == candidate(9 * page).id);
        CHECK(db->close());
        db.reset();
    }
};
} // namespace

int main(int argc, char** argv)
{
    try {
        CHECK(argc == 4);
        const auto n = std::stoull(argv[2]);
        const auto repetitions = std::stoul(argv[3]);
        CHECK(n >= 1000 && n <= 1000000 && repetitions >= 1 && repetitions <= 20);
        const auto folder = fs::absolute(argv[1]);
        CHECK(fs::create_directory(folder));
        std::ofstream output(folder / "samples.csv", std::ios::binary);
        output << "build,profile,size,rep,phase,elapsed_ns,claims,examined,file_bytes,writers,"
                  "hold_ns,max_hold_ns,first_staged_ns,cursor_probes,scan_records,point_probes,"
                  "point_hits,read_bytes,effect_decodes,canonical_changes,hint_puts,hint_erases\n";
        for (unsigned rep = 1; rep <= repetitions; ++rep) {
            for (const bool indexed : {rep % 2 == 0, rep % 2 != 0}) {
                const auto db = folder / (indexed ? "indexed.mdbx" : "legacy.mdbx");
                Trial(output, db, n, indexed, rep).run();
                CHECK(fs::remove(db));
                fs::remove(db.string() + "-lck");
            }
        }
        output.close();
        CHECK(output.good());
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
