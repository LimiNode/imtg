#include "measurement.hpp"
#include "due_fixture.hpp"

#include <imtg/storage/mdbx_storage.hpp>

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <new>
#include <sstream>
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#else
#include <sys/resource.h>
#endif

// Count requested bytes for ordinary C++ new/new[] on the caller thread.
// Native MDBX, C allocations, alignment overhead and mapped pages are not heap counts.
void* operator new(std::size_t n)
{
    if (measurement::counting) {
        ++measurement::detail.allocs;
        measurement::detail.bytes += n;
    }
    if (auto* ptr = std::malloc(n ? n : 1)) return ptr;
    throw std::bad_alloc();
}

void* operator new[](std::size_t n) { return ::operator new(n); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

namespace {
using namespace due_test;
namespace fs = std::filesystem;
namespace m = measurement;

std::uint64_t peak()
{
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS usage{};
    CHECK(GetProcessMemoryInfo(GetCurrentProcess(), &usage, sizeof(usage)));
    return usage.PeakWorkingSetSize;
#else
    rusage usage{};
    CHECK(getrusage(RUSAGE_SELF, &usage) == 0);
#ifdef __APPLE__
    return usage.ru_maxrss;
#else
    return usage.ru_maxrss * 1024ULL;
#endif
#endif
}

template<class T>
T get(Result<T> result)
{
    if (!result) throw std::runtime_error(result.error().message);
    return std::move(result).value();
}

std::string position(std::size_t n)
{
    return std::to_string(1000000 + n);
}

void populate(IStorageBackend& db, std::size_t count, std::size_t payload_bytes)
{
    seed_context(db);
    auto candidate = effect(position(0), {}, std::string(payload_bytes, 'x'));
    for (std::size_t base = 0; base < count; base += 16) {
        auto setup = begin(db);
        for (auto i = base; i < std::min(base + 16, count); ++i) {
            candidate.slot.effect_position = position(i);
            candidate.id = OutboxEffectId::from_slot(candidate.slot);
            create(*setup.transaction(), candidate);
        }
        commit(setup);
    }
}

struct Totals {
    std::uint64_t before{}, elapsed{}, progress{}, payload{}, max_payload{};
    std::uint64_t max_claims{}, max_canonical{}, max_returned{}, max_allocated{};

    void start()
    {
        m::current = {};
        m::detail = {};
        before = peak();
        m::started = m::Timer::now();
        m::counting = true;
    }

    void output(const char* phase, std::size_t count)
    {
        m::counting = false;
        elapsed = m::since(m::started);
        const auto high = peak();
        const auto& c = m::current;
        const auto& d = m::detail;
        std::cout << phase << ',' << count << ',' << elapsed << ',' << c.writers << ','
                  << c.hold_ns << ',' << c.longest_ns << ',' << c.probes << ',' << c.scanned
                  << ',' << c.points << ',' << c.hits << ',' << c.bytes << ',' << c.decodes
                  << ',' << c.puts << ',' << c.erases << ',' << d.canonical_bytes << ','
                  << max_canonical << ',' << progress << ',' << max_claims << ',' << payload
                  << ',' << max_payload << ',' << max_returned << ',' << d.allocs << ','
                  << d.bytes << ',' << max_allocated << ',' << before << ',' << high;
        for (const auto& timer : {d.decode, d.digest, d.key, d.project}) {
            std::cout << ',' << timer.calls << ',' << timer.ns << ',' << timer.bytes;
        }
        std::cout << '\n' << std::flush;
    }
};

// Fixed-width positions are in canonical order, and all deadlines are
// equal. Every committed continuation must return exactly the next ID.
void walk(IStorageBackend& db, std::size_t n, std::size_t length, std::size_t limit)
{
    OutboxRepository repo{32, 1024};
    Totals totals;
    std::size_t seen = 0;
    std::string cursor;
    totals.start();
    do {
        const auto bytes_before = m::detail.canonical_bytes;
        const auto alloc_before = m::detail.bytes;
        auto work = begin(db);
        auto page = get(repo.claim_outbox_effects(limit, {}, 30s, cursor, *work.transaction()));
        commit(work);
        const auto count = page.effects.size();
        CHECK(count <= limit && page.examined == count);
        totals.max_claims = std::max<std::uint64_t>(totals.max_claims, count);
        totals.max_canonical = std::max(totals.max_canonical, m::detail.canonical_bytes - bytes_before);
        totals.max_allocated = std::max(totals.max_allocated, m::detail.bytes - alloc_before);
        std::uint64_t owned = count * sizeof(OutboxEffect);
        for (const auto& row : page.effects) {
            CHECK(row.slot.effect_position == position(seen++) && row.payload.size() == length);
            CHECK(row.claim_token.value == 1 && row.state == OutboxEffectState::ClaimedBeforeDispatch);
            owned += row.id.value.size() + row.slot.target_identity.size()
                + row.slot.effect_position.size() + row.slot.render_intent_id.value.size()
                + row.payload.size() + row.payload_digest.size();
        }
        totals.max_returned = std::max(totals.max_returned, owned);
        totals.payload += length * count;
        totals.max_payload = std::max<std::uint64_t>(totals.max_payload, length * count);
        if (!page.continuation) break;
        CHECK(count && *page.continuation != cursor && ++totals.progress <= n);
        cursor = std::move(*page.continuation);
    } while (true);
    CHECK(seen == n);
    totals.output("claim", seen);
}

void cost(IStorageBackend& db, std::size_t length)
{
    constexpr auto count = 16U;
    auto row = effect(position(0), {}, std::string(length, 'x'));
    auto wire = bytes(row);
    for (auto version : {"OE2", "OE1"}) {
        if (version[2] == '1') {
            wire[2] = '1';
            wire.pop_back(); // no OE2 successor marker for this pending row
        }
        Totals sample;
        sample.start();
        for (unsigned i = 0; i < count; ++i) {
            const auto result = get(decode_outbox_effect(wire));
            CHECK(result.payload.size() == length && result.id == row.id);
        }
        CHECK(m::detail.decode.bytes >= count * length);
        sample.output(version, count);
    }
    // Same initial claim, then renewal, retry and terminal failure in
    // short writers. Alternate rows retry vs fail, without any transport.
    OutboxRepository repo;
    auto claim = begin(db);
    auto page = get(repo.claim_outbox_effects(count, {}, 30s, {}, *claim.transaction()));
    commit(claim);
    CHECK(page.effects.size() == count);
    for (int step = 0; step != 3; ++step) {
        Totals sample;
        sample.start();
        for (unsigned i = 0; i < count; ++i) {
            if ((step == 1 && i % 2) || (step == 2 && !(i % 2))) continue;
            auto& item = page.effects[i];
            auto work = begin(db);
            auto& tx = *work.transaction();
            const auto token = item.claim_token;
            const auto rev = item.revision;
            if (step == 0) item = get(repo.renew_outbox_effect(item.id, token, rev, {}, ClockTime{60s}, tx));
            if (step == 1) item = get(repo.record_retryable_failure(item.id, token, rev, {}, ClockTime{2s}, tx));
            if (step == 2) item = get(repo.record_failed(item.id, token, rev, {}, tx));
            commit(work);
        }
        sample.output(step == 0 ? "renew" : (step == 1 ? "retry" : "terminal"), step ? count / 2 : count);
    }
}

} // namespace

int main(int argc, char** argv)
try {
    using namespace due_test;
    CHECK(argc == 7);
    MdbxStorageConfig config;
    config.path = argv[1];
    CHECK(!std::filesystem::exists(config.path));
    config.max_dbs = 12;
    if (std::string(argv[2]) == "IMS2") config.schema = schema(1);
    const auto n = std::stoul(argv[3]);
    const auto length = std::stoul(argv[4]);
    const auto limit = std::stoul(argv[5]);
    config.scan_limits.max_bytes = std::stoull(argv[6]);
    MdbxGeometry geometry;
    geometry.size_upper = std::uint64_t{8} << 30;
    geometry.growth_step = std::uint64_t{32} << 20;
    config.geometry = geometry;
    auto db = get(MdbxStorageBackend::open(config));
    populate(*db, n, length);
    if (limit) walk(*db, n, length, limit);
    else cost(*db, length);
    CHECK(db->close());
    std::filesystem::remove(config.path);
    std::filesystem::remove(config.path + "-lck");
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
