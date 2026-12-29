#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string_view>

namespace measurement {

using Timer = std::chrono::steady_clock;
using Ns = std::chrono::nanoseconds;

struct Counts {
    std::uint64_t probes{}, scanned{}, points{}, hits{}, bytes{}, decodes{};
    std::uint64_t canonical{}, puts{}, erases{}, writers{};
    std::uint64_t hold_ns{}, longest_ns{}, first_ns{};
    std::uint64_t claims{}, examined{}, elapsed_ns{};

    void merge(const Counts& other)
    {
        probes += other.probes;
        scanned += other.scanned;
        points += other.points;
        hits += other.hits;
        bytes += other.bytes;
        decodes += other.decodes;
        canonical += other.canonical;
        puts += other.puts;
        erases += other.erases;
        writers += other.writers;
        hold_ns += other.hold_ns;
        longest_ns = std::max(longest_ns, other.longest_ns);
        claims += other.claims;
        examined += other.examined;
        if (other.first_ns && (!first_ns || first_ns > other.first_ns)) first_ns = other.first_ns;
    }
};

inline thread_local Counts current;
inline thread_local Timer::time_point started;
inline thread_local Timer::time_point acquired;

struct Cost {
    std::uint64_t calls{}, ns{}, bytes{};
};

struct Resources {
    std::uint64_t allocs{}, bytes{}, canonical_bytes{};
    Cost key, digest, decode, project;
};

inline thread_local Resources detail;
inline thread_local bool counting = false;

inline void canonical(std::string_view bytes)
{
    if (bytes.substr(0, 3) == "OE1" || bytes.substr(0, 3) == "OE2")
        detail.canonical_bytes += bytes.size();
}

inline std::uint64_t since(Timer::time_point time)
{
    return static_cast<std::uint64_t>(std::chrono::duration_cast<Ns>(Timer::now() - time).count());
}

inline void start()
{
    acquired = Timer::now();
}

struct Scope {
    Cost& cost;
    const Timer::time_point before = Timer::now();
    const std::uint64_t prior = detail.bytes;
    explicit Scope(Cost& value) : cost(value) {}
    ~Scope()
    {
        cost.ns += since(before);
        ++cost.calls;
        cost.bytes += detail.bytes - prior;
    }
};

template<class Usage>
void finish(const Usage& usage)
{
    const auto held = since(acquired);
    current.hold_ns += held;
    current.longest_ns = std::max(current.longest_ns, held);
    ++current.writers;
    current.scanned += usage.records;
    current.bytes += usage.bytes;
    current.probes += usage.probes;
}

template<class Usage>
void point(const Usage& usage)
{
    current.points += usage.probes;
    current.hits += usage.records;
    current.bytes += usage.bytes;
}

inline void first_claim()
{
    if (!current.first_ns) current.first_ns = since(started);
}

template<class Usage>
void point_delta(Usage after, const Usage& before)
{
    after.probes -= before.probes;
    after.records -= before.records;
    after.bytes -= before.bytes;
    point(after);
}

} // namespace measurement
